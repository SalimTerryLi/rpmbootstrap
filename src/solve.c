#define _GNU_SOURCE
#include <rb/rb.h>

#include <stdlib.h>
#include <string.h>

#include <solv/bitmap.h>
#include <solv/chksum.h>
#include <solv/knownid.h>
#include <solv/pool.h>
#include <solv/poolarch.h>
#include <solv/queue.h>
#include <solv/repo.h>
#include <solv/repo_rpmmd.h>
#include <solv/solv_xfopen.h>
#include <solv/solvable.h>
#include <solv/solver.h>
#include <solv/transaction.h>

static int add_repo(Pool *pool, struct repo_meta *meta, char **err)
{
	Repo *r = repo_create(pool, meta->id);
	if (!r) {
		rb_error(err, "cannot create libsolv repo %s", meta->id);
		return -1;
	}
	r->appdata = meta;
	FILE *fp = solv_xfopen(meta->primary, "r");
	if (!fp) {
		rb_error(err, "cannot open primary metadata %s", meta->primary);
		return -1;
	}
	int rc = repo_add_rpmmd(r, fp, NULL, 0);
	fclose(fp);
	if (rc != 0) {
		rb_error(err, "cannot parse primary metadata %s (rc=%d)", meta->primary, rc);
		return -1;
	}
	if (meta->filelists) {
		fp = solv_xfopen(meta->filelists, "r");
		if (fp) {
			rc = repo_add_rpmmd(r, fp, NULL, 0);
			fclose(fp);
			if (rc != 0)
				LOGW("repo %s: filelists parse returned %d", meta->id, rc);
		}
	}
	repo_internalize(r);
	return 0;
}

static void pkglist_add_solvable(Pool *pool, Id id, struct pkglist *out)
{
	Solvable *s = pool->solvables + id;
	if (!s->repo)
		return;
	const char *loc = solvable_lookup_location(s, NULL);
	if (!loc || !*loc)
		return;
	const char *name = pool_id2str(pool, s->name);
	const char *evr = pool_id2str(pool, s->evr);
	const char *arch = pool_id2str(pool, s->arch);
	Id ctype = 0;
	const char *sum = solvable_lookup_checksum(s, SOLVABLE_CHECKSUM, &ctype);
	struct repo_meta *meta = (struct repo_meta *)s->repo->appdata;

	struct pkg *p = xcalloc(1, sizeof *p);
	p->name = xstrdup(name);
	p->evr = xstrdup(evr);
	p->arch = xstrdup(arch);
	p->location = xstrdup(loc);
	p->checksum = sum ? xstrdup(sum) : NULL;
	p->checksum_type = ctype ? xstrdup(solv_chksum_type2str(ctype)) : xstrdup("sha256");
	p->repo_id = xstrdup(s->repo->name);
	p->baseurl = xstrdup(meta && meta->baseurl ? meta->baseurl : "");
	pkglist_push(out, p);
}

/* ------------------------------------------------------------------ */
/* optional weak-dependency expansion                                  */
/* ------------------------------------------------------------------ */

/*
 * Find the exact resolved solvable for a bootstrap package.  The bootstrap
 * package list was produced from the same pool, so matching name/evr/arch
 * identifies it; the repository is not needed and is deliberately not used
 * (the same NEVRA may be mirrored in several repositories).
 */
static Id find_exact_solvable(Pool *pool, const struct pkg *p)
{
	const char *name = p->name ? p->name : "";
	const char *evr = p->evr ? p->evr : "";
	const char *arch = p->arch ? p->arch : "";
	for (Id id = 1; id < pool->nsolvables; id++) {
		Solvable *s = pool->solvables + id;
		if (!s->repo || !s->name || !s->evr || !s->arch)
			continue;
		if (strcmp(pool_id2str(pool, s->name), name) != 0)
			continue;
		if (strcmp(pool_id2str(pool, s->evr), evr) != 0)
			continue;
		if (strcmp(pool_id2str(pool, s->arch), arch) != 0)
			continue;
		return id;
	}
	return 0;
}

static int in_bootstrap(const struct pkglist *l, Pool *pool, Solvable *s)
{
	const char *name = pool_id2str(pool, s->name);
	const char *evr = pool_id2str(pool, s->evr);
	const char *arch = pool_id2str(pool, s->arch);
	for (size_t i = 0; i < l->n; i++) {
		const struct pkg *p = &l->v[i];
		if (p->name && p->evr && p->arch &&
		    strcmp(p->name, name) == 0 &&
		    strcmp(p->evr, evr) == 0 &&
		    strcmp(p->arch, arch) == 0)
			return 1;
	}
	return 0;
}

/*
 * Resolve the weak-dependency closure of the already selected bootstrap
 * packages.  Each bootstrap package is installed by exact solvable id, with
 * recommends enabled; the packages added on top of the bootstrap list are the
 * weak dependencies (and their hard closure) that the hard-only bootstrap
 * solve deliberately dropped.
 */
static int solve_recommends(Pool *pool, const struct pkglist *bootstrap,
			    struct pkglist *out, char **err)
{
	Queue job;
	queue_init(&job);
	Solver *solv = solver_create(pool);
	solver_set_flag(solv, SOLVER_FLAG_IGNORE_RECOMMENDED, 0);

	for (size_t i = 0; i < bootstrap->n; i++) {
		Id id = find_exact_solvable(pool, &bootstrap->v[i]);
		if (!id) {
			char *nev = pkg_nevra(&bootstrap->v[i]);
			rb_error(err, "cannot locate resolved bootstrap package %s", nev);
			free(nev);
			queue_free(&job);
			solver_free(solv);
			return -1;
		}
		queue_push2(&job, SOLVER_INSTALL | SOLVER_SOLVABLE, id);
	}

	int rc = solver_solve(solv, &job);
	queue_free(&job);
	unsigned int nproblems = solver_problem_count(solv);
	if (rc != 0 || nproblems > 0) {
		char *msg = xstrdup("");
		for (Id prob = solver_next_problem(solv, 0); prob;
		     prob = solver_next_problem(solv, prob)) {
			const char *ps = solver_problem2str(solv, prob);
			char *tmp = xasprintf("%s\n  - %s", msg, ps ? ps : "unknown problem");
			free(msg);
			msg = tmp;
		}
		rb_error(err, "weak-dependency resolution failed:%s", msg);
		free(msg);
		solver_free(solv);
		return -1;
	}

	Transaction *t = solver_create_transaction(solv);
	Queue q;
	queue_init(&q);
	transaction_installedresult(t, &q);
	for (int i = 0; i < q.count; i++) {
		Id id = q.elements[i];
		Solvable *s = pool->solvables + id;
		if (!s->repo)
			continue;
		if (in_bootstrap(bootstrap, pool, s))
			continue;
		pkglist_add_solvable(pool, id, out);
	}

	queue_free(&q);
	transaction_free(t);
	solver_free(solv);
	return 0;
}

/* True only when `id` has at least one real provider.  pool_whatprovides()
 * can return a non-zero offset for an id whose provider list is empty. */
static int has_provider(Pool *pool, Id id)
{
	if (!id)
		return 0;
	Id off = pool_whatprovides(pool, id);
	if (!off)
		return 0;
	return pool->whatprovidesdata[off] != 0;
}

int solve_bootstrap(struct repo_meta *metas, size_t nmetas,
		    const struct strvec *seed, const char *arch,
		    const struct strvec *excludes, struct pkglist *out,
		    struct pkglist *out_recommends, char **err)
{
	Pool *pool = pool_create();
	pool_setdisttype(pool, DISTTYPE_RPM);
	pool_setarch(pool, arch);

	for (size_t i = 0; i < nmetas; i++) {
		if (add_repo(pool, &metas[i], err) != 0) {
			pool_free(pool);
			return -1;
		}
	}

	/*
	 * pool_addfileprovides() only learns the provider of a file path when
	 * some package *depends* on that path.  A bootstrap seed is an
	 * arbitrary capability (for example /usr/bin/rpm), which may not appear
	 * in any Requires, so register the seed strings as dependencies of a
	 * throwaway solvable first.  They are then resolved through the
	 * repositories' file lists like any other file dependency.  The
	 * throwaway solvable itself is never installed.
	 */
	Repo *seedrepo = repo_create(pool, "@bootstrap-seed");
	if (!seedrepo) {
		rb_error(err, "cannot create seed repository");
		pool_free(pool);
		return -1;
	}
	Solvable *seedsv = pool_id2solvable(pool, repo_add_solvable(seedrepo));
	seedsv->name = pool_str2id(pool, "@bootstrap-seed", 1);
	seedsv->arch = pool_str2id(pool, "noarch", 1);
	seedsv->evr = pool_str2id(pool, "0-0", 1);
	for (size_t i = 0; i < seed->n; i++) {
		Id sid = pool_str2id(pool, seed->v[i], 1);
		seedsv->requires = repo_addid_dep(seedrepo, seedsv->requires, sid, 0);
	}
	repo_internalize(seedrepo);

	pool_addfileprovides(pool);
	pool_createwhatprovides(pool);

	Map considered;
	int have_considered = 0;
	if (excludes && excludes->n) {
		map_init(&considered, pool->nsolvables);
		map_setall(&considered);
		for (Id id = 1; id < pool->nsolvables; id++) {
			Solvable *s = pool->solvables + id;
			if (!s->repo)
				continue;
			const char *name = pool_id2str(pool, s->name);
			if (sv_contains(excludes, name))
				map_clr(&considered, id);
		}
		pool->considered = &considered;
		have_considered = 1;
	}

	Solver *solv = solver_create(pool);
	/*
	 * Follow hard dependencies only.  libsolv installs recommended
	 * dependencies by default; the bootstrap runtime must not depend on
	 * them (Stage 2/3 also run the package manager with weak deps off).
	 */
	solver_set_flag(solv, SOLVER_FLAG_IGNORE_RECOMMENDED, 1);
	Queue job;
	queue_init(&job);
	int nseed = 0;
	for (size_t i = 0; i < seed->n; i++) {
		const char *s = seed->v[i];
		/*
		 * The seed entries are exact package names or capabilities (e.g.
		 * the file path of the rpm/dnf executable or the shell).  Skip
		 * capabilities the repositories do not provide instead of
		 * failing, so one seed list works across distributions.
		 */
		Id id = pool_str2id(pool, s, 0);
		if (!has_provider(pool, id)) {
			LOGW("solver: seed %s is not provided by any repository (skipped)", s);
			continue;
		}
		queue_push2(&job, SOLVER_INSTALL | SOLVER_SOLVABLE_PROVIDES, id);
		nseed++;
	}
	if (nseed == 0) {
		rb_error(err, "none of the bootstrap seeds are available in the repositories");
		queue_free(&job);
		solver_free(solv);
		pool->considered = NULL;
		if (have_considered)
			map_free(&considered);
		pool_free(pool);
		return -1;
	}

	int rc = solver_solve(solv, &job);
	queue_free(&job);

	unsigned int nproblems = solver_problem_count(solv);
	if (rc != 0 || nproblems > 0) {
		char *msg = xstrdup("");
		for (Id prob = solver_next_problem(solv, 0); prob;
		     prob = solver_next_problem(solv, prob)) {
			const char *ps = solver_problem2str(solv, prob);
			char *tmp = xasprintf("%s\n  - %s", msg, ps ? ps : "unknown problem");
			free(msg);
			msg = tmp;
		}
		rb_error(err, "dependency resolution failed:%s", msg);
		free(msg);
		solver_free(solv);
		pool->considered = NULL;
		if (have_considered)
			map_free(&considered);
		pool_free(pool);
		return -1;
	}

	Transaction *t = solver_create_transaction(solv);
	Queue q;
	queue_init(&q);
	transaction_installedresult(t, &q);
	for (int i = 0; i < q.count; i++)
		pkglist_add_solvable(pool, q.elements[i], out);

	queue_free(&q);
	transaction_free(t);
	solver_free(solv);

	if (out_recommends && solve_recommends(pool, out, out_recommends, err) != 0) {
		pool->considered = NULL;
		if (have_considered)
			map_free(&considered);
		pool_free(pool);
		return -1;
	}

	pool->considered = NULL;
	if (have_considered)
		map_free(&considered);
	pool_free(pool);
	return 0;
}
