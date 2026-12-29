#define _GNU_SOURCE
#include <rb/key.h>
#include <rb/rpmops.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

#include <rpm/header.h>
#include <rpm/rpmarchive.h>
#include <rpm/rpmcrypto.h>
#include <rpm/rpmfi.h>
#include <rpm/rpmfiles.h>
#include <rpm/rpmio.h>
#include <rpm/rpmkeyring.h>
#include <rpm/rpmlib.h>
#include <rpm/rpmtag.h>
#include <rpm/rpmts.h>

/* ------------------------------------------------------------------ */
/* context                                                            */
/* ------------------------------------------------------------------ */
int rpm_ctx_init(struct rpm_ctx *ctx, char **err)
{
	memset(ctx, 0, sizeof *ctx);
	/*
	 * Do not call rpmReadConfigFiles(): it reads the host's rpmrc, macros
	 * and user configuration (SYSCONFDIR/rpm, ~/.config/rpm, ...), which
	 * would let the host rpm installation influence package reading and
	 * verification.  Only the crypto/digest backend needs explicit init;
	 * built-in macros are self-contained and configuration is otherwise not
	 * required for reading, verifying and extracting packages.
	 */
	if (rpmInitCrypto())
		LOGW("rpm: crypto initialization failed");
	rpmts ts = rpmtsCreate();
	if (!ts) {
		rb_error(err, "cannot create RPM transaction set");
		return -1;
	}
	rpmKeyring kr = rpmKeyringNew();
	if (!kr) {
		rpmtsFree(ts);
		rb_error(err, "cannot create RPM keyring");
		return -1;
	}
	rpmtsSetKeyring(ts, kr);
#ifdef RPMB_NO_CRYPTO
	/*
	 * Built without an OpenPGP backend: rpm cannot parse or verify package
	 * signatures, so skip signature checks and verify digests only.  The
	 * target side still performs full signature verification.
	 */
	rpmtsSetVSFlags(ts, rpmtsVSFlags(ts) | RPMVSF_MASK_NOSIGNATURES);
	LOGW("rpm: built without crypto; only package digests will be verified");
#endif
	ctx->ts = ts;
	ctx->keyring = kr;
	return 0;
}

void rpm_ctx_free(struct rpm_ctx *ctx)
{
	if (ctx->keyring)
		rpmKeyringFree((rpmKeyring)ctx->keyring);
	if (ctx->ts)
		rpmtsFree((rpmts)ctx->ts);
	memset(ctx, 0, sizeof *ctx);
}

#ifndef RPMB_NO_CRYPTO
struct add_key_ctx {
	struct rpm_ctx *ctx;
	rpmKeyring keyring;
};

static int add_key_cb(const unsigned char *cert, size_t len, void *opaque,
		      char **err)
{
	struct add_key_ctx *ac = opaque;
	rpmPubkey key = rpmPubkeyNew(cert, len);
	if (!key) {
		rb_error(err, "cannot read public key");
		return -1;
	}
	int rc = rpmKeyringAddKey(ac->keyring, key);
	rpmPubkeyFree(key);
	if (rc < 0) {
		rb_error(err, "cannot add public key to keyring");
		return -1;
	}
	if (rc == 0)
		ac->ctx->nkeys++;
	return 0;
}
#endif

int rpm_ctx_add_key(struct rpm_ctx *ctx, const char *path, char **err)
{
#ifdef RPMB_NO_CRYPTO
	/* No OpenPGP backend: keys cannot be used. */
	(void)ctx;
	(void)path;
	(void)err;
	return 0;
#else
	struct add_key_ctx ac = {
		.ctx = ctx,
		.keyring = (rpmKeyring)ctx->keyring,
	};
	return rb_foreach_pubkey_cert(path, add_key_cb, &ac, err);
#endif
}

int rpm_ctx_have_keys(const struct rpm_ctx *ctx)
{
	return ctx->nkeys > 0;
}

void rpm_ctx_disable_signatures(struct rpm_ctx *ctx)
{
	if (!ctx || !ctx->ts)
		return;
	rpmts ts = (rpmts)ctx->ts;
	rpmtsSetVSFlags(ts, rpmtsVSFlags(ts) | RPMVSF_MASK_NOSIGNATURES);
}

static void collect_symlinks(Header h, rpmts ts, struct strvec *paths, struct strvec *targets)
{
	if (!paths || !targets)
		return;
	rpmfi fi = rpmfiNew(ts, h, RPMTAG_BASENAMES, 0);
	if (!fi)
		return;
	while (rpmfiNext(fi) >= 0) {
		if (!S_ISLNK(rpmfiFMode(fi)))
			continue;
		const char *fn = rpmfiFN(fi);
		const char *link = rpmfiFLink(fi);
		if (fn && *fn) {
			sv_push(paths, fn);
			sv_push(targets, link ? link : "");
		}
	}
	rpmfiFree(fi);
}

static int open_verified_package(struct rpm_ctx *ctx, const char *rpm_path,
				 int require_sig, FD_t *fd_out, Header *h_out,
				 char **err)
{
	FD_t fd = Fopen(rpm_path, "r.ufdio");
	if (!fd) {
		rb_error(err, "open %s: %s", rpm_path, strerror(errno));
		return -1;
	}
	Header h = NULL;
	rpmRC rc = rpmReadPackageFile((rpmts)ctx->ts, fd, rpm_path, &h);
	if (rc != RPMRC_OK) {
		if (!require_sig && (rc == RPMRC_NOKEY || rc == RPMRC_NOTTRUSTED)) {
			LOGW("verify: %s: signature not trusted (%s)", rpm_path,
			     rc == RPMRC_NOKEY ? "no key" : "untrusted key");
		} else {
			rb_error(err, "verify: %s: signature/digest check failed (rc=%d)",
				 rpm_path, rc);
			if (h)
				headerFree(h);
			Fclose(fd);
			return -1;
		}
	}
	if (!h) {
		rb_error(err, "no header in %s", rpm_path);
		Fclose(fd);
		return -1;
	}
	*fd_out = fd;
	*h_out = h;
	return 0;
}

int rpm_verify_package(struct rpm_ctx *ctx, const char *rpm_path, int require_sig,
		       struct strvec *sym_paths, struct strvec *sym_targets, char **err)
{
	FD_t fd = NULL;
	Header h = NULL;
	if (open_verified_package(ctx, rpm_path, require_sig, &fd, &h, err) != 0)
		return -1;
	collect_symlinks(h, (rpmts)ctx->ts, sym_paths, sym_targets);
	Fclose(fd);
	headerFree(h);
	return 0;
}

/* ------------------------------------------------------------------ */
/* symlink pre-creation                                               */
/* ------------------------------------------------------------------ */

struct symlink_ent {
	size_t depth;
	char *path;
	char *target;
};

static int symlink_depth_cmp(const void *pa, const void *pb)
{
	const struct symlink_ent *a = pa, *b = pb;
	if (a->depth < b->depth)
		return -1;
	if (a->depth > b->depth)
		return 1;
	return 0;
}

int rpm_create_symlinks(const char *root, const struct strvec *paths,
			const struct strvec *targets, char **err)
{
	size_t n = paths->n < targets->n ? paths->n : targets->n;
	if (!n)
		return 0;
	struct symlink_ent *ents = xcalloc(n, sizeof *ents);
	for (size_t i = 0; i < n; i++) {
		ents[i].path = paths->v[i];
		ents[i].target = targets->v[i];
		ents[i].depth = rb_path_depth(paths->v[i]);
	}
	qsort(ents, n, sizeof *ents, symlink_depth_cmp);

	for (size_t i = 0; i < n; i++) {
		char *rel = rb_clean_rel(ents[i].path);
		if (!*rel) {
			free(rel);
			continue;
		}
		char *target = NULL;
		if (rb_prepare_target_path(root, rel, &target, err) != 0) {
			free(rel);
			free(ents);
			return -1;
		}
		struct stat st;
		if (lstat(target, &st) == 0) {
			if (S_ISDIR(st.st_mode))
				rmdir(target);
			else
				unlink(target);
		}
		if (symlink(ents[i].target, target) != 0) {
			rb_error(err, "extract: symlink %s: %s", rel,
				 strerror(errno));
			free(target);
			free(rel);
			free(ents);
			return -1;
		}
		free(target);
		free(rel);
	}
	free(ents);
	return 0;
}

/* ------------------------------------------------------------------ */
/* extraction                                                         */
/* ------------------------------------------------------------------ */
static const char *hardlink_src(int idx, const int *peers, uint32_t npeers,
				char *const *linkpaths, unsigned int fc)
{
	if (!peers)
		return NULL;
	for (uint32_t k = 0; k < npeers; k++) {
		int pi = peers[k];
		if (pi != idx && pi >= 0 && (unsigned int)pi < fc &&
		    linkpaths[pi])
			return linkpaths[pi];
	}
	return NULL;
}

static int prepare_leaf(const char *root, const char *rel, char **target,
			char **err)
{
	if (rb_prepare_target_path(root, rel, target, err) != 0)
		return -1;
	unlink(*target);
	return 0;
}

static int extract_one(rpmfi fi, const char *root,
		       char **linkpaths, unsigned int fc, char **err)
{
	int idx = rpmfiFX(fi);
	const char *fn = rpmfiFN(fi);
	rpm_mode_t mode = rpmfiFMode(fi);
	char *rel = rb_clean_rel(fn);
	if (!*rel) {
		free(rel);
		return 0;
	}
	int rc = 0;

	if (S_ISDIR(mode)) {
		if (rb_secure_mkdir_p(root, rel, mode & 07777, NULL, err) != 0)
			rc = -1;
	} else if (S_ISLNK(mode)) {
		const char *link = rpmfiFLink(fi);
		char *target = NULL;
		if (prepare_leaf(root, rel, &target, err) != 0) {
			rc = -1;
		} else {
			if (symlink(link ? link : "", target) != 0) {
				rb_error(err, "symlink %s: %s", target,
					 strerror(errno));
				rc = -1;
			}
			free(target);
		}
	} else if (S_ISREG(mode)) {
		char *target = NULL;
		if (prepare_leaf(root, rel, &target, err) != 0) {
			rc = -1;
		} else if (!rpmfiArchiveHasContent(fi)) {
			/* Hardlink: the content-first iterator has already
			 * extracted the content-bearing peer. */
			const int *peers = NULL;
			uint32_t npeers = rpmfiFLinks(fi, &peers);
			const char *src = hardlink_src(idx, peers, npeers,
						       linkpaths, fc);
			if (!src) {
				rb_error(err, "hardlink %s has no extracted peer", rel);
				rc = -1;
			} else if (link(src, target) != 0) {
				rb_error(err, "link %s -> %s: %s", target,
					 src, strerror(errno));
				rc = -1;
			}
			free(target);
		} else {
			FD_t outfd = Fopen(target, "w.ufdio");
			if (!outfd) {
				rb_error(err, "open %s: %s", target, strerror(errno));
				rc = -1;
			} else {
				int rrc = rpmfiArchiveReadToFile(fi, outfd, 0);
				if (rrc != 0) {
					rb_error(err, "extracting %s failed (rc=%d)",
						 target, rrc);
					rc = -1;
				}
				Fclose(outfd);
			}
			if (rc == 0) {
				chmod(target, mode & 07777);
				if (idx >= 0 && (unsigned int)idx < fc &&
				    !linkpaths[idx])
					linkpaths[idx] = target;
				else
					free(target);
			} else {
				unlink(target);
				free(target);
			}
		}
	} else if (S_ISFIFO(mode) || S_ISCHR(mode) || S_ISBLK(mode) || S_ISSOCK(mode)) {
		char *target = NULL;
		if (prepare_leaf(root, rel, &target, err) != 0) {
			rc = -1;
		} else {
			dev_t dev = S_ISCHR(mode) || S_ISBLK(mode) ? (dev_t)rpmfiFRdev(fi) : 0;
			if (mknod(target, mode, dev) != 0) {
				rb_error(err, "mknod %s: %s", rel, strerror(errno));
				rc = -1;
			}
			free(target);
		}
	} else {
		LOGW("extract: skipping unsupported file type for %s", fn);
	}

	free(rel);
	return rc;
}

int rpm_verify_extract(struct rpm_ctx *ctx, const char *rpm_path, const char *root,
		       int require_sig, char **err)
{
	FD_t fd = NULL;
	Header h = NULL;
	if (open_verified_package(ctx, rpm_path, require_sig, &fd, &h, err) != 0)
		return -1;
	const char *compr = headerGetString(h, RPMTAG_PAYLOADCOMPRESSOR);
	char flags[64];
	snprintf(flags, sizeof flags, "r.%s", (compr && *compr) ? compr : "gzip");
	FD_t gzdi = Fdopen(fd, flags);
	if (!gzdi) {
		rb_error(err, "cannot re-open payload of %s", rpm_path);
		headerFree(h);
		Fclose(fd);
		return -1;
	}

	rpmfiles rfiles = rpmfilesNew(NULL, h, 0, RPMFI_KEEPHEADER);
	if (!rfiles) {
		rb_error(err, "cannot read file list of %s", rpm_path);
		Fclose(gzdi);
		headerFree(h);
		return -1;
	}
	unsigned int fc = rpmfilesFC(rfiles);
	char **linkpaths = xcalloc(fc ? fc : 1, sizeof(char *));

	rpmfi fi = rpmfiNewArchiveReader(gzdi, rfiles,
					 RPMFI_ITER_READ_ARCHIVE_CONTENT_FIRST);
	int ret = 0;
	if (!fi) {
		rb_error(err, "cannot open payload archive of %s", rpm_path);
		ret = -1;
	} else {
		while (rpmfiNext(fi) >= 0) {
			if (extract_one(fi, root, linkpaths, fc, err) < 0) {
				ret = -1;
				break;
			}
		}
		rpmfiArchiveClose(fi);
		rpmfiFree(fi);
	}
	for (unsigned int i = 0; i < fc; i++)
		free(linkpaths[i]);
	free(linkpaths);
	rpmfilesFree(rfiles);
	Fclose(gzdi);
	headerFree(h);
	return ret;
}
