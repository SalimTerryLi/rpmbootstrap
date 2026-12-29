#ifndef RB_PM_H
#define RB_PM_H

#include <stddef.h>

#include <rb/repo.h>
#include <rb/util.h>

/* ------------------------------------------------------------------ */
/* package manager driver interface                                   */
/* ------------------------------------------------------------------ */
/* Shared target-stage execution context passed to driver hooks. */
struct pm_context {
	const char *root;
	const char *pm_path;
	size_t *key_seq;
};

struct pm_driver {
	const char *name;   /* --package-manager value */
	const char *binary; /* actual executable basename in the target */
	int (*install_local)(const struct pm_context *ctx,
			     const struct strvec *rpms,
			     int gpg_disabled, char **err);
};

const struct pm_driver *pm_driver_for(const char *name);

#endif /* RB_PM_H */
