#define _GNU_SOURCE
#include <rb/bootstrap.h>
#include <rb/key.h>
#include <rb/ns.h>
#include <rb/pkg.h>
#include <rb/pm.h>
#include <rb/pm_util.h>
#include <rb/repo.h>
#include <rb/rpmops.h>
#include <rb/solve.h>
#include <rb/util.h>

#include <errno.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */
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

static int parse_owner_id(const char *s, size_t n, uintmax_t *out)
{
	if (n == 0)
		return -1;
	uintmax_t v = 0;
	for (size_t i = 0; i < n; i++) {
		if (s[i] < '0' || s[i] > '9')
			return -1;
		unsigned d = (unsigned)(s[i] - '0');
		if (v > (UINTMAX_MAX - d) / 10)
			return -1;
		v = v * 10 + d;
	}
	*out = v;
	return 0;
}

/*
 * Copy explicitly requested host files into the target
 * (--file SRC:[UID:[GID:]]DEST).  This is the only way host files enter the
 * target, and only on request.
 */
static int copy_user_files(const char *root, const struct strvec *files, char **err)
{
	for (size_t i = 0; i < files->n; i++) {
		const char *spec = files->v[i];
		const char *colon = strchr(spec, ':');
		if (!colon || colon == spec || !colon[1]) {
			rb_error(err,
				 "--file expects SRC:[UID:[GID:]]DEST (got \"%s\")",
				 spec);
			return -1;
		}
		char *src = xstrndup(spec, (size_t)(colon - spec));
		const char *p = colon + 1;
		const char *destrel = p;
		uid_t uid = (uid_t)-1;
		gid_t gid = (gid_t)-1;
		if (*p >= '0' && *p <= '9') {
			const char *q = p;
			while (*q >= '0' && *q <= '9')
				q++;
			if (*q == ':') {
				uintmax_t v;
				if (parse_owner_id(p, (size_t)(q - p), &v) != 0 ||
				    v >= (uintmax_t)((uid_t)-1)) {
					rb_error(err, "invalid UID in --file \"%s\"",
						 spec);
					free(src);
					return -1;
				}
				uid = (uid_t)v;
				q++;
				if (*q >= '0' && *q <= '9') {
					const char *r = q;
					while (*r >= '0' && *r <= '9')
						r++;
					if (*r == ':') {
						if (parse_owner_id(q, (size_t)(r - q),
								   &v) != 0 ||
						    v >= (uintmax_t)((gid_t)-1)) {
							rb_error(err,
								 "invalid GID in --file \"%s\"",
								 spec);
							free(src);
							return -1;
						}
						gid = (gid_t)v;
						q = r + 1;
					}
				}
				destrel = q;
			}
		}
		if (!*destrel) {
			rb_error(err,
				 "--file expects SRC:[UID:[GID:]]DEST (got \"%s\")",
				 spec);
			free(src);
			return -1;
		}
		size_t dl = strlen(destrel);
		if (destrel[dl - 1] == '/') {
			rb_error(err,
				 "--file destination must name a file, not a directory: \"%s\"",
				 destrel);
			free(src);
			return -1;
		}
		if (rb_copy_file_into_target(root, destrel, src, 0644, 1,
					     uid, gid, NULL, err) != 0) {
			free(src);
			return -1;
		}
		LOGI("bootstrap: copied %s -> %s", src, destrel);
		free(src);
	}
	return 0;
}

static void dedupe_push(struct strvec *out, const char *s)
{
	if (s && *s && !sv_contains(out, s))
		sv_push(out, s);
}

/* ------------------------------------------------------------------ */
/* print mode                                                         */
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

/* ------------------------------------------------------------------ */
/* stage 2                                                            */
/* ------------------------------------------------------------------ */
/* Staged RPMs are copied into the target here so the authoritative install can
 * run with the target's own package manager and no repository access.  The
 * bootstrap set and the optional weak-dependency set are staged together and
 * installed in a single transaction. */
#define STAGED_RPMS RB_TARGET_SCRATCH_DIR "/rpms"

struct staged_rpms {
	const char *subdir;
	struct strvec paths;
	struct strvec created;
};

static void staged_rpms_init(struct staged_rpms *staged)
{
	staged->subdir = STAGED_RPMS;
	sv_init(&staged->paths);
	sv_init(&staged->created);
}

static void staged_rpms_free(struct staged_rpms *staged)
{
	sv_free(&staged->paths);
	sv_free(&staged->created);
	memset(staged, 0, sizeof *staged);
}

static int stage_rpms(const char *root, struct staged_rpms *staged,
		      const struct pkglist *packages,
		      const struct pkglist *weak_packages, char **err)
{
	if (rb_secure_mkdir_p(root, staged->subdir, 0700, &staged->created,
			      err) != 0)
		return -1;
	const struct pkglist *lists[] = { packages, weak_packages, NULL };
	int rc = 0;
	for (size_t li = 0; lists[li] && rc == 0; li++) {
		for (size_t i = 0; i < lists[li]->n; i++) {
			const struct pkg *pkg = &lists[li]->v[i];
			const char *src = pkg->path;
			char *name = pkg_rpm_filename(pkg);
			if (!name) {
				char *nev = pkg_nevra(pkg);
				rb_error(err,
					 "package %s has no usable RPM filename",
					 nev);
				free(nev);
				rc = -1;
				break;
			}
			char *rel = xasprintf("%s/%s", staged->subdir, name);
			char *tpath = xasprintf("/%s", rel);
			if (sv_contains(&staged->paths, tpath)) {
				rb_error(err,
					 "duplicate staged RPM filename %s",
					 name);
				free(tpath);
				free(rel);
				free(name);
				rc = -1;
				break;
			}
			if (rb_copy_file_into_target(root, rel, src, 0644,
						     0, (uid_t)-1, (gid_t)-1,
						     NULL, err) != 0) {
				free(tpath);
				free(rel);
				free(name);
				rc = -1;
				break;
			}
			sv_push_owned(&staged->paths, tpath);
			free(rel);
			free(name);
		}
	}
	if (rc == 0)
		LOGI("bootstrap: staged %zu RPMs in %s for the local install",
		     staged->paths.n, staged->subdir);
	return rc;
}

static int remove_staged_rpms(const char *root, const struct staged_rpms *staged,
			      char **err)
{
	int rc = 0;
	for (size_t i = 0; i < staged->paths.n; i++) {
		const char *rel = staged->paths.v[i];
		char *p = NULL;
		char *perr = NULL;
		if (rb_resolve_target_path(root, rel, &p, &perr) != 0) {
			rb_error(err, "cannot resolve staged RPM %s: %s", rel,
				 perr ? perr : "?");
			free(perr);
			rc = -1;
			continue;
		}
		if (unlink(p) != 0 && errno != ENOENT) {
			rb_error(err, "cannot remove staged RPM %s: %s", p,
				 strerror(errno));
			rc = -1;
		}
		free(p);
	}

	/* Remove only the empty directories this run created, deepest first.
	 * Ancestors may have been populated by the install and are left in place. */
	for (size_t i = staged->created.n; i-- > 0;) {
		char *p = NULL;
		char *perr = NULL;
		if (rb_resolve_target_path(root, staged->created.v[i], &p,
					   &perr) != 0) {
			rb_error(err, "cannot resolve staging directory %s: %s",
				 staged->created.v[i], perr ? perr : "?");
			free(perr);
			rc = -1;
			continue;
		}
		if (rmdir(p) != 0 && errno != ENOENT && errno != ENOTEMPTY &&
		    errno != ENOTDIR) {
			rb_error(err, "cannot remove staging directory %s: %s",
				 p, strerror(errno));
			rc = -1;
		}
		free(p);
	}
	return rc;
}

/*
 * Install the staged RPMs with the target's own package manager.  This is the
 * authoritative local install: it uses exactly the RPMs resolved and verified
 * in Stage 0 (bootstrap set plus any optional weak-dependency packages), needs
 * no repository metadata and therefore no releasever.
 */
static int install_staged_rpms(const struct pm_context *ctx,
			       const struct pm_driver *pm,
			       const struct staged_rpms *staged,
			       int gpg_disabled, char **err)
{
	if (staged->paths.n == 0) {
		rb_error(err, "no staged RPMs to install in %s/%s", ctx->root,
			 staged->subdir);
		return -1;
	}
	LOGI("bootstrap: locally installing %zu staged RPMs with the target %s (offline)",
	     staged->paths.n, ctx->pm_path);
	int rc = pm->install_local(ctx, &staged->paths, gpg_disabled, err);
	if (rc == 0 && remove_staged_rpms(ctx->root, staged, err) != 0)
		return -1;
	return rc;
}

static int check_target_root(const char *root, char **err)
{
	if (!root || !*root) {
		rb_error(err, "target root path is empty");
		return -1;
	}
	struct stat st;
	if (lstat(root, &st) != 0) {
		if (errno == ENOENT)
			return 0;
		rb_error(err, "cannot inspect target %s: %s", root, strerror(errno));
		return -1;
	}
	if (!S_ISDIR(st.st_mode)) {
		rb_error(err, "target %s exists and is not a directory", root);
		return -1;
	}
	DIR *d = opendir(root);
	if (!d) {
		rb_error(err, "cannot open target %s: %s", root, strerror(errno));
		return -1;
	}
	int nonempty = 0;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) {
			nonempty = 1;
			break;
		}
	}
	closedir(d);
	if (nonempty) {
		rb_error(err, "target directory %s is not empty", root);
		return -1;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* main orchestration                                                 */
/* ------------------------------------------------------------------ */
/* bootstrap orchestration state                                      */
/* ------------------------------------------------------------------ */
struct bctx {
	struct boot_opts *o;
	const struct pm_driver *pm;
	struct rpm_ctx rpm;
	struct repo_meta *metas;
	size_t nmetas;
	struct pkglist bootstrap;
	struct pkglist weak;
	struct strvec slpaths;
	struct strvec sltargets;
	struct strvec key_paths;
	struct staged_rpms staged;
	struct dl_opts dl;
	char *err;
	char *arch;
	char *pm_path;
	int want_weak;
};

static void bctx_init(struct bctx *c, struct boot_opts *o,
		      const struct pm_driver *pm)
{
	memset(c, 0, sizeof *c);
	c->o = o;
	c->pm = pm;
	pkglist_init(&c->bootstrap);
	pkglist_init(&c->weak);
	sv_init(&c->slpaths);
	sv_init(&c->sltargets);
	sv_init(&c->key_paths);
	staged_rpms_init(&c->staged);
	c->dl.cache_dir = default_cache_dir();
}

static void bctx_free(struct bctx *c)
{
	free(c->err);
	sv_free(&c->slpaths);
	sv_free(&c->sltargets);
	pkglist_free(&c->bootstrap);
	pkglist_free(&c->weak);
	sv_free(&c->key_paths);
	staged_rpms_free(&c->staged);
	if (c->metas) {
		for (size_t i = 0; i < c->nmetas; i++)
			repo_meta_free(&c->metas[i]);
		free(c->metas);
	}
	rpm_ctx_free(&c->rpm);
	free(c->arch);
	free(c->pm_path);
}

static void resolve_arch(struct bctx *c)
{
	c->arch = xstrdup(c->o->arch);
	LOGI("bootstrap: target architecture %s", c->arch);
}

static int load_bootstrap_keys(struct bctx *c)
{
	if (rpm_ctx_init(&c->rpm, &c->err) != 0) {
		LOGE("%s", c->err ? c->err : "RPM initialization failed");
		return -1;
	}
	size_t keyseq = 0;
	for (size_t i = 0; i < c->o->gpg_keys.n; i++) {
		char *kp = key_resolve_host_ref(c->o->gpg_keys.v[i], &c->dl,
						"key", &keyseq, &c->err);
		if (!kp) {
			LOGE("bootstrap: signing key: %s",
			     c->err ? c->err : "?");
			return -1;
		}
		if (rpm_ctx_add_key(&c->rpm, kp, &c->err) != 0) {
			LOGE("bootstrap: %s", c->err ? c->err : "key error");
			free(kp);
			return -1;
		}
		sv_push_owned(&c->key_paths, kp);
	}
	if (rpm_ctx_have_keys(&c->rpm))
		LOGI("bootstrap: host keyring has %d keys", c->rpm.nkeys);
	return 0;
}

static int fetch_repositories(struct bctx *c)
{
	struct boot_opts *o = c->o;
	c->metas = xcalloc(o->repos.n ? o->repos.n : 1, sizeof(*c->metas));
	for (size_t i = 0; i < o->repos.n; i++) {
		char *id = xasprintf("repo%zu", i + 1);
		c->nmetas++;
		int rc = repo_fetch_metadata(id, o->repos.v[i], &c->dl,
					     &c->metas[i], &c->err);
		free(id);
		if (rc != 0) {
			LOGE("%s", c->err ? c->err : "metadata error");
			return -1;
		}
	}
	return 0;
}

static int solve_runtime(struct bctx *c)
{
	struct boot_opts *o = c->o;
	/*
	 * The seed explicitly names rpm, the shell capability, the
	 * --early-include packages and executable path candidates for the
	 * selected package manager driver.
	 */
	struct strvec seed, pm_seed, required_seeds;
	sv_init(&seed);
	sv_init(&pm_seed);
	sv_init(&required_seeds);
	dedupe_push(&seed, "/usr/bin/rpm");
	dedupe_push(&seed, "/bin/sh");
	dedupe_push(&seed, "/usr/bin/sh");
	for (size_t i = 0; i < o->early_include.n; i++)
		dedupe_push(&required_seeds, o->early_include.v[i]);
	pm_push_seed_paths(c->pm, &pm_seed);

	struct seed_group seeds[] = {
		{ &seed, SEED_CAPABILITY },
		{ &pm_seed, SEED_CANDIDATE },
		{ &required_seeds, SEED_REQUIRED },
	};
	c->want_weak = o->with_recommends && !o->bootstrap_only &&
		       !o->print_bootstrap;
	int solve_rc = solve_bootstrap(c->metas, c->nmetas, seeds,
				       sizeof seeds / sizeof seeds[0], c->arch,
				       &c->bootstrap,
				       c->want_weak ? &c->weak : NULL,
				       &c->err);
	sv_free(&seed);
	sv_free(&pm_seed);
	sv_free(&required_seeds);
	if (solve_rc != 0) {
		LOGE("%s", c->err ? c->err : "solver error");
		return -1;
	}
	LOGI("bootstrap: resolved %zu packages for the bootstrap runtime",
	     c->bootstrap.n);
	if (c->want_weak)
		LOGI("bootstrap: resolved %zu weak-dependency packages",
		     c->weak.n);
	return 0;
}

static int download_package_list(struct bctx *c, struct pkglist *pkgs,
				 const char *kind, int collect_symlinks)
{
	int host_have_keys = rpm_ctx_have_keys(&c->rpm);
	for (size_t i = 0; i < pkgs->n; i++) {
		char *path = NULL;
		if (package_download(&c->dl, &pkgs->v[i], &path,
				     &c->err) != 0) {
			char *nev = pkg_nevra(&pkgs->v[i]);
			LOGE("bootstrap: downloading %s %s: %s", kind, nev,
			     c->err ? c->err : "?");
			free(nev);
			return -1;
		}
		if (rpm_verify_package(&c->rpm, path, host_have_keys,
				       collect_symlinks ? &c->slpaths : NULL,
				       collect_symlinks ? &c->sltargets : NULL,
				       &c->err) != 0) {
			char *nev = pkg_nevra(&pkgs->v[i]);
			LOGE("bootstrap: %s %s: %s", kind, nev,
			     c->err ? c->err : "verification failed");
			free(nev);
			free(path);
			return -1;
		}
		pkgs->v[i].path = path;
	}
	return 0;
}

static int download_runtime(struct bctx *c)
{
	if (c->key_paths.n == 0) {
		LOGW("bootstrap: no signing keys supplied; host-side GPG verification disabled");
		rpm_ctx_disable_signatures(&c->rpm);
	} else if (!rpm_ctx_have_keys(&c->rpm)) {
		LOGW("bootstrap: host-side OpenPGP verification unavailable; verifying package digests only");
		rpm_ctx_disable_signatures(&c->rpm);
	}
	if (download_package_list(c, &c->bootstrap, "bootstrap package", 1) != 0)
		return -1;
	if (c->want_weak &&
	    download_package_list(c, &c->weak, "weak dependency", 0) != 0)
		return -1;
	LOGI("bootstrap: downloaded and verified %zu bootstrap packages",
	     c->bootstrap.n);
	if (c->want_weak)
		LOGI("bootstrap: downloaded and verified %zu weak-dependency packages",
		     c->weak.n);
	return 0;
}

static int extract_stage1(struct bctx *c)
{
	struct boot_opts *o = c->o;
	if (mkdir_p(o->root, 0755) != 0) {
		rb_error(&c->err, "cannot create target root %s: %s", o->root,
			 strerror(errno));
		LOGE("bootstrap: %s", c->err);
		return -1;
	}
	/*
	 * Materialise directory symlinks (for example /lib64 -> usr/lib64)
	 * before extracting files, so files whose paths run through such a
	 * symlink are written to the real location instead of creating a
	 * conflicting directory.
	 */
	if (rpm_create_symlinks(o->root, &c->slpaths, &c->sltargets,
				&c->err) != 0) {
		LOGE("bootstrap: symlink pre-creation: %s",
		     c->err ? c->err : "?");
		return -1;
	}
	for (size_t i = 0; i < c->bootstrap.n; i++) {
		char *nev = pkg_nevra(&c->bootstrap.v[i]);
		if (rpm_verify_extract(&c->rpm, c->bootstrap.v[i].path,
				       o->root,
				       rpm_ctx_have_keys(&c->rpm),
				       &c->err) != 0) {
			LOGE("bootstrap: extracting %s: %s", nev,
			     c->err ? c->err : "?");
			free(nev);
			return -1;
		}
		free(nev);
	}
	LOGI("bootstrap: extracted %zu packages into %s",
	     c->bootstrap.n, o->root);
	if (o->files.n && copy_user_files(o->root, &o->files, &c->err) != 0) {
		LOGE("%s", c->err ? c->err : "copying --file entries failed");
		return -1;
	}
	return 0;
}

static void refresh_ldconfig(const char *root, char **err)
{
	/*
	 * Some distributions place runtime libraries in non-default
	 * directories configured via ld.so.conf.d and rely on post-install
	 * scriptlets to build ld.so.cache.  Refresh the target loader cache
	 * from the extracted configuration before executing target binaries.
	 */
	static const char *const ldconfig_paths[] = {
		"/sbin/ldconfig",
		"/usr/sbin/ldconfig",
		"/usr/bin/ldconfig",
		"/bin/ldconfig",
		NULL
	};
	const char *ldconfig = NULL;
	for (size_t i = 0; ldconfig_paths[i]; i++) {
		if (rb_target_access(root, ldconfig_paths[i] + 1, X_OK) == 0) {
			ldconfig = ldconfig_paths[i];
			break;
		}
	}
	if (!ldconfig)
		return;
	char *ld_argv[] = { (char *)ldconfig, NULL };
	if (ns_run(root, ld_argv, err) != 0) {
		LOGW("bootstrap: target ldconfig: %s", err && *err ? *err : "failed");
		if (err && *err) {
			free(*err);
			*err = NULL;
		}
	}
}

static int check_target_runtime(struct bctx *c)
{
	static const char *const shells[] = { "/bin/sh", "/usr/bin/sh" };
	const char *shell = NULL;
	for (size_t i = 0; i < sizeof(shells) / sizeof(shells[0]); i++) {
		if (rb_target_access(c->o->root, shells[i] + 1, X_OK) == 0) {
			shell = shells[i];
			break;
		}
	}
	if (!shell) {
		rb_error(&c->err, "target shell not found at /bin/sh or /usr/bin/sh");
		LOGE("bootstrap: target runtime is not executable: %s", c->err);
		return -1;
	}
	char *sh_argv[] = { (char *)shell, "-c", "exit 0", NULL };
	char *rpm_argv[] = { "/usr/bin/rpm", "--version", NULL };
	if (ns_run(c->o->root, sh_argv, &c->err) != 0 ||
	    ns_run(c->o->root, rpm_argv, &c->err) != 0) {
		LOGE("bootstrap: target runtime is not executable");
		return -1;
	}
	return 0;
}

static int init_target_rpmdb(struct bctx *c)
{
	char *initdb = rb_target_access(c->o->root, "usr/bin/rpmdb",
					X_OK) == 0
		? "/usr/bin/rpmdb" : "/usr/bin/rpm";
	char *init_argv[] = { initdb, "--initdb", NULL };
	if (ns_run(c->o->root, init_argv, &c->err) != 0) {
		LOGE("bootstrap: initializing target rpmdb: %s",
		     c->err ? c->err : "?");
		return -1;
	}
	return 0;
}

static int import_bootstrap_keys(struct bctx *c, const struct pm_context *ctx,
				 int *gpg_disabled)
{
	*gpg_disabled = 1;
	if (c->key_paths.n == 0) {
		LOGW("bootstrap: no signing keys supplied; target Stage 2 GPG verification disabled");
		return 0;
	}
	for (size_t i = 0; i < c->key_paths.n; i++) {
		char *detail = NULL;
		if (key_import(ctx->root, c->key_paths.v[i], ctx->key_seq,
			       &detail) != 0) {
			LOGE("bootstrap: importing signing key %s: %s",
			     c->key_paths.v[i], detail ? detail : "failed");
			free(detail);
			return -1;
		}
		free(detail);
	}
	LOGI("bootstrap: imported %zu bootstrap signing keys into the target",
	     c->key_paths.n);
	*gpg_disabled = 0;
	return 0;
}

static int run_stage2_target(struct bctx *c, const struct pm_context *ctx,
			     int gpg_disabled)
{
	if (c->want_weak) {
		if (c->weak.n > 0)
			LOGI("bootstrap: Stage 2 install includes %zu weak-dependency packages",
			     c->weak.n);
		else
			LOGI("bootstrap: no weak dependencies to install");
	}
	if (install_staged_rpms(ctx, c->pm, &c->staged, gpg_disabled,
				&c->err) != 0) {
		LOGE("bootstrap: local install failed: %s",
		     c->err ? c->err : "?");
		return -1;
	}
	return 0;
}

static int run_target_stages(struct bctx *c)
{
	struct boot_opts *o = c->o;
	int gpg_disabled = 1;
	size_t keyseq = 0;
	struct pm_context pctx = {
		.root = o->root,
		.pm_path = c->pm_path,
		.key_seq = &keyseq,
	};

	refresh_ldconfig(o->root, &c->err);
	if (check_target_runtime(c) != 0)
		return -1;
	if (init_target_rpmdb(c) != 0)
		return -1;
	if (import_bootstrap_keys(c, &pctx, &gpg_disabled) != 0)
		return -1;
	if (run_stage2_target(c, &pctx, gpg_disabled) != 0)
		return -1;
	return 0;
}

int bootstrap_run(struct boot_opts *o)
{
	/* --package-manager is validated by main() before calling this. */
	const struct pm_driver *pm = pm_driver_for(o->package_manager);
	struct bctx c;
	bctx_init(&c, o, pm);
	int ret = 1;

	resolve_arch(&c);
	if (fetch_repositories(&c) != 0)
		goto out;
	if (solve_runtime(&c) != 0)
		goto out;
	if (o->print_bootstrap) {
		print_bootstrap(&c.bootstrap);
		ret = 0;
		goto out;
	}
	if (geteuid() != 0) {
		LOGE("bootstrap: root privileges are required (run as root or via sudo)");
		goto out;
	}
	if (check_target_root(o->root, &c.err) != 0) {
		LOGE("bootstrap: %s", c.err ? c.err : "invalid target");
		goto out;
	}
	if (load_bootstrap_keys(&c) != 0)
		goto out;
	if (download_runtime(&c) != 0)
		goto out;
	if (extract_stage1(&c) != 0)
		goto out;
	if (o->bootstrap_only) {
		if (o->with_recommends)
			LOGI("bootstrap: --bootstrap-only: weak-dependency packages not installed");
		LOGI("bootstrap: --bootstrap-only: stopped after Stage 1 extraction; "
		     "root is not runnable");
		ret = 0;
		goto out;
	}
	c.pm_path = pm_resolve_binary(o->root, c.pm);
	if (!c.pm_path) {
		LOGE("bootstrap: package manager %s not found in target",
		     c.pm->name);
		goto out;
	}
	LOGI("bootstrap: package manager %s at %s", c.pm->name, c.pm_path);
	const struct pkglist *weak = c.want_weak ? &c.weak : NULL;
	if (stage_rpms(o->root, &c.staged, &c.bootstrap, weak,
		       &c.err) != 0) {
		LOGE("%s", c.err ? c.err : "staging RPMs failed");
		goto out;
	}
	if (run_target_stages(&c) != 0)
		goto out;
	LOGI("bootstrap: generic %s root filesystem complete at %s",
	     c.arch, o->root);
	ret = 0;
out:
	bctx_free(&c);
	return ret;
}
