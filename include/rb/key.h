#ifndef RB_KEY_H
#define RB_KEY_H

#include <stddef.h>

#include <rb/repo.h>

/* Resolve a host-side --gpg-key reference (URL or readable local path). */
char *key_resolve_host_ref(const char *ref, const struct dl_opts *dl,
			   const char *prefix, size_t *seq, char **err);

/* Copy host_src to a temporary root-only file in the target, import it into
 * the target rpmdb, and remove the temporary file. */
int key_import(const char *root, const char *host_src, size_t *seq,
	       char **detail);

typedef int (*rb_pubkey_cert_cb)(const unsigned char *cert, size_t len,
				 void *opaque, char **err);

/* Parse every ASCII-armored public key certificate in path and invoke cb for
 * each certificate packet block.  Unarmored/binary input is rejected. */
int rb_foreach_pubkey_cert(const char *path, rb_pubkey_cert_cb cb,
			   void *opaque, char **err);

#endif /* RB_KEY_H */
