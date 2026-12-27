#define _GNU_SOURCE
#include <rb/rb.h>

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
#include <rpm/rpmlog.h>
#include <rpm/rpmtag.h>
#include <rpm/rpmts.h>

/* ------------------------------------------------------------------ */
/* signature-version capture (V3 = rpm4-era, V4 = rpm6-era)          */
/* ------------------------------------------------------------------ */
static char g_sigline[256];

static int rb_log_cb(rpmlogRec rec, rpmlogCallbackData data)
{
	(void)data;
	const char *m = rpmlogRecMessage(rec);
	if (m && strcasestr(m, "signature")) {
		snprintf(g_sigline, sizeof g_sigline, "%s", m);
		return 0; /* captured: do not also print it */
	}
	return RPMLOG_DEFAULT;
}

/* Extract the signature version (3/4) and hash name from a captured line. */
static void parse_sigline(const char *line, int *ver, char *hash, size_t hashlen)
{
	*ver = 0;
	hash[0] = 0;
	if (!line)
		return;
	if (strstr(line, "V4"))
		*ver = 4;
	else if (strstr(line, "V3"))
		*ver = 3;
	const char *slash = strchr(line, '/');
	if (slash) {
		slash++;
		size_t i = 0;
		while (slash[i] && slash[i] != ' ' && slash[i] != ',' && i + 1 < hashlen) {
			hash[i] = slash[i];
			i++;
		}
		hash[i] = 0;
	}
}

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
	rpmlogSetCallback(rb_log_cb, NULL);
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

int rpm_ctx_add_key(struct rpm_ctx *ctx, const char *path, char **err)
{
#ifdef RPMB_NO_CRYPTO
	/* No OpenPGP backend: keys cannot be used. */
	(void)ctx;
	(void)path;
	(void)err;
	return 0;
#else
	rpmPubkey key = rpmPubkeyRead(path);
	if (!key) {
		/* Binary OpenPGP keyrings are not accepted by rpmPubkeyRead;
		 * rpmPubkeyNew handles the raw packet stream. */
		size_t len = 0;
		unsigned char *data = (unsigned char *)read_file(path, &len);
		if (data) {
			key = rpmPubkeyNew(data, len);
			free(data);
		}
	}
	if (!key) {
		rb_error(err, "cannot read public key %s", path);
		return -1;
	}
	if (rpmKeyringAddKey((rpmKeyring)ctx->keyring, key) != 0) {
		rb_error(err, "cannot add public key %s", path);
		rpmPubkeyFree(key);
		return -1;
	}
	rpmPubkeyFree(key);
	ctx->nkeys++;
	return 0;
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

/*
 * Inspect a package's generation for reporting.  The file digest algorithm
 * (RPMTAG_FILEDIGESTALGO; absent means MD5) and the building RPM version
 * (RPMTAG_RPMVERSION) come from the main header; the OpenPGP signature version
 * (V3/V4) is only available when librpm reports the signature.
 */
static void detect_format(struct rpm_ctx *ctx, void *hdr, const char *path, int count)
{
	Header h = (Header)hdr;
	int algo = (int)headerGetNumber(h, RPMTAG_FILEDIGESTALGO);
	const char *rpmver = headerGetString(h, RPMTAG_RPMVERSION);
	int sigver;
	char sighash[32];
	parse_sigline(g_sigline, &sigver, sighash, sizeof sighash);

	if (count) {
		if (rb_digest_is_modern(algo))
			ctx->n_modern++;
		else if (algo == 0 || algo == 1 || algo == 2)
			ctx->n_legacy++;
		else
			ctx->n_unknown++;
		if (sigver == 4)
			ctx->n_sig_v4++;
		else if (sigver == 3)
			ctx->n_sig_v3++;
		int major = rpmver ? atoi(rpmver) : 0;
		if (major >= 6)
			ctx->n_builder6++;
		else if (major > 0)
			ctx->n_builder4++;
	}

	if (sigver > 0)
		LOGD("package %s: file digest %s, signature V%d/%s, built by rpm %s",
		     path, rb_digest_algo_name(algo), sigver,
		     sighash[0] ? sighash : "?", rpmver ? rpmver : "?");
	else
		LOGD("package %s: file digest %s, built by rpm %s",
		     path, rb_digest_algo_name(algo), rpmver ? rpmver : "?");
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

int rpm_verify_package(struct rpm_ctx *ctx, const char *rpm_path, int require_sig,
		       struct strvec *sym_paths, struct strvec *sym_targets, char **err)
{
	FD_t fd = Fopen(rpm_path, "r.ufdio");
	if (!fd) {
		rb_error(err, "open %s: %s", rpm_path, strerror(errno));
		return -1;
	}
	Header h = NULL;
	g_sigline[0] = 0;
	rpmRC rc = rpmReadPackageFile((rpmts)ctx->ts, fd, rpm_path, &h);
	Fclose(fd);
	if (rc != RPMRC_OK) {
		if (!require_sig && (rc == RPMRC_NOKEY || rc == RPMRC_NOTTRUSTED)) {
			LOGW("verify: %s: signature not trusted", rpm_path);
		} else {
			rb_error(err, "verify: %s: signature/digest check failed (rc=%d)", rpm_path, rc);
			if (h)
				headerFree(h);
			return -1;
		}
	}
	if (h) {
		detect_format(ctx, h, rpm_path, 1);
		collect_symlinks(h, (rpmts)ctx->ts, sym_paths, sym_targets);
		headerFree(h);
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* safe path handling                                                 */
/* ------------------------------------------------------------------ */
static char *clean_rel(const char *name)
{
	/* Collapse ".", "//" and ".." and strip any leading slash. */
	struct strvec parts;
	sv_init(&parts);
	const char *p = name;
	while (*p) {
		while (*p == '/')
			p++;
		if (!*p)
			break;
		const char *start = p;
		while (*p && *p != '/')
			p++;
		size_t len = (size_t)(p - start);
		if (len == 1 && start[0] == '.')
			continue;
		if (len == 2 && start[0] == '.' && start[1] == '.') {
			if (parts.n)
				free(parts.v[--parts.n]);
			continue;
		}
		sv_push_owned(&parts, xstrndup(start, len));
	}
	size_t total = 0;
	for (size_t i = 0; i < parts.n; i++)
		total += strlen(parts.v[i]) + 1;
	char *out = xmalloc(total + 1);
	out[0] = 0;
	for (size_t i = 0; i < parts.n; i++) {
		if (i)
			strcat(out, "/");
		strcat(out, parts.v[i]);
	}
	sv_free(&parts);
	return out;
}

static char *dirname_dup(const char *path)
{
	const char *slash = strrchr(path, '/');
	if (!slash)
		return xstrdup(".");
	if (slash == path)
		return xstrdup("/");
	return xstrndup(path, (size_t)(slash - path));
}

static const char *basename_ptr(const char *path)
{
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

/* Push the components of `s` onto the stack in reverse order, so that popping
 * from the back yields them left to right.  Empty components and "." are
 * dropped; ".." is kept (it is resolved against the current directory). */
static void push_components_rev(struct strvec *stack, const char *s)
{
	struct strvec fwd;
	sv_init(&fwd);
	const char *p = s;
	while (*p) {
		while (*p == '/')
			p++;
		if (!*p)
			break;
		const char *start = p;
		while (*p && *p != '/')
			p++;
		size_t len = (size_t)(p - start);
		if (len == 1 && start[0] == '.')
			continue;
		sv_push_owned(&fwd, xstrndup(start, len));
	}
	for (size_t i = fwd.n; i-- > 0;)
		sv_push_owned(stack, fwd.v[i]); /* move ownership */
	free(fwd.v);
}

/* Resolve rel under root, following symlinks while staying inside root. */
static int secure_resolve(const char *root, const char *rel, char **out, char **err)
{
	struct strvec stack;
	sv_init(&stack);
	char *clean = clean_rel(rel);
	push_components_rev(&stack, clean);
	free(clean);

	char *cur = xstrdup(root);
	int rc = 0;
	size_t hops = 0;
	unsigned long steps = 0;
	while (stack.n) {
		if (++steps > 1000000) {
			rb_error(err, "path resolution too long for %s", rel);
			rc = -1;
			break;
		}
		char *part = stack.v[--stack.n]; /* take ownership */
		if (strcmp(part, "..") == 0) {
			free(part);
			if (strcmp(cur, root) == 0) {
				rb_error(err, "path %s escapes root", rel);
				rc = -1;
				break;
			}
			char *parent = dirname_dup(cur);
			free(cur);
			cur = parent;
			continue;
		}
		char *next = xasprintf("%s/%s", cur, part);
		struct stat st;
		if (lstat(next, &st) == 0 && S_ISLNK(st.st_mode)) {
			if (++hops > 256) {
				rb_error(err, "symlink cycle resolving %s", rel);
				free(next); free(part);
				rc = -1;
				break;
			}
			char linkbuf[4096];
			ssize_t l = readlink(next, linkbuf, sizeof linkbuf - 1);
			if (l < 0) {
				rb_error(err, "readlink %s: %s", next, strerror(errno));
				free(next); free(part);
				rc = -1;
				break;
			}
			linkbuf[l] = 0;
			free(next);
			free(part);
			if (linkbuf[0] == '/') {
				free(cur);
				cur = xstrdup(root);
			}
			/* The link target is resolved before the remaining
			 * components, relative to cur for a relative link. */
			push_components_rev(&stack, linkbuf);
			continue;
		}
		free(part);
		free(cur);
		cur = next;
	}
	sv_free(&stack);

	if (rc == 0) {
		size_t rl = strlen(root);
		if (strcmp(cur, root) != 0 &&
		    (strncmp(cur, root, rl) != 0 || cur[rl] != '/')) {
			rb_error(err, "path %s escapes root", rel);
			rc = -1;
		}
	}
	if (rc == 0)
		*out = cur;
	else
		free(cur);
	return rc;
}

static int secure_mkdir_p(const char *root, const char *rel, int mode, char **err)
{
	char *target = NULL;
	if (secure_resolve(root, rel, &target, err) != 0)
		return -1;
	if (mkdir_p(target, mode) != 0) {
		rb_error(err, "mkdir %s: %s", target, strerror(errno));
		free(target);
		return -1;
	}
	free(target);
	return 0;
}

static int parent_target(const char *root, const char *rel, char **out, char **err)
{
	char *dir = dirname_dup(rel);
	if (secure_mkdir_p(root, dir, 0755, err) != 0) {
		free(dir);
		return -1;
	}
	char *pd = NULL;
	if (secure_resolve(root, dir, &pd, err) != 0) {
		free(dir);
		return -1;
	}
	free(dir);
	*out = xasprintf("%s/%s", pd, basename_ptr(rel));
	free(pd);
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
		for (const char *p = paths->v[i]; *p; p++)
			if (*p == '/')
				ents[i].depth++;
	}
	qsort(ents, n, sizeof *ents, symlink_depth_cmp);

	for (size_t i = 0; i < n; i++) {
		char *rel = clean_rel(ents[i].path);
		if (!*rel) {
			free(rel);
			continue;
		}
		char *target = NULL;
		if (parent_target(root, rel, &target, err) != 0) {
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
		if (symlink(ents[i].target, target) != 0 && errno != EEXIST)
			LOGW("extract: symlink %s: %s", rel, strerror(errno));
		free(target);
		free(rel);
	}
	free(ents);
	return 0;
}

/* ------------------------------------------------------------------ */
/* extraction                                                         */
/* ------------------------------------------------------------------ */
static int extract_one(rpmfi fi, rpmfiles files, const char *root,
		       struct strvec *out, char **linkpaths, char **err)
{
	int idx = rpmfiFX(fi);
	const char *fn = rpmfiFN(fi);
	rpm_mode_t mode = rpmfiFMode(fi);
	char *rel = clean_rel(fn);
	if (!*rel) {
		free(rel);
		return 0;
	}
	int rc = 0;

	if (S_ISDIR(mode)) {
		if (secure_mkdir_p(root, rel, 0755, err) != 0)
			rc = -1;
		else {
			char *t = NULL;
			if (secure_resolve(root, rel, &t, err) == 0) {
				chmod(t, mode & 07777);
				free(t);
			} else
				rc = -1;
		}
	} else if (S_ISLNK(mode)) {
		const char *link = rpmfiFLink(fi);
		char *target = NULL;
		if (parent_target(root, rel, &target, err) != 0) {
			rc = -1;
		} else {
			unlink(target);
			if (symlink(link ? link : "", target) != 0) {
				rb_error(err, "symlink %s: %s", target, strerror(errno));
				rc = -1;
			}
			free(target);
		}
	} else if (S_ISREG(mode)) {
		char *target = NULL;
		if (parent_target(root, rel, &target, err) != 0) {
			rc = -1;
		} else if (!rpmfiArchiveHasContent(fi)) {
			/* Hardlink: link to an already extracted peer. */
			const int *peers = NULL;
			uint32_t npeers = rpmfiFLinks(fi, &peers);
			const char *src = NULL;
			for (uint32_t k = 0; k < npeers && !src; k++) {
				int pi = peers[k];
				if (pi != idx && pi >= 0 && linkpaths[pi])
					src = linkpaths[pi];
			}
			if (src) {
				unlink(target);
				if (link(src, target) != 0) {
					rb_error(err, "link %s -> %s: %s", target, src, strerror(errno));
					rc = -1;
				}
			}
			free(target);
		} else {
			unlink(target);
			FD_t outfd = Fopen(target, "w.ufdio");
			if (!outfd) {
				rb_error(err, "open %s: %s", target, strerror(errno));
				rc = -1;
			} else {
				if (rpmfiArchiveReadToFile(fi, outfd, 0) > 0) {
					rb_error(err, "extracting %s failed", target);
					rc = -1;
				}
				Fclose(outfd);
				chmod(target, mode & 07777);
			}
			if (idx >= 0 && idx < (int)rpmfilesFC(files) && !linkpaths[idx])
				linkpaths[idx] = target;
			else
				free(target);
		}
	} else if (S_ISFIFO(mode) || S_ISCHR(mode) || S_ISBLK(mode) || S_ISSOCK(mode)) {
		char *target = NULL;
		if (parent_target(root, rel, &target, err) != 0) {
			rc = -1;
		} else {
			unlink(target);
			dev_t dev = S_ISCHR(mode) || S_ISBLK(mode) ? (dev_t)rpmfiFRdev(fi) : 0;
			if (mknod(target, mode, dev) != 0) {
				LOGW("extract: mknod %s: %s", rel, strerror(errno));
			}
			free(target);
		}
	} else {
		LOGW("extract: skipping unsupported file type for %s", fn);
	}

	if (rc == 0)
		sv_push(out, fn);
	free(rel);
	return rc;
}

int rpm_verify_extract(struct rpm_ctx *ctx, const char *rpm_path, const char *root,
		       int require_sig, struct strvec *files, char **err)
{
	FD_t fd = Fopen(rpm_path, "r.ufdio");
	if (!fd) {
		rb_error(err, "open %s: %s", rpm_path, strerror(errno));
		return -1;
	}
	Header h = NULL;
	g_sigline[0] = 0;
	rpmRC rc = rpmReadPackageFile((rpmts)ctx->ts, fd, rpm_path, &h);
	if (rc != RPMRC_OK) {
		if (!require_sig && (rc == RPMRC_NOKEY || rc == RPMRC_NOTTRUSTED)) {
			LOGW("verify: %s: signature not trusted (%s)", rpm_path,
			     rc == RPMRC_NOKEY ? "no key" : "untrusted key");
		} else {
			rb_error(err, "verify: %s: signature check failed (rc=%d)", rpm_path, rc);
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
	detect_format(ctx, h, rpm_path, 0);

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

	rpmfi fi = rpmfiNewArchiveReader(gzdi, rfiles, RPMFI_ITER_READ_ARCHIVE);
	int ret = 0;
	if (!fi) {
		rb_error(err, "cannot open payload archive of %s", rpm_path);
		ret = -1;
	} else {
		while (rpmfiNext(fi) >= 0) {
			if (extract_one(fi, rfiles, root, files, linkpaths, err) != 0) {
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
