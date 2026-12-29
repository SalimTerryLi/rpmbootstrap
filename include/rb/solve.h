#ifndef RB_SOLVE_H
#define RB_SOLVE_H

#include <stddef.h>

#include <rb/pkg.h>
#include <rb/repo.h>
#include <rb/util.h>

/* ------------------------------------------------------------------ */
/* dependency solving (libsolv)                                       */
/* ------------------------------------------------------------------ */
enum seed_kind {
	SEED_REQUIRED,
	SEED_CAPABILITY,
	SEED_CANDIDATE,
};

struct seed_group {
	const struct strvec *values;
	enum seed_kind kind;
};

int solve_bootstrap(struct repo_meta *metas, size_t nmetas,
		    const struct seed_group *seeds, size_t nseeds,
		    const char *arch, struct pkglist *out,
		    struct pkglist *out_recommends, char **err);

#endif /* RB_SOLVE_H */
