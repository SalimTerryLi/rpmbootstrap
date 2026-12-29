#ifndef RB_PROFILE_H
#define RB_PROFILE_H

#include <rb/util.h>

/* ------------------------------------------------------------------ */
/* profile (argument file) expansion                                  */
/* ------------------------------------------------------------------ */
/*
 * Tokenise a profile argument file into `out`.  Whitespace separates
 * tokens; single quotes, double quotes, backslash escapes and `#` line
 * comments are supported.
 */
int profile_read(const char *path, struct strvec *out, char **err);

/*
 * Expand every --profile/--profile=FILE argument in argv into `dst`,
 * preserving option arguments and everything after `--`.  Profiles are not
 * expanded recursively and may not contain --profile.
 */
int profile_expand(struct strvec *dst, int argc, char **argv, char **err);

#endif /* RB_PROFILE_H */
