/*
 * rpmbootstrap - build a minimal RPM bootstrap runtime on a foreign host.
 *
 * Native C implementation built directly on the official RPM ecosystem
 * libraries:
 *   - libsolv / libsolvext : RPM-MD metadata parsing, dependency solving
 *   - librpm               : package reading, signature verification (via the
 *                            in-tree libpgpr OpenPGP backend), payload
 *                            extraction and digest handling
 *   - librepo              : repository metadata and package downloading,
 *                            repomd.xml parsing
 *
 * Only the bootstrap orchestration is implemented here; RPM semantics are
 * delegated to the libraries above.
 */
#ifndef RB_RB_H
#define RB_RB_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define RB_VERSION "0.2.0"

/* ------------------------------------------------------------------ */
/* dynamic string vector                                              */
/* ------------------------------------------------------------------ */
struct strvec {
	char **v;
	size_t n, cap;
};

void sv_init(struct strvec *sv);
void sv_push(struct strvec *sv, const char *s);
void sv_push_owned(struct strvec *sv, char *s);
void sv_terminate(struct strvec *sv);
int sv_contains(const struct strvec *sv, const char *s);
void sv_free(struct strvec *sv);

/* ------------------------------------------------------------------ */
/* memory / strings / files / logging                                 */
/* ------------------------------------------------------------------ */
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xasprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

char *path_join(const char *a, const char *b);
int mkdir_p(const char *path, int mode);
int copy_file(const char *src, const char *dst);
int write_all(int fd, const void *buf, size_t len);
int write_file(const char *path, const void *data, size_t len);
char *read_file(const char *path, size_t *lenp);

void rb_error(char **err, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

enum rb_loglevel { RB_DEBUG = 0, RB_INFO = 1, RB_WARN = 2, RB_ERROR = 3 };
void rb_log_init(int level);
void rb_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#define LOGD(...) rb_log(RB_DEBUG, __VA_ARGS__)
#define LOGI(...) rb_log(RB_INFO, __VA_ARGS__)
#define LOGW(...) rb_log(RB_WARN, __VA_ARGS__)
#define LOGE(...) rb_log(RB_ERROR, __VA_ARGS__)

/* Verify the checksum of `path` against a hex digest using libsolv. */
int verify_checksum(const char *path, const char *type, const char *hex, char **err);
/* Convert a hex string to bytes; returns malloced buffer or NULL. */
unsigned char *hex2bin(const char *hex, size_t *lenp);

/* ------------------------------------------------------------------ */
/* repositories and architecture helpers                              */
/* ------------------------------------------------------------------ */
struct repo_spec {
	char *id;
	char *baseurl;
};

/*
 * Map an architecture alias (for example "amd64") to the canonical RPM
 * architecture, and an architecture to its RPM base architecture (for example
 * "i686" -> "i386").
 */
const char *arch_canon(const char *arch);
const char *arch_basearch(const char *arch);
/* Substitute {arch} {basearch} in a repository URL template. */
char *tmpl_expand(const char *tpl, const char *arch, const char *basearch);

/* ------------------------------------------------------------------ */
/* solved packages                                                    */
/* ------------------------------------------------------------------ */
struct pkg {
	char *name;
	char *evr;
	char *arch;
	char *location;      /* href within the repository */
	char *checksum;
	char *checksum_type;
	char *repo_id;
	char *baseurl;
};

struct pkglist {
	struct pkg *v;
	size_t n, cap;
};

void pkglist_init(struct pkglist *l);
void pkglist_push(struct pkglist *l, struct pkg *p); /* takes ownership */
void pkglist_free(struct pkglist *l);
char *pkg_nevra(const struct pkg *p);

/* ------------------------------------------------------------------ */
/* repository metadata + downloads (librepo)                          */
/* ------------------------------------------------------------------ */
struct repo_meta {
	char *id;
	char *baseurl;
	char *primary;    /* local path */
	char *filelists;  /* local path or NULL */
};

struct dl_opts {
	const char *cache_dir;
};

void repo_meta_init(struct repo_meta *m);
void repo_meta_free(struct repo_meta *m);

/* Download repomd.xml and the selected metadata for one repository. */
int repo_fetch_metadata(const struct repo_spec *spec, const char *arch,
			const struct dl_opts *opts, struct repo_meta *out, char **err);

/* Download a single package into the cache; returns its local path. */
int package_download(const struct dl_opts *opts, const struct pkg *p,
		     char **out_path, char **err);

/* Fetch a small file (e.g. a signing key) to dest. */
int fetch_file(const char *url, const char *dest, char **err);

/* ------------------------------------------------------------------ */
/* dependency solving (libsolv)                                       */
/* ------------------------------------------------------------------ */
int solve_bootstrap(struct repo_meta *metas, size_t nmetas,
		    const struct strvec *seed, const char *arch,
		    const struct strvec *excludes, struct pkglist *out,
		    struct pkglist *out_recommends, char **err);

/* ------------------------------------------------------------------ */
/* RPM operations (librpm)                                            */
/* ------------------------------------------------------------------ */

/* Name of an rpm file-digest algorithm (PGPHASHALGO_* value; 0 = MD5). */
const char *rb_digest_algo_name(int algo);
/* Non-zero for SHA-256/384/512 and SHA-3 (not SHA-224). */
int rb_digest_is_modern(int algo);

struct rpm_ctx {
	void *ts;        /* rpmts */
	void *keyring;   /* rpmKeyring */
	int nkeys;

	/* Detected package formats (for reporting). */
	unsigned int n_modern;  /* packages with modern digests */
	unsigned int n_legacy;  /* packages with MD5/SHA1 digests */
	unsigned int n_unknown; /* packages with an unrecognized digest */
	unsigned int n_sig_v4;  /* packages with a V4 OpenPGP signature */
	unsigned int n_sig_v3;  /* packages with a legacy V3 signature */
	unsigned int n_builder6; /* packages built by rpm 6+ */
	unsigned int n_builder4; /* packages built by rpm 1..4 */
};

int rpm_ctx_init(struct rpm_ctx *ctx, char **err);
void rpm_ctx_free(struct rpm_ctx *ctx);
int rpm_ctx_add_key(struct rpm_ctx *ctx, const char *path, char **err);
int rpm_ctx_have_keys(const struct rpm_ctx *ctx);
/* Skip OpenPGP signature processing on the host transaction set. */
void rpm_ctx_disable_signatures(struct rpm_ctx *ctx);

/* Verify a package's digests and (optionally) signature without extracting.
 * When sym_paths/sym_targets are non-NULL, every symlink in the package's file
 * list is appended (path and link target). */
int rpm_verify_package(struct rpm_ctx *ctx, const char *rpm_path, int require_sig,
		       struct strvec *sym_paths, struct strvec *sym_targets, char **err);

/*
 * Create the collected symlinks under root, shallowest first, so that later
 * extraction of files below them follows the links to their real locations.
 */
int rpm_create_symlinks(const char *root, const struct strvec *paths,
			const struct strvec *targets, char **err);

/*
 * Verify and extract one package into root.  When require_sig is set a valid
 * trusted signature is mandatory.  Extracted paths (absolute, as recorded in
 * the package) are appended to `files`.
 */
int rpm_verify_extract(struct rpm_ctx *ctx, const char *rpm_path, const char *root,
		       int require_sig, struct strvec *files, char **err);

/* ------------------------------------------------------------------ */
/* mount namespace + chroot                                           */
/* ------------------------------------------------------------------ */
struct mount_spec {
	char *source;
	char *target;
	char *type;
	struct strvec options;
};

struct ns_config {
	const char *root;
	const struct mount_spec *mounts;
	size_t nmounts;
};

/* Run argv inside root. Returns the child exit status (0 ok). */
int ns_run(const struct ns_config *cfg, char *const argv[], char **err);
/* Run argv and capture combined output. */
int ns_output(const struct ns_config *cfg, char *const argv[], char **out, size_t *outlen, char **err);

/* ------------------------------------------------------------------ */
/* manifest / cleanup                                                 */
/* ------------------------------------------------------------------ */
struct manifest {
	/* packages */
	struct strvec nevras;
	struct strvec repo_ids;
	struct strvec checksums;
	struct strvec checksum_types;
	struct strvec locations;
	/* extracted files, absolute paths */
	struct strvec files;
};

void manifest_init(struct manifest *m);
void manifest_free(struct manifest *m);
int manifest_save(const char *root, const struct manifest *m, char **err);
int manifest_remove(const char *root);

void cleanup_run(const struct ns_config *cfg, const char *root,
		struct manifest *m, const char *temp_resolv);

/* ------------------------------------------------------------------ */
/* bootstrap orchestration                                            */
/* ------------------------------------------------------------------ */
struct boot_opts {
	const char *arch;
	const char *root;
	struct strvec repos;         /* --early-repo */
	struct strvec early_include; /* --early-include */
	struct strvec include;       /* --include */
	struct strvec exclude;       /* --exclude */
	struct strvec gpg_keys;      /* --gpg-key */
	struct strvec files;         /* --file SRC:DEST */
	int bootstrap_only;
	int with_recommends;
	int verbose;
	int debug;
	int print_bootstrap;
	int print_repos;
};

int bootstrap_run(struct boot_opts *o);

#endif /* RB_RB_H */
