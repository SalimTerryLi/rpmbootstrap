/*
 * Crypto-free digest backend for rpm, implemented on libsolv's bundled hashes.
 *
 * Used by rpmbootstrap when built with -DRPMB_CRYPTO=none, which removes rpm's
 * dependency on the OpenSSL/libgcrypt digest backends and disables OpenPGP.
 * (librepo still links libcrypto regardless.)  libsolv provides the
 * MD5/SHA1/SHA2 implementations, so rpm's digest API is served from there.
 *
 * This is C, not C++: rpm is built as C++20, where libsolv's solvable.h (which
 * has a field named "requires") cannot be included.  rpm's crypto API is
 * extern "C", so a C translation unit links correctly.
 *
 * Only the algorithms rpm needs for package digests are supported (MD5, SHA1
 * and the SHA-2 family); anything else makes rpmDigestInit() fail, exactly like
 * an unsupported algorithm in the OpenSSL backend.
 */

#include <stdlib.h>
#include <string.h>

#include <solv/chksum.h>

#include <rpm/rpmcrypto.h>
#include <rpm/rpmstring.h>

struct DIGEST_CTX_s {
    rpmDigestFlags flags;
    int algo;
    Chksum *chk;
};

static Id solvtype_for(int hashalgo)
{
    switch (hashalgo) {
    case RPM_HASH_MD5:    return REPOKEY_TYPE_MD5;
    case RPM_HASH_SHA1:   return REPOKEY_TYPE_SHA1;
    case RPM_HASH_SHA224: return REPOKEY_TYPE_SHA224;
    case RPM_HASH_SHA256: return REPOKEY_TYPE_SHA256;
    case RPM_HASH_SHA384: return REPOKEY_TYPE_SHA384;
    case RPM_HASH_SHA512: return REPOKEY_TYPE_SHA512;
    default:              return 0;
    }
}

int rpmInitCrypto(void) { return 0; }
int rpmFreeCrypto(void) { return 0; }

DIGEST_CTX rpmDigestDup(DIGEST_CTX octx)
{
    if (!octx || !octx->chk)
        return NULL;
    DIGEST_CTX nctx = calloc(1, sizeof(*nctx));
    if (!nctx)
        return NULL;
    nctx->flags = octx->flags;
    nctx->algo = octx->algo;
    nctx->chk = solv_chksum_create_clone(octx->chk);
    if (!nctx->chk) {
        free(nctx);
        return NULL;
    }
    return nctx;
}

size_t rpmDigestLength(int hashalgo)
{
    Id type = solvtype_for(hashalgo);
    return type ? (size_t)solv_chksum_len(type) : 0;
}

DIGEST_CTX rpmDigestInit(int hashalgo, rpmDigestFlags flags)
{
    Id type = solvtype_for(hashalgo);
    if (!type)
        return NULL;
    Chksum *chk = solv_chksum_create(type);
    if (!chk)
        return NULL;
    DIGEST_CTX ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        solv_chksum_free(chk, NULL);
        return NULL;
    }
    ctx->flags = flags;
    ctx->algo = hashalgo;
    ctx->chk = chk;
    return ctx;
}

int rpmDigestUpdate(DIGEST_CTX ctx, const void *data, size_t len)
{
    if (!ctx || !ctx->chk)
        return -1;
    const char *p = (const char *)data;
    /* solv_chksum_add() takes an int length; feed large buffers in chunks. */
    while (len) {
        int chunk = len > 0x40000000u ? 0x40000000 : (int)len;
        solv_chksum_add(ctx->chk, p, chunk);
        p += chunk;
        len -= (size_t)chunk;
    }
    return 0;
}

int rpmDigestFinal(DIGEST_CTX ctx, void **datap, size_t *lenp, int asAscii)
{
    if (!ctx || !ctx->chk)
        return -1;
    int dlen = 0;
    const unsigned char *dig = solv_chksum_get(ctx->chk, &dlen);
    int rc = -1;
    if (dig && dlen > 0) {
        if (!asAscii) {
            if (lenp)
                *lenp = (size_t)dlen;
            if (datap) {
                void *copy = malloc((size_t)dlen);
                if (!copy)
                    goto done;
                memcpy(copy, dig, (size_t)dlen);
                *datap = copy;
            }
        } else {
            char *hex = rpmhex(dig, (size_t)dlen);
            if (!hex)
                goto done;
            if (lenp)
                *lenp = (2 * (size_t)dlen) + 1;
            if (datap)
                *datap = hex;
            else
                free(hex);
        }
        rc = 0;
    }
done:
    solv_chksum_free(ctx->chk, NULL);
    ctx->chk = NULL;
    free(ctx);
    return rc;
}
