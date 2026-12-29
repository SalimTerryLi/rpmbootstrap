#ifndef RB_NS_H
#define RB_NS_H

#include <stddef.h>

#include <rb/util.h>

/* ------------------------------------------------------------------ */
/* mount namespace + chroot                                           */
/* ------------------------------------------------------------------ */

/* Run argv inside root. Returns the child exit status (0 ok). */
int ns_run(const char *root, char *const argv[], char **err);
/* Run argv and capture stdout in *out and stderr in *errout (when non-NULL). */
int ns_output(const char *root, char *const argv[], char **out,
	      char **errout, char **err);

#endif /* RB_NS_H */
