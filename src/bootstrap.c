#define _GNU_SOURCE
#include <rb/rb.h>

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */
static char *host_arch(void)
{
	struct utsname u;
	if (uname(&u) != 0)
		return xstrdup("x86_64");
	const char *m = u.machine;
	if (strcmp(m, "amd64") == 0) return xstrdup("x86_64");
	if (strcmp(m, "arm64") == 0) return xstrdup("aarch64");
	return xstrdup(m);
}

/* Cache location for downloaded metadata/packages (selected by environment). */
static const char *default_cache_dir(void)
{
	static char *dir;
	if (dir)
		return dir;
	const char *env = getenv("RPMBOOTSTRAP_CACHE");
	if (env && *env) {
		dir = xstrdup(env);
	} else if ((env = getenv("XDG_CACHE_HOME")) && *env) {
		dir = xasprintf("%s/rpmbootstrap", env);
	} else if ((env = getenv("HOME")) && *env) {
		dir = xasprintf("%s/.cache/rpmbootstrap", env);
	} else {
		dir = xstrdup("/var/cache/rpmbootstrap");
	}
	return dir;
}

/*
 * Copy explicitly requested host files into the target (--file SRC:DEST).
 * This is the only way host files enter the target, and only on request.
 */
static int copy_user_files(const char *root, const struct strvec *files, char **err)
{
	for (size_t i = 0; i < files->n; i++) {
		const char *spec = files->v[i];
		const char *colon = strchr(spec, ':');
		if (!colon || colon == spec || !colon[1]) {
			rb_error(err, "--file expects SRC:DEST (got \"%s\")", spec);
			return -1;
		}
		char *src = xstrndup(spec, (size_t)(colon - spec));
		const char *destrel = colon + 1;
		char *dest;
		size_t dl = strlen(destrel);
		if (dl > 0 && destrel[dl - 1] == '/') {
			const char *base = strrchr(src, '/');
			base = base ? base + 1 : src;
			char *joined = xasprintf("%s%s", destrel, base);
			dest = path_join(root, joined);
			free(joined);
		} else {
			dest = path_join(root, destrel);
		}
		char *tmp = xstrdup(dest);
		char *slash = strrchr(tmp, '/');
		if (slash) {
			*slash = 0;
			mkdir_p(tmp, 0755);
		}
		free(tmp);
		if (copy_file(src, dest) != 0) {
			rb_error(err, "--file: cannot copy %s to %s", src, destrel);
			free(src);
			free(dest);
			return -1;
		}
		LOGI("bootstrap: copied %s -> %s", src, destrel);
		free(src);
		free(dest);
	}
	return 0;
}

/* Fetch a key reference (URL or local path) and return a local path. */
static char *fetch_key(const struct dl_opts *dl, const char *ref, int idx, char **err)
{
	if (strstr(ref, "://")) {
		char *dest = xasprintf("%s/keys/key-%d", dl->cache_dir, idx);
		char *dir = xasprintf("%s/keys", dl->cache_dir);
		mkdir_p(dir, 0755);
		free(dir);
		if (fetch_file(ref, dest, err) != 0) {
			free(dest);
			return NULL;
		}
		return dest;
	}
	if (access(ref, R_OK) == 0)
		return xstrdup(ref);
	rb_error(err, "signing key %s not found", ref);
	return NULL;
}

static void dedupe_push(struct strvec *out, const char *s)
{
	if (s && *s && !sv_contains(out, s))
		sv_push(out, s);
}

/*
 * Distro-independent bootstrap seeds.  These are *capabilities* (the file
 * paths of the tools that must exist), not package names, so one list works
 * across distributions: the dependency solver maps each path to whichever
 * package provides it.  Capabilities absent from the repositories are simply
 * skipped.
 */
static const char *const rb_generic_seed[] = {
	"/usr/bin/rpm",   /* the rpm executable (and librpm) */
	"/usr/bin/dnf5",  /* modern package manager (Fedora) */
	"/usr/bin/dnf",   /* classic package manager (EL, ...) */
	"/bin/sh",        /* scriptlet interpreter */
	"/usr/bin/sh",
	NULL,
};

/* ------------------------------------------------------------------ */
/* print modes                                                        */
/* ------------------------------------------------------------------ */
static void print_bootstrap(const struct pkglist *l)
{
	printf("# bootstrap_set (resolved bootstrap runtime closure)\n");
	for (size_t i = 0; i < l->n; i++) {
		char *n = pkg_nevra(&l->v[i]);
		printf("%s\n", n);
		free(n);
	}
}

static void print_system(const struct strvec *extras)
{
	printf("# extra packages (--include)\n");
	for (size_t i = 0; i < extras->n; i++)
		printf("%s\n", extras->v[i]);
}

static void print_recommends(const struct pkglist *l)
{
	printf("# weak dependencies (--with-recommends)\n");
	for (size_t i = 0; i < l->n; i++) {
		char *n = pkg_nevra(&l->v[i]);
		printf("%s\n", n);
		free(n);
	}
}

/* ------------------------------------------------------------------ */
/* stage 2                                                            */
/* ------------------------------------------------------------------ */
static struct mount_spec default_mounts_buf[5];
static struct mount_spec *default_mounts(size_t *n)
{
	struct mount_spec *m = default_mounts_buf;
	memset(m, 0, sizeof(default_mounts_buf));
	m[0].source = xstrdup("proc"); m[0].target = xstrdup("/proc"); m[0].type = xstrdup("proc");
	sv_init(&m[0].options); sv_push(&m[0].options, "nosuid"); sv_push(&m[0].options, "noexec"); sv_push(&m[0].options, "nodev");
	m[1].source = xstrdup("sysfs"); m[1].target = xstrdup("/sys"); m[1].type = xstrdup("sysfs");
	sv_init(&m[1].options); sv_push(&m[1].options, "nosuid"); sv_push(&m[1].options, "noexec"); sv_push(&m[1].options, "nodev");
	m[2].source = xstrdup("devtmpfs"); m[2].target = xstrdup("/dev"); m[2].type = xstrdup("devtmpfs");
	sv_init(&m[2].options); sv_push(&m[2].options, "mode=0755"); sv_push(&m[2].options, "nosuid");
	m[3].source = xstrdup("devpts"); m[3].target = xstrdup("/dev/pts"); m[3].type = xstrdup("devpts");
	sv_init(&m[3].options); sv_push(&m[3].options, "nosuid"); sv_push(&m[3].options, "noexec");
	sv_push(&m[3].options, "gid=5"); sv_push(&m[3].options, "mode=0620"); sv_push(&m[3].options, "ptmxmode=0666");
	m[4].source = xstrdup("tmpfs"); m[4].target = xstrdup("/run"); m[4].type = xstrdup("tmpfs");
	sv_init(&m[4].options); sv_push(&m[4].options, "mode=0755"); sv_push(&m[4].options, "nosuid"); sv_push(&m[4].options, "nodev");
	*n = 5;
	return m;
}

static char *prepare_resolv(const char *root)
{
	char *dst = path_join(root, "etc/resolv.conf");
	struct stat st;
	if (lstat(dst, &st) == 0 && !S_ISLNK(st.st_mode)) {
		free(dst);
		return NULL;
	}
	unlink(dst);
	size_t len = 0;
	char *data = read_file("/etc/resolv.conf", &len);
	if (!data) {
		data = xstrdup("nameserver 1.1.1.1\n");
		len = strlen(data);
	}
	char *etcdir = path_join(root, "etc");
	mkdir_p(etcdir, 0755);
	free(etcdir);
	write_file(dst, data, len);
	free(data);
	free(dst);
	LOGI("bootstrap: installed temporary /etc/resolv.conf into the target");
	return xstrdup("/etc/resolv.conf");
}

static int import_target_keys(const struct ns_config *cfg, const char *root)
{
	/*
	 * Different distributions install their keys in different places.  Fedora
	 * and openEuler use /etc/pki/rpm-gpg; openRuyi uses
	 * /usr/share/pki/rpm-gpg.  Import RPM-GPG-KEY-* files from both.
	 */
	static const char *const keydirs[] = {
		"etc/pki/rpm-gpg",
		"usr/share/pki/rpm-gpg",
		NULL
	};
	struct strvec all;
	sv_init(&all);
	for (size_t i = 0; keydirs[i]; i++) {
		char *gp = path_join(root, keydirs[i]);
		DIR *d = opendir(gp);
		free(gp);
		if (!d)
			continue;
		struct dirent *e;
		while ((e = readdir(d))) {
			if (strncmp(e->d_name, "RPM-GPG-KEY", 11) == 0)
				sv_push_owned(&all,
					xasprintf("/%s/%s", keydirs[i], e->d_name));
		}
		closedir(d);
	}
	int imported = 0;
	for (size_t i = 0; i < all.n; i++) {
		char *in = all.v[i];
		char *argv[] = { "/usr/bin/rpm", "--import", in, NULL };
		if (ns_run(cfg, argv, NULL) == 0)
			imported++;
	}
	sv_free(&all);
	return imported;
}

/* Staged RPMs are copied into the target here so the authoritative install can
 * run with the target's own rpm and no repository access.  Bootstrap and
 * optional weak-dependency sets use separate directories so Stage 2 can install
 * only the former. */
#define STAGED_RPMS "var/cache/rpmbootstrap/rpms"
#define STAGED_WEAK "var/cache/rpmbootstrap/recommends"

static int stage_rpms(const char *root, const struct strvec *rpms,
		      const char *subdir, char **err)
{
	char *dir = path_join(root, subdir);
	if (mkdir_p(dir, 0700) != 0) {
		rb_error(err, "cannot create %s", dir);
		free(dir);
		return -1;
	}
	for (size_t i = 0; i < rpms->n; i++) {
		char *dst = xasprintf("%s/%04zu.rpm", dir, i);
		if (copy_file(rpms->v[i], dst) != 0) {
			rb_error(err, "cannot stage %s", rpms->v[i]);
			free(dst);
			free(dir);
			return -1;
		}
		free(dst);
	}
	LOGI("bootstrap: staged %zu RPMs in %s for the local install",
	     rpms->n, subdir);
	free(dir);
	return 0;
}

static int staged_rpm_count(const char *root, const char *subdir)
{
	char *dir = path_join(root, subdir);
	DIR *d = opendir(dir);
	free(dir);
	if (!d)
		return -1;
	int n = 0;
	struct dirent *e;
	while ((e = readdir(d))) {
		size_t l = strlen(e->d_name);
		if (l > 4 && strcmp(e->d_name + l - 4, ".rpm") == 0)
			n++;
	}
	closedir(d);
	return n;
}

static void remove_staged_rpms(const char *root, const char *subdir)
{
	char *dir = path_join(root, subdir);
	DIR *d = opendir(dir);
	if (d) {
		struct dirent *e;
		while ((e = readdir(d))) {
			if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
				continue;
			char *p = path_join(dir, e->d_name);
			unlink(p);
			free(p);
		}
		closedir(d);
	}
	rmdir(dir);
	free(dir);
	/* Remove the (now empty) staging parent so no intermediate files are left. */
	char *parent = path_join(root, "var/cache/rpmbootstrap");
	rmdir(parent);
	free(parent);
}

/* Path of the target's package manager (inside the chroot), or NULL. */
static char *target_dnf(const char *root)
{
	char *p = path_join(root, "usr/bin/dnf5");
	if (access(p, X_OK) == 0) {
		free(p);
		return xstrdup("/usr/bin/dnf5");
	}
	free(p);
	p = path_join(root, "usr/bin/dnf");
	if (access(p, X_OK) == 0) {
		free(p);
		return xstrdup("/usr/bin/dnf");
	}
	free(p);
	return NULL;
}

/*
 * Install one staged RPM set with the target's own package manager.  This is
 * the authoritative local install: it uses exactly the RPMs resolved and
 * verified in Stage 0, needs no repository metadata (all repositories are
 * disabled) and therefore no releasever.  Using dnf keeps the install in the
 * dnf history and records install reasons; if the target has no dnf, fall back
 * to rpm.
 */
static int install_staged_rpms(const struct ns_config *cfg, const char *root,
			       const char *subdir, const char *label,
			       int gpg_disabled, char **err)
{
	int n = staged_rpm_count(root, subdir);
	if (n <= 0) {
		rb_error(err, "no staged %s RPMs to install in %s/%s",
			 label, root, subdir);
		return -1;
	}
	char *dnf = target_dnf(root);
	char *cmd;
	if (dnf) {
		cmd = xasprintf("exec %s --disablerepo='*' -y "
				"--setopt=install_weak_deps=False%s%s "
				"install /%s/*.rpm",
				dnf,
				gpg_disabled ? " --nogpgcheck" : "",
				gpg_disabled ? " --setopt=gpgcheck=False" : "",
				subdir);
		LOGI("bootstrap: locally installing %d staged %s RPMs with the target dnf (offline)",
		     n, label);
	} else {
		cmd = xasprintf("exec /usr/bin/rpm -i /%s/*.rpm", subdir);
		LOGI("bootstrap: locally installing %d staged %s RPMs with the target rpm",
		     n, label);
	}
	free(dnf);
	char *argv[] = { "/bin/sh", "-c", cmd, NULL };
	int rc = ns_run(cfg, argv, err);
	free(cmd);
	if (rc == 0)
		remove_staged_rpms(root, subdir);
	return rc;
}

static int run_dnf(const struct boot_opts *o,
		   const struct strvec *pkgs,
		   const struct ns_config *cfg, int gpg_disabled, char **err)
{
	if (pkgs->n == 0)
		return 0;
	char *dnfpath = target_dnf(o->root);
	if (!dnfpath) {
		rb_error(err, "target has no dnf");
		return -1;
	}

	struct strvec args;
	sv_init(&args);
	sv_push(&args, dnfpath);
	sv_push(&args, "-y");
	sv_push(&args, "--setopt=install_weak_deps=False");
	if (gpg_disabled) {
		sv_push(&args, "--nogpgcheck");
		sv_push(&args, "--setopt=gpgcheck=False");
	}
	sv_push(&args, "install");
	for (size_t i = 0; i < pkgs->n; i++)
		sv_push(&args, pkgs->v[i]);
	sv_terminate(&args);

	LOGI("bootstrap: target dnf installs %zu packages", pkgs->n);
	int rc = ns_run(cfg, args.v, err);

	sv_free(&args);
	free(dnfpath);
	return rc;
}

/* ------------------------------------------------------------------ */
/* main orchestration                                                 */
/* ------------------------------------------------------------------ */
int bootstrap_run(struct boot_opts *o)
{
	int ret = 1;
	const char *distro = "generic";
	struct rpm_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	struct repo_meta *metas = NULL;
	size_t nmetas = 0;
	struct repo_spec *specs = NULL;
	size_t nspecs = 0;
	struct pkglist bootstrap;
	pkglist_init(&bootstrap);
	struct pkglist recommends;
	pkglist_init(&recommends);
	struct strvec downloaded; /* parallel local paths */
	sv_init(&downloaded);
	struct strvec weak_downloaded; /* parallel local paths for weak deps */
	sv_init(&weak_downloaded);
	struct strvec slpaths;    /* directory symlinks to pre-create */
	sv_init(&slpaths);
	struct strvec sltargets;
	sv_init(&sltargets);
	struct strvec seed;
	sv_init(&seed);
	struct strvec excludes;
	sv_init(&excludes);
	struct strvec sysset;
	sv_init(&sysset);
	struct manifest man;
	manifest_init(&man);
	char *err = NULL;
	char *arch = NULL, *harch = NULL;
	struct dl_opts dl;
	memset(&dl, 0, sizeof dl);
	dl.cache_dir = default_cache_dir();

	char *hostarch = host_arch();
	harch = o->arch && *o->arch ? xstrdup(o->arch) : xstrdup(hostarch);
	arch = xstrdup(arch_canon(harch));
	LOGI("bootstrap: %s %s", distro, arch);
	if (strcmp(arch, hostarch) != 0)
		LOGI("bootstrap: target architecture %s differs from host %s; "
		     "executing target binaries via binfmt_misc/qemu-user", arch, hostarch);
	free(hostarch);

	/* rpm context + host keyring */
	if (rpm_ctx_init(&ctx, &err) != 0) {
		LOGE("%s", err);
		goto out;
	}
	int keyidx = 0;
	/* Explicitly supplied signing keys (--early-gpg-key). */
	for (size_t i = 0; i < o->gpg_keys.n; i++) {
		char *kp = fetch_key(&dl, o->gpg_keys.v[i], keyidx++, &err);
		if (!kp) {
			LOGW("bootstrap: signing key: %s", err ? err : "?");
			if (err) { free(err); err = NULL; }
			continue;
		}
		if (rpm_ctx_add_key(&ctx, kp, &err) != 0) {
			LOGW("bootstrap: %s", err ? err : "key error");
			if (err) { free(err); err = NULL; }
		}
		free(kp);
	}
	LOGI("bootstrap: host keyring has %d keys", ctx.nkeys);

	/* repository specs (Stage 0) */
	specs = xcalloc(o->repos.n, sizeof(*specs));
	nspecs = o->repos.n;
	for (size_t i = 0; i < o->repos.n; i++) {
		specs[i].id = xasprintf("repo%zu", i + 1);
		specs[i].baseurl = xstrdup(o->repos.v[i]);
	}

	metas = xcalloc(nspecs ? nspecs : 1, sizeof(*metas));
	for (size_t i = 0; i < nspecs; i++) {
		repo_meta_init(&metas[i]);
		nmetas++;
		if (repo_fetch_metadata(&specs[i], arch, &dl, &metas[i], &err) != 0) {
			LOGE("%s", err ? err : "metadata error");
			goto out;
		}
	}
	/*
	 * Solve the bootstrap closure.  The distro-unaware capability seed comes
	 * first (rpm/package-manager executables, shell), then --early-include.
	 */
	for (size_t i = 0; rb_generic_seed[i]; i++)
		dedupe_push(&seed, rb_generic_seed[i]);
	for (size_t i = 0; i < o->early_include.n; i++)
		dedupe_push(&seed, o->early_include.v[i]);

	for (size_t i = 0; i < o->exclude.n; i++)
		dedupe_push(&excludes, o->exclude.v[i]);

	int want_weak = o->with_recommends &&
			(!o->bootstrap_only || o->print_packages);
	if (solve_bootstrap(metas, nmetas, &seed, arch, &excludes, &bootstrap,
			    want_weak ? &recommends : NULL, &err) != 0) {
		LOGE("%s", err ? err : "solver error");
		goto out;
	}
	LOGI("bootstrap: resolved %zu packages for the bootstrap runtime", bootstrap.n);
	if (want_weak)
		LOGI("bootstrap: resolved %zu weak-dependency packages", recommends.n);

	/* extra packages for the final transaction (--include) */
	for (size_t i = 0; i < o->include.n; i++)
		dedupe_push(&sysset, o->include.v[i]);

	if (o->print_bootstrap || o->print_packages)
		print_bootstrap(&bootstrap);
	if (o->print_packages && want_weak)
		print_recommends(&recommends);
	if (o->print_system || o->print_packages)
		print_system(&sysset);
	if (o->print_repos) {
		printf("# repositories for %s (%s)\n", distro, arch);
		for (size_t i = 0; i < nmetas; i++)
			printf("%s\t%s\n", metas[i].id, metas[i].baseurl);
	}
	if (o->print_bootstrap || o->print_system || o->print_packages || o->print_repos) {
		ret = 0;
		goto out;
	}

	/* download + verify */
	/*
	 * Host-side GPG verification uses only explicitly supplied keys
	 * (--early-gpg-key).  If none are supplied, host-side GPG checking is
	 * implicitly disabled; no package is fetched to obtain keys.
	 */
	if (!rpm_ctx_have_keys(&ctx))
		LOGW("bootstrap: no signing keys supplied; host-side GPG verification disabled");

	int host_have_keys = rpm_ctx_have_keys(&ctx);
	int stage_weak = want_weak && !o->bootstrap_only;
	for (size_t i = 0; i < bootstrap.n; i++) {
		char *path = NULL;
		char *nev = pkg_nevra(&bootstrap.v[i]);
		if (package_download(&dl, &bootstrap.v[i], &path, &err) != 0) {
			LOGE("bootstrap: downloading %s: %s", nev, err ? err : "?");
			free(nev);
			goto out;
		}
		if (rpm_verify_package(&ctx, path, host_have_keys, &slpaths, &sltargets, &err) != 0) {
			LOGE("bootstrap: %s", err ? err : "verification failed");
			free(path); free(nev);
			goto out;
		}
		sv_push_owned(&downloaded, path);
		free(nev);
	}
	if (stage_weak) {
		for (size_t i = 0; i < recommends.n; i++) {
			char *path = NULL;
			char *nev = pkg_nevra(&recommends.v[i]);
			if (package_download(&dl, &recommends.v[i], &path, &err) != 0) {
				LOGE("bootstrap: downloading weak dependency %s: %s",
				     nev, err ? err : "?");
				free(nev);
				goto out;
			}
			if (rpm_verify_package(&ctx, path, host_have_keys, NULL, NULL, &err) != 0) {
				LOGE("bootstrap: weak dependency %s: %s",
				     nev, err ? err : "verification failed");
				free(path); free(nev);
				goto out;
			}
			sv_push_owned(&weak_downloaded, path);
			free(nev);
		}
	}
	LOGI("bootstrap: downloaded and verified %zu bootstrap packages", downloaded.n);
	if (stage_weak)
		LOGI("bootstrap: downloaded and verified %zu weak-dependency packages",
		     weak_downloaded.n);
	LOGI("bootstrap: package formats: %u modern, %u legacy, %u unknown; %u rpm6-built, %u rpm4-built; %u V4 sig, %u V3 sig",
	     ctx.n_modern, ctx.n_legacy, ctx.n_unknown,
	     ctx.n_builder6, ctx.n_builder4, ctx.n_sig_v4, ctx.n_sig_v3);

	/* Stage 1: extraction */
	mkdir_p(o->root, 0755);
	/*
	 * Materialise directory symlinks (for example /lib64 -> usr/lib64)
	 * before extracting files, so files whose paths run through such a
	 * symlink are written to the real location instead of creating a
	 * conflicting directory.
	 */
	if (rpm_create_symlinks(o->root, &slpaths, &sltargets, &err) != 0) {
		LOGW("bootstrap: symlink pre-creation: %s", err ? err : "?");
		if (err) { free(err); err = NULL; }
	}
	for (size_t i = 0; i < bootstrap.n; i++) {
		char *nev = pkg_nevra(&bootstrap.v[i]);
		if (rpm_verify_extract(&ctx, downloaded.v[i], o->root, 0, &man.files, &err) != 0) {
			LOGE("bootstrap: extracting %s: %s", nev, err ? err : "?");
			free(nev);
			goto out;
		}
		sv_push(&man.nevras, nev);
		sv_push(&man.repo_ids, bootstrap.v[i].repo_id ? bootstrap.v[i].repo_id : "");
		sv_push(&man.checksum_types, bootstrap.v[i].checksum_type ? bootstrap.v[i].checksum_type : "");
		sv_push(&man.checksums, bootstrap.v[i].checksum ? bootstrap.v[i].checksum : "");
		sv_push(&man.locations, bootstrap.v[i].location ? bootstrap.v[i].location : "");
		free(nev);
	}
	if (manifest_save(o->root, &man, &err) != 0) {
		LOGE("%s", err ? err : "manifest save failed");
		goto out;
	}
	LOGI("bootstrap: extracted %zu packages into %s", bootstrap.n, o->root);

	/* Explicitly requested host files (the only host files placed in root). */
	if (o->files.n && copy_user_files(o->root, &o->files, &err) != 0) {
		LOGE("%s", err ? err : "copying --file entries failed");
		goto out;
	}

	/*
	 * --bootstrap-only: stop after Stage 1 raw extraction.  The root has the
	 * extracted payloads (and any --file entries) but no rpmdb, no staged
	 * RPMs and no authoritative install; it is not expected to be runnable.
	 */
	if (o->bootstrap_only) {
		if (o->with_recommends)
			LOGI("bootstrap: --bootstrap-only: weak-dependency stage not run");
		if (sysset.n)
			LOGI("bootstrap: --bootstrap-only: %zu --include packages not installed",
			     sysset.n);
		LOGI("bootstrap: --bootstrap-only: stopped after Stage 1 extraction; "
		     "root is not runnable");
		ret = 0;
		goto out;
	}

	/*
	 * Stage the verified RPMs inside the target so the authoritative install
	 * can run the target's own package manager on exactly these files, with
	 * no repository access.  Weak dependencies use a separate staging
	 * directory so the bootstrap transaction installs only the bootstrap set.
	 */
	if (stage_rpms(o->root, &downloaded, STAGED_RPMS, &err) != 0) {
		LOGE("%s", err ? err : "staging RPMs failed");
		goto out;
	}
	if (stage_weak && weak_downloaded.n > 0 &&
	    stage_rpms(o->root, &weak_downloaded, STAGED_WEAK, &err) != 0) {
		LOGE("%s", err ? err : "staging weak-dependency RPMs failed");
		goto out;
	}

	{
		/* mounts */
		size_t nm = 0;
		struct mount_spec *mounts = default_mounts(&nm);
		struct ns_config cfg = { .root = o->root, .mounts = mounts, .nmounts = nm };

		char *temp_resolv = prepare_resolv(o->root);

		/* health check */
		char *sh_argv[] = { "/bin/sh", "-c", "exit 0", NULL };
		char *rpm_argv[] = { "/usr/bin/rpm", "--version", NULL };
		if (ns_run(&cfg, sh_argv, &err) != 0 || ns_run(&cfg, rpm_argv, &err) != 0) {
			LOGE("bootstrap: target runtime is not executable");
			goto out;
		}

		/* init rpmdb */
		char *target_rpmdb = path_join(o->root, "usr/bin/rpmdb");
		char *initdb = access(target_rpmdb, X_OK) == 0 ? "/usr/bin/rpmdb" : "/usr/bin/rpm";
		char *init_argv[] = { initdb, "--initdb", NULL };
		if (ns_run(&cfg, init_argv, &err) != 0) {
			LOGE("bootstrap: initializing target rpmdb: %s", err ? err : "?");
			free(target_rpmdb);
			goto out;
		}
		free(target_rpmdb);

		/*
		 * Target-side GPG verification is enabled when the target has its
		 * own keys (from an installed *-gpg-keys package or copied files);
		 * otherwise it is disabled for the transaction.
		 */
		int gpg_disabled = 0;
		{
			int n = import_target_keys(&cfg, o->root);
			if (n > 0)
				LOGI("bootstrap: imported %d signing keys into the target", n);
			else {
				LOGW("bootstrap: no target signing keys found; disabling GPG checks for the transaction");
				gpg_disabled = 1;
			}
		}

		/*
		 * Stage 2: the authoritative install of the bootstrap set, performed
		 * by the target's own rpm on the staged files.  This is entirely
		 * local (no repository metadata, no releasever) and installs exactly
		 * the versions that were resolved and verified in Stage 0.
		 */
		if (install_staged_rpms(&cfg, o->root, STAGED_RPMS, "bootstrap",
					gpg_disabled, &err) != 0) {
			LOGE("bootstrap: local install failed: %s", err ? err : "?");
			goto out;
		}

		/*
		 * Stage 3 (optional, --with-recommends): install the weak
		 * dependencies that the hard-only bootstrap solve deliberately
		 * dropped.  They were resolved with recommends enabled, downloaded
		 * and verified in Stage 0, and staged separately from the bootstrap
		 * set; the target's own dnf/rpm installs them offline.
		 */
		if (o->with_recommends) {
			if (recommends.n > 0) {
				LOGI("bootstrap: installing %zu weak-dependency packages",
				     recommends.n);
				if (install_staged_rpms(&cfg, o->root, STAGED_WEAK,
							"weak-dependency", gpg_disabled, &err) != 0) {
					LOGE("bootstrap: weak-dependency install failed: %s",
					     err ? err : "?");
					goto out;
				}
			} else {
				LOGI("bootstrap: no weak dependencies to install");
			}
		}

		/*
		 * Stage 4: the extra packages (--include), resolved and installed by
		 * the target's own dnf from its repository configuration.  By now
		 * the release package is registered, so dnf determines releasever
		 * itself.
		 */
		struct strvec extras;
		sv_init(&extras);
		for (size_t i = 0; i < sysset.n; i++) {
			if (sv_contains(&o->exclude, sysset.v[i]))
				continue;
			dedupe_push(&extras, sysset.v[i]);
		}
		if (extras.n > 0) {
			LOGI("bootstrap: installing %zu extra packages from the target's repositories", extras.n);
			if (run_dnf(o, &extras, &cfg, gpg_disabled, &err) != 0) {
				LOGE("bootstrap: extra package install failed: %s", err ? err : "?");
				sv_free(&extras);
				goto out;
			}
		}
		sv_free(&extras);

		/* report the resulting package count */
		char *qa_argv[] = { "/usr/bin/rpm", "-qa", "--qf", "%{NAME}\n", NULL };
		char *out = NULL;
		size_t outlen = 0;
		if (ns_output(&cfg, qa_argv, &out, &outlen, NULL) == 0 && out) {
			int count = 0;
			for (char *p2 = out; *p2; p2++)
				if (*p2 == '\n')
					count++;
			LOGI("bootstrap: target RPM database now contains %d packages", count);
		}
		free(out);

		cleanup_run(&cfg, o->root, &man, temp_resolv);
		free(temp_resolv);
		LOGI("bootstrap: %s %s root filesystem complete at %s", distro, arch, o->root);
		ret = 0;
	}

out:
	if (err)
		free(err);
	manifest_free(&man);
	sv_free(&downloaded);
	sv_free(&weak_downloaded);
	sv_free(&slpaths);
	sv_free(&sltargets);
	pkglist_free(&bootstrap);
	pkglist_free(&recommends);
	sv_free(&sysset);
	sv_free(&seed);
	sv_free(&excludes);
	if (metas) {
		for (size_t i = 0; i < nmetas; i++)
			repo_meta_free(&metas[i]);
		free(metas);
	}
	for (size_t i = 0; i < nspecs; i++) {
		free(specs[i].id);
		free(specs[i].baseurl);
	}
	free(specs);
	rpm_ctx_free(&ctx);
	free(arch);
	free(harch);
	return ret;
}
