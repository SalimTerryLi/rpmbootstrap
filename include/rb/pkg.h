#ifndef RB_PKG_H
#define RB_PKG_H

#include <stddef.h>

/* ------------------------------------------------------------------ */
/* solved packages                                                    */
/* ------------------------------------------------------------------ */
struct pkg {
	char *name;
	char *evr;
	char *arch;
	char *location;      /* href within the repository */
	char *checksum;
	char *checksum_type;
	char *baseurl;
	char *path;          /* downloaded local file, or NULL */
};

struct pkglist {
	struct pkg *v;
	size_t n, cap;
};

void pkglist_init(struct pkglist *l);
/* Return a new zero-initialized package slot owned by the list. */
struct pkg *pkglist_add(struct pkglist *l);
void pkglist_free(struct pkglist *l);
char *pkg_nevra(const struct pkg *p);
/* Original RPM basename from the package location, or NULL if unusable. */
char *pkg_rpm_filename(const struct pkg *p);

#endif /* RB_PKG_H */
