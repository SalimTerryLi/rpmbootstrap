#ifndef RB_OPTIONS_H
#define RB_OPTIONS_H

#include <getopt.h>

#define RB_OPTION_LIST(X) \
	X(EARLY_REPO, "early-repo", required_argument) \
	X(PACKAGE_MANAGER, "package-manager", required_argument) \
	X(GPG_KEY, "gpg-key", required_argument) \
	X(ARCH, "arch", required_argument) \
	X(EARLY_INCLUDE, "early-include", required_argument) \
	X(FILE, "file", required_argument) \
	X(BOOTSTRAP_ONLY, "bootstrap-only", no_argument) \
	X(WITH_RECOMMENDS, "with-recommends", no_argument) \
	X(PRINT_BOOTSTRAP, "print-bootstrap-packages", no_argument) \
	X(VERBOSE, "verbose", no_argument) \
	X(DEBUG, "debug", no_argument) \
	X(VERSION, "version", no_argument) \
	X(HELP, "help", no_argument)

enum {
	OPT_OPTION_BASE = 999,
#define RB_OPTION_ENUM(tag, name, has_arg) OPT_##tag,
	RB_OPTION_LIST(RB_OPTION_ENUM)
#undef RB_OPTION_ENUM
};

extern const struct option rb_longopts[];

/* True when arg is a long option that consumes the following argument. */
int rb_option_takes_arg(const char *arg);

#endif /* RB_OPTIONS_H */
