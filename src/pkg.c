#define _GNU_SOURCE
#include <rb/pkg.h>
#include <rb/util.h>

#include <stdlib.h>
#include <string.h>

void pkglist_init(struct pkglist *l)
{
	memset(l, 0, sizeof *l);
}

struct pkg *pkglist_add(struct pkglist *l)
{
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 16;
		l->v = xrealloc(l->v, l->cap * sizeof(*l->v));
	}
	struct pkg *p = &l->v[l->n++];
	memset(p, 0, sizeof *p);
	return p;
}

static void pkg_free(struct pkg *p)
{
	free(p->name);
	free(p->evr);
	free(p->arch);
	free(p->location);
	free(p->checksum);
	free(p->checksum_type);
	free(p->baseurl);
	free(p->path);
}

void pkglist_free(struct pkglist *l)
{
	for (size_t i = 0; i < l->n; i++)
		pkg_free(&l->v[i]);
	free(l->v);
	memset(l, 0, sizeof *l);
}

char *pkg_nevra(const struct pkg *p)
{
	return xasprintf("%s-%s.%s", p->name ? p->name : "?",
			 p->evr ? p->evr : "?", p->arch ? p->arch : "?");
}

char *pkg_rpm_filename(const struct pkg *p)
{
	const char *loc = p->location ? p->location : "";
	const char *base = strrchr(loc, '/');
	base = base ? base + 1 : loc;
	if (!*base || strcmp(base, ".") == 0 || strcmp(base, "..") == 0)
		return NULL;
	return xstrdup(base);
}
