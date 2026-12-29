#ifndef RB_RPMOPS_H
#define RB_RPMOPS_H

#include <rb/util.h>

/* ------------------------------------------------------------------ */
/* RPM operations (librpm)                                            */
/* ------------------------------------------------------------------ */

struct rpm_ctx {
	void *ts;        /* rpmts */
	void *keyring;   /* rpmKeyring */
	int nkeys;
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
 * trusted signature is mandatory.
 */
int rpm_verify_extract(struct rpm_ctx *ctx, const char *rpm_path, const char *root,
		       int require_sig, char **err);

#endif /* RB_RPMOPS_H */
