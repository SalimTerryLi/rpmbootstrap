#ifndef RB_BOOTSTRAP_H
#define RB_BOOTSTRAP_H

#include <rb/util.h>

/* ------------------------------------------------------------------ */
/* bootstrap orchestration                                            */
/* ------------------------------------------------------------------ */
struct boot_opts {
	const char *arch;
	const char *package_manager; /* --package-manager driver name */
	const char *root;
	struct strvec repos;         /* --early-repo */
	struct strvec early_include; /* --early-include */
	struct strvec gpg_keys;      /* --gpg-key */
	struct strvec files;         /* --file SRC:[UID:[GID:]]DEST */
	int bootstrap_only;
	int with_recommends;
	int debug;
	int print_bootstrap;
};

int bootstrap_run(struct boot_opts *o);

#endif /* RB_BOOTSTRAP_H */
