#define _GNU_SOURCE
#include <rb/key.h>
#include <rb/ns.h>
#include <rb/util.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <rpm/rpmpgp.h>

static char *key_fetch_url(const char *url, const struct dl_opts *dl,
			   const char *prefix, size_t *seq, char **err)
{
	char *dest = xasprintf("%s/keys/%s-%zu", dl->cache_dir, prefix,
			       (*seq)++);
	if (fetch_file(url, dest, err) != 0) {
		free(dest);
		return NULL;
	}
	return dest;
}

char *key_resolve_host_ref(const char *ref, const struct dl_opts *dl,
			   const char *prefix, size_t *seq, char **err)
{
	if (strstr(ref, "://"))
		return key_fetch_url(ref, dl, prefix, seq, err);
	if (access(ref, R_OK) == 0)
		return xstrdup(ref);
	rb_error(err, "signing key %s not found", ref);
	return NULL;
}

static int decode_certs(const char *path, const unsigned char *data,
			size_t len, rb_pubkey_cert_cb cb, void *opaque,
			char **err)
{
	size_t off = 0;
	int nkeys = 0;
	while (off < len) {
		size_t certlen = 0;
		if (pgpPubKeyCertLen(data + off, len - off, &certlen) != 0 ||
		    certlen == 0 || certlen > len - off) {
			rb_error(err, "cannot parse public key in %s", path);
			return -1;
		}
		int rc = cb(data + off, certlen, opaque, err);
		if (rc != 0)
			return rc;
		off += certlen;
		nkeys++;
	}
	if (nkeys == 0) {
		rb_error(err, "no public keys found in %s", path);
		return -1;
	}
	return 0;
}

int rb_foreach_pubkey_cert(const char *path, rb_pubkey_cert_cb cb,
			   void *opaque, char **err)
{
	char *file = read_file(path, NULL);
	if (!file) {
		rb_error(err, "cannot read public key %s", path);
		return -1;
	}
	int found = 0;
	int rc = 0;
	const char *begin_marker = "-----BEGIN PGP PUBLIC KEY BLOCK-----";
	const char *end_marker = "-----END PGP PUBLIC KEY BLOCK-----";
	const char *cursor = file;
	for (;;) {
		const char *begin = strstr(cursor, begin_marker);
		if (!begin)
			break;
		const char *end = strstr(begin, end_marker);
		if (!end) {
			rb_error(err, "unterminated armored key in %s", path);
			rc = -1;
			break;
		}
		found = 1;
		const char *after = end + strlen(end_marker);
		size_t block_len = (size_t)(after - begin);
		char *block = xmalloc(block_len + 2);
		memcpy(block, begin, block_len);
		block[block_len] = '\n';
		block[block_len + 1] = 0;
		uint8_t *pkt = NULL;
		size_t pktlen = 0;
		if (pgpParsePkts(block, &pkt, &pktlen) != PGPARMOR_PUBKEY) {
			rb_error(err, "cannot decode armored public key in %s",
				 path);
			free(block);
			rc = -1;
			break;
		}
		free(block);
		rc = decode_certs(path, pkt, pktlen, cb, opaque, err);
		free(pkt);
		if (rc != 0)
			break;
		cursor = after;
	}
	if (rc == 0 && !found) {
		rb_error(err, "public key file %s is not ASCII-armored", path);
		rc = -1;
	}
	free(file);
	return rc;
}

static int import_target_path(const char *root,
			      const char *target_path, char **detail)
{
	char *argv[] = { "/usr/bin/rpm", "--import",
			 (char *)target_path, NULL };
	char *errout = NULL;
	int rc = ns_output(root, argv, NULL, &errout, NULL);
	if (detail && rc != 0 && errout && *errout) {
		char *nl = strchr(errout, '\n');
		if (nl)
			*nl = 0;
		*detail = xstrdup(errout);
	}
	free(errout);
	return rc;
}

static int import_temp(const char *root, const char *host_src,
		       size_t *seq, char **detail)
{
	char *rel = xasprintf("%s/.tmp-key-%zu", RB_TARGET_SCRATCH_DIR,
			      (*seq)++);
	char *dst = NULL;
	int rc = -1;
	if (rb_copy_file_into_target(root, rel, host_src, 0600,
				     0, (uid_t)-1, (gid_t)-1,
				     &dst, detail) != 0) {
		free(rel);
		return -1;
	}
	char *tpath = xasprintf("/%s", rel);
	rc = import_target_path(root, tpath, detail);
	free(tpath);
	if (unlink(dst) != 0) {
		int e = errno;
		LOGW("bootstrap: cannot remove temporary key %s: %s",
		     dst, strerror(e));
	}
	free(dst);
	free(rel);
	return rc;
}

int key_import(const char *root, const char *host_src, size_t *seq,
	       char **detail)
{
	return import_temp(root, host_src, seq, detail);
}
