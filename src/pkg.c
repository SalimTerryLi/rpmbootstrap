#define _GNU_SOURCE
#include <rb/rb.h>

#include <stdlib.h>
#include <string.h>

void pkglist_init(struct pkglist *l)
{
	memset(l, 0, sizeof *l);
}

void pkglist_push(struct pkglist *l, struct pkg *p)
{
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 16;
		l->v = xrealloc(l->v, l->cap * sizeof(*l->v));
	}
	l->v[l->n++] = *p;
	free(p);
}

static void pkg_free(struct pkg *p)
{
	free(p->name);
	free(p->evr);
	free(p->arch);
	free(p->location);
	free(p->checksum);
	free(p->checksum_type);
	free(p->repo_id);
	free(p->baseurl);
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
