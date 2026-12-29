#define _GNU_SOURCE
#include <rb/solve.h>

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
		if (!fp) {
			rb_error(err, "cannot open filelists metadata %s",
				 meta->filelists);
			return -1;
		}
		rc = repo_add_rpmmd(r, fp, NULL, REPO_EXTEND_SOLVABLES);
		fclose(fp);
		if (rc != 0) {
			rb_error(err, "cannot parse filelists metadata %s (rc=%d)",
				 meta->filelists, rc);
			return -1;
		}
	}
	repo_internalize(r);
	return 0;
}

static int pkglist_add_solvable(Pool *pool, Id id, struct pkglist *out,
				char **err)
{
	Solvable *s = pool->solvables + id;
	if (!s->repo)
		return 0;
	const char *loc = solvable_lookup_location(s, NULL);
	const char *name = pool_id2str(pool, s->name);
	const char *evr = pool_id2str(pool, s->evr);
	const char *arch = pool_id2str(pool, s->arch);
	Id ctype = 0;
	const char *sum = solvable_lookup_checksum(s, SOLVABLE_CHECKSUM, &ctype);
	if (!loc || !*loc) {
		rb_error(err, "package %s-%s.%s in repo %s has no location",
			 name, evr, arch, s->repo->name);
		return -1;
	}
	if (!sum || !*sum) {
		rb_error(err, "package %s-%s.%s in repo %s has no checksum",
			 name, evr, arch, s->repo->name);
		return -1;
	}
	struct repo_meta *meta = (struct repo_meta *)s->repo->appdata;

	struct pkg *p = pkglist_add(out);
	p->name = xstrdup(name);
	p->evr = xstrdup(evr);
	p->arch = xstrdup(arch);
	p->location = xstrdup(loc);
	p->checksum = xstrdup(sum);
	p->checksum_type = ctype ? xstrdup(solv_chksum_type2str(ctype)) : xstrdup("sha256");
	p->baseurl = xstrdup(meta && meta->baseurl ? meta->baseurl : "");
	return 1;
}

/* ------------------------------------------------------------------ */
/* optional weak-dependency expansion                                  */
/* ------------------------------------------------------------------ */

static void solver_error(Solver *solv, const char *prefix, char **err)
{
	char *msg = xstrdup("");
	for (Id prob = solver_next_problem(solv, 0); prob;
	     prob = solver_next_problem(solv, prob)) {
		const char *ps = solver_problem2str(solv, prob);
		char *tmp = xasprintf("%s\n  - %s", msg,
				      ps ? ps : "unknown problem");
		free(msg);
		msg = tmp;
	}
	rb_error(err, "%s:%s", prefix, msg);
	free(msg);
}

static int solve_job(Pool *pool, Queue *job, int ignore_recommended,
		     const Map *skip, const char *fail_prefix,
		     struct pkglist *out, Queue *added_ids, char **err)
{
	Solver *solv = solver_create(pool);
	solver_set_flag(solv, SOLVER_FLAG_IGNORE_RECOMMENDED,
			ignore_recommended ? 1 : 0);
	int rc = solver_solve(solv, job);
	if (rc != 0 || solver_problem_count(solv) > 0) {
		solver_error(solv, fail_prefix, err);
		solver_free(solv);
		return -1;
	}

	Transaction *t = solver_create_transaction(solv);
	Queue q;
	queue_init(&q);
	transaction_installedresult(t, &q);
	int ret = 0;
	for (int i = 0; i < q.count; i++) {
		Id id = q.elements[i];
		if (skip && MAPTST(skip, id))
			continue;
		int added = pkglist_add_solvable(pool, id, out, err);
		if (added < 0) {
			ret = -1;
			break;
		}
		if (added > 0 && added_ids)
			queue_push(added_ids, id);
	}
	queue_free(&q);
	transaction_free(t);
	solver_free(solv);
	return ret;
}

/*
 * Resolve the weak-dependency closure of the already selected bootstrap
 * packages.  Each bootstrap package is installed by exact solvable id, with
 * recommends enabled; the packages added on top of the bootstrap list are the
 * weak dependencies (and their hard closure) that the hard-only bootstrap
 * solve deliberately dropped.
 */
static int solve_recommends(Pool *pool, const Queue *bootstrap_ids,
			    struct pkglist *out, char **err)
{
	Queue job;
	queue_init(&job);
	Map in_bootstrap;
	map_init(&in_bootstrap, pool->nsolvables);
	for (int i = 0; i < bootstrap_ids->count; i++) {
		Id id = bootstrap_ids->elements[i];
		map_set(&in_bootstrap, id);
		queue_push2(&job, SOLVER_INSTALL | SOLVER_SOLVABLE, id);
	}
	int ret = solve_job(pool, &job, 0, &in_bootstrap,
			    "weak-dependency resolution failed", out, NULL, err);
	queue_free(&job);
	map_free(&in_bootstrap);
	return ret;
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

static int add_seed_group(Pool *pool, Queue *job,
			  const struct seed_group *group, int *nseed,
			  char **err)
{
	const struct strvec *seed = group->values;
	if (!seed)
		return 0;
	for (size_t i = 0; i < seed->n; i++) {
		const char *s = seed->v[i];
		Id id = pool_str2id(pool, s, 0);
		if (!has_provider(pool, id)) {
			if (group->kind == SEED_REQUIRED) {
				rb_error(err, "required seed %s is not provided by any repository", s);
				return -1;
			}
			if (group->kind == SEED_CAPABILITY)
				LOGW("solver: seed %s is not provided by any repository (skipped)", s);
			else
				LOGD("solver: candidate seed %s is not provided by any repository (skipped)", s);
			continue;
		}
		queue_push2(job, SOLVER_INSTALL | SOLVER_SOLVABLE_PROVIDES, id);
		(*nseed)++;
	}
	return 0;
}

int solve_bootstrap(struct repo_meta *metas, size_t nmetas,
		    const struct seed_group *seeds, size_t nseeds,
		    const char *arch, struct pkglist *out,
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
	for (size_t gi = 0; gi < nseeds; gi++) {
		const struct strvec *values = seeds[gi].values;
		if (!values)
			continue;
		for (size_t i = 0; i < values->n; i++) {
			Id sid = pool_str2id(pool, values->v[i], 1);
			seedsv->requires = repo_addid_dep(seedrepo, seedsv->requires, sid, 0);
		}
	}
	repo_internalize(seedrepo);

	pool_addfileprovides(pool);
	pool_createwhatprovides(pool);

	Queue job;
	queue_init(&job);
	int nseed = 0;
	/*
	 * Seed entries are package names or capabilities (e.g. the file path of
	 * the rpm/dnf executable or the shell).  Skip capabilities and
	 * package-manager path candidates the repositories do not provide, but
	 * require every --early-include entry; all are resolved through
	 * SOLVER_SOLVABLE_PROVIDES.
	 */
	for (size_t gi = 0; gi < nseeds; gi++) {
		if (add_seed_group(pool, &job, &seeds[gi], &nseed, err) != 0) {
			queue_free(&job);
			pool_free(pool);
			return -1;
		}
	}
	if (nseed == 0) {
		rb_error(err, "none of the bootstrap seeds are available in the repositories");
		queue_free(&job);
		pool_free(pool);
		return -1;
	}

	Queue bootstrap_ids;
	queue_init(&bootstrap_ids);
	/*
	 * Follow hard dependencies only.  libsolv installs recommended
	 * dependencies by default; the bootstrap runtime must not depend on
	 * them (Stage 2 also runs the package manager with weak deps off).
	 */
	int add_rc = solve_job(pool, &job, 1, NULL, "dependency resolution failed",
			       out, &bootstrap_ids, err);
	queue_free(&job);
	if (add_rc == 0 && out_recommends)
		add_rc = solve_recommends(pool, &bootstrap_ids, out_recommends,
					  err);
	queue_free(&bootstrap_ids);
	pool_free(pool);
	return add_rc;
}
