#ifndef RB_PM_UTIL_H
#define RB_PM_UTIL_H

#include <stddef.h>

#include <rb/util.h>

struct pm_driver;

void pm_push_seed_paths(const struct pm_driver *pm, struct strvec *out);
char *pm_resolve_binary(const char *root, const struct pm_driver *pm);

#endif /* RB_PM_UTIL_H */
