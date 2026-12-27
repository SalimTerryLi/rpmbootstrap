#define _GNU_SOURCE
#include <rb/rb.h>

#include <ctype.h>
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

#include <librepo/repoconf.h>

static char *target_dnf(const char *root);

struct target_repo_vars {
	char *arch;
	char *basearch;
	char *releasever;
	char *releasever_major;
	char *releasever_minor;
};

static void target_repo_vars_free(struct target_repo_vars *v)
{
	free(v->arch);
	free(v->basearch);
	free(v->releasever);
	free(v->releasever_major);
	free(v->releasever_minor);
	memset(v, 0, sizeof *v);
}

static void replace_string(char **slot, const char *value)
{
	free(*slot);
	*slot = value ? xstrdup(value) : NULL;
}

static char *read_os_release_version(const char *root)
{
	char *p = path_join(root, "etc/os-release");
	size_t len = 0;
	char *data = read_file(p, &len);
	free(p);
	if (!data)
		return NULL;
	char *result = NULL;
	char *save = NULL;
	for (char *line = strtok_r(data, "\n", &save); line;
	     line = strtok_r(NULL, "\n", &save)) {
		if (strncmp(line, "VERSION_ID=", 11) != 0)
			continue;
		char *v = line + 11;
		size_t l = strlen(v);
		while (l && (v[l - 1] == '\r' || v[l - 1] == ' ' || v[l - 1] == '\t'))
			v[--l] = 0;
		if (*v == '"' || *v == '\'') {
			char quote = *v++;
			char *end = strrchr(v, quote);
			if (end)
				*end = 0;
		}
		if (*v)
			result = xstrdup(v);
		break;
	}
	free(data);
	return result;
}

static void target_repo_vars_resolve(const struct ns_config *cfg,
				     const char *root, const char *arch,
				     struct target_repo_vars *v, char **err)
{
	memset(v, 0, sizeof *v);
	v->arch = xstrdup(arch);
	v->basearch = xstrdup(arch_basearch(arch));

	char *dnf_arch = NULL;
	char *dnf_basearch = NULL;
	char *dnf = target_dnf(root);
	if (dnf) {
		char *argv[] = { dnf, "--dump-variables", NULL };
		char *out = NULL;
		size_t outlen = 0;
		if (ns_output(cfg, argv, &out, &outlen, err) == 0 && out) {
			char *copy = xstrdup(out);
			char *save = NULL;
			for (char *line = strtok_r(copy, "\n", &save); line;
			     line = strtok_r(NULL, "\n", &save)) {
				char *eq = strstr(line, " = ");
				if (!eq)
					continue;
				*eq = 0;
				char *key = line;
				char *val = eq + 3;
				while (*key == ' ' || *key == '\t')
					key++;
				while (*val == ' ' || *val == '\t')
					val++;
				if (strcmp(key, "arch") == 0 && !dnf_arch && *val)
					dnf_arch = xstrdup(val);
				else if (strcmp(key, "basearch") == 0 && !dnf_basearch && *val)
					dnf_basearch = xstrdup(val);
				else if (strcmp(key, "releasever") == 0 && !v->releasever && *val)
					v->releasever = xstrdup(val);
				else if (strcmp(key, "releasever_major") == 0 &&
					 !v->releasever_major && *val)
					v->releasever_major = xstrdup(val);
				else if (strcmp(key, "releasever_minor") == 0 &&
					 !v->releasever_minor && *val)
					v->releasever_minor = xstrdup(val);
			}
			free(copy);
		}
		free(out);
		free(dnf);
	} else {
		if (err && *err) {
			free(*err);
			*err = NULL;
		}
	}
	if (dnf_arch && strcmp(dnf_arch, arch) == 0 && dnf_basearch &&
	    *dnf_basearch) {
		replace_string(&v->basearch, dnf_basearch);
	}
	free(dnf_arch);
	free(dnf_basearch);
	if (!v->releasever) {
		char *rel = read_os_release_version(root);
		if (rel)
			v->releasever = rel;
	}
	if (!v->releasever_major && v->releasever) {
		const char *dot = strchr(v->releasever, '.');
		v->releasever_major = dot
			? xstrndup(v->releasever, (size_t)(dot - v->releasever))
			: xstrdup(v->releasever);
	}
	if (!v->releasever_minor) {
		const char *dot = v->releasever ? strchr(v->releasever, '.') : NULL;
		v->releasever_minor = xstrdup(dot ? dot + 1 : "");
	}
}

static const char *repo_var_lookup(const struct target_repo_vars *v,
				   const char *name, size_t len)
{
	const char *val = NULL;
	if (len == 4 && strncmp(name, "arch", len) == 0)
		val = v->arch;
	else if (len == 8 && strncmp(name, "basearch", len) == 0)
		val = v->basearch;
	else if (len == 10 && strncmp(name, "releasever", len) == 0)
		val = v->releasever;
	else if (len == 16 && strncmp(name, "releasever_major", len) == 0)
		val = v->releasever_major;
	else if (len == 16 && strncmp(name, "releasever_minor", len) == 0)
		val = v->releasever_minor;
	return val;
}

static void append_buf(char **buf, size_t *cap, size_t *len,
		       const char *s, size_t n)
{
	while (*len + n + 1 > *cap) {
		*cap = *cap ? *cap * 2 : 64;
		*buf = xrealloc(*buf, *cap);
	}
	memcpy(*buf + *len, s, n);
	*len += n;
	(*buf)[*len] = 0;
}

static char *expand_repo_vars(const char *s, const struct target_repo_vars *v)
{
	char *out = NULL;
	size_t cap = 0, len = 0;
	append_buf(&out, &cap, &len, "", 0);
	for (const char *p = s; *p;) {
		if (*p == '$') {
			const char *name = NULL, *after = NULL;
			size_t nlen = 0;
			if (p[1] == '{') {
				const char *end = strchr(p + 2, '}');
				if (end) {
					name = p + 2;
					nlen = (size_t)(end - name);
					after = end + 1;
				}
			} else if (p[1] && (isalnum((unsigned char)p[1]) || p[1] == '_')) {
				const char *q = p + 1;
				while (*q && (isalnum((unsigned char)*q) || *q == '_'))
					q++;
				name = p + 1;
				nlen = (size_t)(q - name);
				after = q;
			}
			if (name) {
				const char *val = repo_var_lookup(v, name, nlen);
				if (val) {
					append_buf(&out, &cap, &len, val, strlen(val));
					p = after;
					continue;
				}
			}
		}
		append_buf(&out, &cap, &len, p, 1);
		p++;
	}
	return out;
}

static int import_key_target_path(const struct ns_config *cfg,
				  const char *target_path, char **detail)
{
	char *argv[] = { "/usr/bin/rpm", "--import", (char *)target_path, NULL };
	char *out = NULL;
	size_t outlen = 0;
	int rc = ns_output(cfg, argv, &out, &outlen, NULL);
	if (detail && rc != 0 && out && *out) {
		char *nl = strchr(out, '\n');
		if (nl)
			*nl = 0;
		*detail = xstrdup(out);
	}
	free(out);
	return rc;
}

static int import_key_target_temp(const struct ns_config *cfg, const char *root,
				  const char *host_src, size_t *seq,
				  char **detail)
{
	char *rel = xasprintf("var/lib/rpmbootstrap/.tmp-key-%zu", (*seq)++);
	char *dst = path_join(root, rel);
	char *dir = path_join(root, "var/lib/rpmbootstrap");
	mkdir_p(dir, 0700);
	free(dir);

	int rc = -1;
	if (copy_file(host_src, dst) != 0) {
		rb_error(detail, "cannot copy key into target");
	} else {
		chmod(dst, 0600);
		char *tpath = xasprintf("/%s", rel);
		rc = import_key_target_path(cfg, tpath, detail);
		free(tpath);
	}
	unlink(dst);
	free(dst);
	free(rel);
	return rc;
}

static int import_target_repo_keys(const struct ns_config *cfg, const char *root,
				   const struct dl_opts *dl, const char *arch,
				   size_t *seq)
{
	struct target_repo_vars vars;
	char *verr = NULL;
	target_repo_vars_resolve(cfg, root, arch, &vars, &verr);
	if (verr) {
		LOGD("bootstrap: target variables: %s", verr);
		free(verr);
	}

	LrYumRepoConfs *confs = lr_yum_repoconfs_init();
	static const char *const repodirs[] = {
		"etc/yum.repos.d",
		"etc/dnf/repos.d",
		"etc/yum/repos.d",
		NULL
	};
	GError *gerr = NULL;
	for (size_t i = 0; repodirs[i]; i++) {
		char *dir = path_join(root, repodirs[i]);
		if (access(dir, F_OK) == 0 &&
		    !lr_yum_repoconfs_load_dir(confs, dir, &gerr)) {
			LOGW("bootstrap: parsing %s: %s", dir,
			     gerr ? gerr->message : "?");
			if (gerr) {
				g_error_free(gerr);
				gerr = NULL;
			}
		}
		free(dir);
	}

	int imported = 0;
	struct strvec seen_keys;
	sv_init(&seen_keys);
	GSList *list = lr_yum_repoconfs_get_list(confs, &gerr);
	if (gerr) {
		g_error_free(gerr);
		gerr = NULL;
	}
	for (GSList *it = list; it; it = it->next) {
		LrYumRepoConf *conf = it->data;
		char *id = NULL;
		long enabled = 1;
		long gpgcheck = 1;
		char **gpgkeys = NULL;

		if (!lr_yum_repoconf_getinfo(conf, &gerr, LR_YRC_ID, &id) || !id)
			continue;
		if (!lr_yum_repoconf_getinfo(conf, &gerr, LR_YRC_ENABLED, &enabled)) {
			if (gerr) { g_error_free(gerr); gerr = NULL; }
			enabled = 1;
		}
		if (enabled == 0) {
			g_free(id);
			continue;
		}
		if (!lr_yum_repoconf_getinfo(conf, &gerr, LR_YRC_GPGCHECK, &gpgcheck)) {
			if (gerr) { g_error_free(gerr); gerr = NULL; }
			gpgcheck = 1;
		}
		if (gpgcheck == 0) {
			g_free(id);
			continue;
		}
		if (!lr_yum_repoconf_getinfo(conf, &gerr, LR_YRC_GPGKEY, &gpgkeys)) {
			if (gerr) { g_error_free(gerr); gerr = NULL; }
			g_free(id);
			continue;
		}
		for (char **kp = gpgkeys; kp && *kp; kp++) {
			char *url = expand_repo_vars(*kp, &vars);
			if (sv_contains(&seen_keys, url)) {
				free(url);
				continue;
			}
			sv_push(&seen_keys, url);
			char *detail = NULL;
			if (strncmp(url, "file://", 7) == 0 && url[7] == '/') {
				const char *target_path = url + 7;
				if (import_key_target_path(cfg, target_path, &detail) == 0)
					imported++;
				else
					LOGD("bootstrap: repo %s key %s failed: %s",
					     id, target_path, detail ? detail : "?");
			} else if (url[0] == '/') {
				if (import_key_target_path(cfg, url, &detail) == 0)
					imported++;
				else
					LOGD("bootstrap: repo %s key %s failed: %s",
					     id, url, detail ? detail : "?");
			} else if (strstr(url, "://")) {
				char *cache_path = xasprintf("%s/keys/repo-key-%zu",
							     dl->cache_dir, (*seq)++);
				char *ferr = NULL;
				if (fetch_file(url, cache_path, &ferr) != 0) {
					LOGW("bootstrap: fetching repository signing key %s: %s",
					     url, ferr ? ferr : "?");
					if (ferr) {
						free(ferr);
						ferr = NULL;
					}
				} else if (import_key_target_temp(cfg, root, cache_path,
								  seq, &detail) == 0) {
					imported++;
				} else {
					LOGD("bootstrap: repo %s key %s failed: %s",
					     id, url, detail ? detail : "?");
				}
				unlink(cache_path);
				free(cache_path);
			} else {
				LOGW("bootstrap: unsupported repository key URL %s in repo %s",
				     url, id);
			}
			free(detail);
			free(url);
		}
		g_strfreev(gpgkeys);
		g_free(id);
	}
	sv_free(&seen_keys);
	lr_yum_repoconfs_free(confs);
	target_repo_vars_free(&vars);
	if (imported > 0)
		LOGI("bootstrap: imported %d repository signing keys into the target",
		     imported);
	return imported;
}

/* Staged RPMs are copied into the target here so the authoritative install can
 * run with the target's own package manager and no repository access.  The
 * bootstrap set and the optional weak-dependency set are staged together and
 * installed in a single transaction. */
#define STAGED_RPMS "var/cache/rpmbootstrap/rpms"

static int stage_rpms(const char *root, const struct strvec *rpms,
		      const char *subdir, size_t start, char **err)
{
	char *dir = path_join(root, subdir);
	if (mkdir_p(dir, 0700) != 0) {
		rb_error(err, "cannot create %s", dir);
		free(dir);
		return -1;
	}
	for (size_t i = 0; i < rpms->n; i++) {
		char *dst = xasprintf("%s/%04zu.rpm", dir, start + i);
		if (copy_file(rpms->v[i], dst) != 0) {
			rb_error(err, "cannot stage %s", rpms->v[i]);
			free(dst);
			free(dir);
			return -1;
		}
		free(dst);
	}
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
 * Install the staged RPMs with the target's own package manager.  This is the
 * authoritative local install: it uses exactly the RPMs resolved and verified
 * in Stage 0 (bootstrap set plus any optional weak-dependency packages), needs
 * no repository metadata (all repositories are disabled) and therefore no
 * releasever.  Using dnf keeps the install in the dnf history and records
 * install reasons; if the target has no dnf, fall back to rpm.
 */
static int install_staged_rpms(const struct ns_config *cfg, const char *root,
			       const char *subdir, int gpg_disabled, char **err)
{
	int n = staged_rpm_count(root, subdir);
	if (n <= 0) {
		rb_error(err, "no staged RPMs to install in %s/%s", root, subdir);
		return -1;
	}
	char *dnf = target_dnf(root);
	char *cmd;
	if (dnf) {
		const char *gpgopts = gpg_disabled
			? " --nogpgcheck --setopt=gpgcheck=False"
			  " --setopt=localpkg_gpgcheck=False"
			: " --setopt=localpkg_gpgcheck=True";
		cmd = xasprintf("exec %s --disablerepo='*' -y "
				"--setopt=install_weak_deps=False%s "
				"install /%s/*.rpm",
				dnf, gpgopts, subdir);
		LOGI("bootstrap: locally installing %d staged RPMs with the target dnf (offline)",
		     n);
	} else {
		cmd = xasprintf("exec /usr/bin/rpm -i /%s/*.rpm", subdir);
		LOGI("bootstrap: locally installing %d staged RPMs with the target rpm",
		     n);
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
		   const struct ns_config *cfg, char **err)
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
	sv_push(&args, o->with_recommends
		? "--setopt=install_weak_deps=True"
		: "--setopt=install_weak_deps=False");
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
	struct strvec key_paths;
	sv_init(&key_paths);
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
	/* Explicitly supplied signing keys (--gpg-key). */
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
			free(kp);
			continue;
		}
		sv_push_owned(&key_paths, kp);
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

	int want_weak = o->with_recommends && !o->bootstrap_only;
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

	if (o->print_bootstrap)
		print_bootstrap(&bootstrap);
	if (o->print_repos) {
		printf("# repositories for %s (%s)\n", distro, arch);
		for (size_t i = 0; i < nmetas; i++)
			printf("%s\t%s\n", metas[i].id, metas[i].baseurl);
	}
	if (o->print_bootstrap || o->print_repos) {
		ret = 0;
		goto out;
	}

	/* Full bootstrapping is designed to require root privileges. */
	if (geteuid() != 0) {
		LOGE("bootstrap: root privileges are required (run as root or via sudo)");
		goto out;
	}

	/* download + verify */
	/*
	 * Host-side GPG verification uses only explicitly supplied keys
	 * (--gpg-key).  If none are supplied, host-side GPG checking is
	 * implicitly disabled; no package is fetched to obtain keys.
	 */
	if (!rpm_ctx_have_keys(&ctx)) {
		LOGW("bootstrap: no signing keys supplied; host-side GPG verification disabled");
		rpm_ctx_disable_signatures(&ctx);
	}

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
			LOGI("bootstrap: --bootstrap-only: weak-dependency packages not installed");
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
	 * no repository access.  Optional weak-dependency RPMs are staged in the
	 * same directory so Stage 2 installs the complete set in one transaction.
	 */
	size_t staged_count = 0;
	if (stage_rpms(o->root, &downloaded, STAGED_RPMS, staged_count, &err) != 0) {
		LOGE("%s", err ? err : "staging RPMs failed");
		goto out;
	}
	staged_count += downloaded.n;
	if (stage_weak && weak_downloaded.n > 0) {
		if (stage_rpms(o->root, &weak_downloaded, STAGED_RPMS,
			       staged_count, &err) != 0) {
			LOGE("%s", err ? err : "staging weak-dependency RPMs failed");
			goto out;
		}
		staged_count += weak_downloaded.n;
	}
	LOGI("bootstrap: staged %zu RPMs in %s for the local install",
	     staged_count, STAGED_RPMS);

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
		 * Bootstrap keys are shared between host verification and target
		 * Stage 2 verification.  If none were supplied, Stage 2 runs
		 * without target-side GPG verification.
		 */
		int gpg_disabled = 1;
		size_t keyseq = 0;
		if (key_paths.n > 0) {
			int imported = 0;
			for (size_t i = 0; i < key_paths.n; i++) {
				char *detail = NULL;
				if (import_key_target_temp(&cfg, o->root,
							   key_paths.v[i], &keyseq,
							   &detail) == 0) {
					imported++;
				} else {
					LOGW("bootstrap: importing signing key %s: %s",
					     key_paths.v[i], detail ? detail : "failed");
				}
				free(detail);
			}
			if (imported > 0) {
				LOGI("bootstrap: imported %d bootstrap signing keys into the target",
				     imported);
				gpg_disabled = 0;
			} else {
				LOGE("bootstrap: failed to import bootstrap signing keys into the target");
				goto out;
			}
		} else {
			LOGW("bootstrap: no signing keys supplied; target Stage 2 GPG verification disabled");
		}

		/*
		 * Stage 2: the authoritative install of the bootstrap set, plus
		 * the weak-dependency set when --with-recommends is enabled,
		 * performed by the target's own package manager on the staged
		 * files.  This is entirely local (no repository metadata, no
		 * releasever) and installs exactly the versions that were resolved
		 * and verified in Stage 0.
		 */
		if (o->with_recommends) {
			if (recommends.n > 0)
				LOGI("bootstrap: install includes %zu weak-dependency packages",
				     recommends.n);
			else
				LOGI("bootstrap: no weak dependencies to install");
		}
		if (install_staged_rpms(&cfg, o->root, STAGED_RPMS,
					gpg_disabled, &err) != 0) {
			LOGE("bootstrap: local install failed: %s", err ? err : "?");
			goto out;
		}

		/*
		 * Import package-signing keys referenced by enabled target
		 * repositories after Stage 2 so the target is ready for later
		 * package operations even without --include.
		 */
		import_target_repo_keys(&cfg, o->root, &dl, arch, &keyseq);

		/*
		 * Stage 3: the extra packages (--include), resolved and installed
		 * by the target's own dnf from its repository configuration.  By
		 * now the release package is registered, so dnf determines
		 * releasever itself.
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
			if (run_dnf(o, &extras, &cfg, &err) != 0) {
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
	sv_free(&key_paths);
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
