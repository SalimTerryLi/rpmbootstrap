#define _GNU_SOURCE
#include <rb/pm.h>
#include <rb/pm_util.h>

#include <stdlib.h>
#include <unistd.h>

static const char *const binary_prefixes[] = {
	"/usr/bin",
	"/usr/sbin",
	"/bin",
	"/sbin",
	NULL
};

void pm_push_seed_paths(const struct pm_driver *pm, struct strvec *out)
{
	if (!pm || !pm->binary)
		return;
	for (size_t i = 0; binary_prefixes[i]; i++) {
		char *p = xasprintf("%s/%s", binary_prefixes[i], pm->binary);
		sv_push_owned(out, p);
	}
}

char *pm_resolve_binary(const char *root, const struct pm_driver *pm)
{
	if (!root || !pm || !pm->binary)
		return NULL;
	for (size_t i = 0; binary_prefixes[i]; i++) {
		char *target_path = xasprintf("%s/%s", binary_prefixes[i],
					      pm->binary);
		if (rb_target_access(root, target_path + 1, X_OK) == 0)
			return target_path;
		free(target_path);
	}
	return NULL;
}
