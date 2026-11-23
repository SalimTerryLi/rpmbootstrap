#define _GNU_SOURCE
#include <rb/rb.h>

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MANIFEST_SUBDIR "var/lib/rpmbootstrap"
#define METADATA_NAME "bootstrap-metadata"
#define PACKAGES_NAME "bootstrap-packages"
#define FILES_NAME "bootstrap-files"

/* ------------------------------------------------------------------ */
/* manifest                                                           */
/* ------------------------------------------------------------------ */
void manifest_init(struct manifest *m)
{
	memset(m, 0, sizeof *m);
}

void manifest_free(struct manifest *m)
{
	sv_free(&m->nevras);
	sv_free(&m->repo_ids);
	sv_free(&m->checksums);
	sv_free(&m->checksum_types);
	sv_free(&m->locations);
	sv_free(&m->files);
	memset(m, 0, sizeof *m);
}

static char *manifest_dir(const char *root)
{
	return path_join(root, MANIFEST_SUBDIR);
}

int manifest_remove(const char *root)
{
	char *dir = manifest_dir(root);
	/* remove files then dir */
	char *p1 = path_join(dir, METADATA_NAME);
	char *p2 = path_join(dir, PACKAGES_NAME);
	char *p3 = path_join(dir, FILES_NAME);
	unlink(p1); unlink(p2); unlink(p3);
	free(p1); free(p2); free(p3);
	int rc = rmdir(dir);
	free(dir);
	return rc;
}

int manifest_save(const char *root, const struct manifest *m, char **err)
{
	char *dir = manifest_dir(root);
	if (mkdir_p(dir, 0755) != 0) {
		rb_error(err, "cannot create %s", dir);
		free(dir);
		return -1;
	}
	FILE *f = NULL;
	char *mpath = path_join(dir, METADATA_NAME);
	f = fopen(mpath, "w");
	if (!f) {
		rb_error(err, "cannot write %s", mpath);
		free(mpath); free(dir);
		return -1;
	}
	for (size_t i = 0; i < m->nevras.n; i++) {
		fprintf(f, "PKG\t%s\t%s\t%s\t%s\t%s\n",
			m->nevras.v[i],
			i < m->repo_ids.n ? m->repo_ids.v[i] : "",
			i < m->checksum_types.n ? m->checksum_types.v[i] : "",
			i < m->checksums.n ? m->checksums.v[i] : "",
			i < m->locations.n ? m->locations.v[i] : "");
	}
	for (size_t i = 0; i < m->files.n; i++)
		fprintf(f, "FILE\t%s\n", m->files.v[i]);
	fclose(f);

	char *ppath = path_join(dir, PACKAGES_NAME);
	f = fopen(ppath, "w");
	if (f) {
		for (size_t i = 0; i < m->nevras.n; i++)
			fprintf(f, "%s\t%s\t%s\n", m->nevras.v[i],
				i < m->checksum_types.n ? m->checksum_types.v[i] : "",
				i < m->checksums.n ? m->checksums.v[i] : "");
		fclose(f);
	}
	char *fpath = path_join(dir, FILES_NAME);
	f = fopen(fpath, "w");
	if (f) {
		for (size_t i = 0; i < m->files.n; i++)
			fprintf(f, "%s\n", m->files.v[i]);
		fclose(f);
	}
	free(mpath); free(ppath); free(fpath); free(dir);
	return 0;
}

/* ------------------------------------------------------------------ */
/* simple string hash set                                             */
/* ------------------------------------------------------------------ */
struct strset {
	char **slots;
	size_t cap, n;
};

static size_t sset_hash(const char *s)
{
	size_t h = 1469598103934665603ULL;
	for (; *s; s++) {
		h ^= (unsigned char)*s;
		h *= 1099511628211ULL;
	}
	return h;
}

static void sset_grow(struct strset *set);

static void sset_add(struct strset *set, const char *s)
{
	if (!s)
		return;
	if (set->n * 2 >= set->cap)
		sset_grow(set);
	size_t mask = set->cap - 1;
	size_t i = sset_hash(s) & mask;
	while (set->slots[i]) {
		if (strcmp(set->slots[i], s) == 0)
			return;
		i = (i + 1) & mask;
	}
	set->slots[i] = xstrdup(s);
	set->n++;
}

static void sset_grow(struct strset *set)
{
	size_t ncap = set->cap ? set->cap * 2 : 4096;
	char **nslots = xcalloc(ncap, sizeof(char *));
	size_t mask = ncap - 1;
	for (size_t k = 0; k < set->cap; k++) {
		if (!set->slots[k])
			continue;
		size_t i = sset_hash(set->slots[k]) & mask;
		while (nslots[i])
			i = (i + 1) & mask;
		nslots[i] = set->slots[k];
	}
	free(set->slots);
	set->slots = nslots;
	set->cap = ncap;
}

static int sset_has(struct strset *set, const char *s)
{
	if (!set->cap)
		return 0;
	size_t mask = set->cap - 1;
	size_t i = sset_hash(s) & mask;
	while (set->slots[i]) {
		if (strcmp(set->slots[i], s) == 0)
			return 1;
		i = (i + 1) & mask;
	}
	return 0;
}

static void sset_free(struct strset *set)
{
	for (size_t i = 0; i < set->cap; i++)
		free(set->slots[i]);
	free(set->slots);
}

static void rmtree(const char *path)
{
	struct stat st;
	if (lstat(path, &st) != 0)
		return;
	if (S_ISDIR(st.st_mode)) {
		DIR *d = opendir(path);
		if (d) {
			struct dirent *e;
			while ((e = readdir(d))) {
				if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
					continue;
				char *c = path_join(path, e->d_name);
				rmtree(c);
				free(c);
			}
			closedir(d);
		}
		rmdir(path);
	} else {
		unlink(path);
	}
}

void cleanup_run(const struct ns_config *cfg, const char *root,
		struct manifest *m, const char *temp_resolv)
{
	int removed = 0;
	char *p;

	if (temp_resolv && *temp_resolv) {
		p = path_join(root, temp_resolv);
		struct stat rst;
		/* Only remove the regular file we created; never a symlink the
		 * target's own configuration may have installed. */
		if (lstat(p, &rst) == 0 && !S_ISLNK(rst.st_mode) && unlink(p) == 0)
			LOGI("cleanup: removed temporary %s", temp_resolv);
		free(p);
	}

	/* Query the target RPM database for all owned paths. */
	struct strset owned;
	memset(&owned, 0, sizeof owned);
	char *rpm = "/usr/bin/rpm";
	char *target_rpm = path_join(root, "usr/bin/rpm");
	int have_owned = 0;
	if (access(target_rpm, X_OK) == 0) {
		char *argv[] = { rpm, "-qa", "--qf", "[%{FILENAMES}\n]", NULL };
		char *out = NULL;
		size_t outlen = 0;
		if (ns_output(cfg, argv, &out, &outlen, NULL) == 0 && out) {
			char *save = NULL;
			for (char *ln = strtok_r(out, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
				while (*ln == ' ' || *ln == '\t')
					ln++;
				if (*ln)
					sset_add(&owned, ln);
			}
			have_owned = 1;
		}
		free(out);
	}
	free(target_rpm);

	if (have_owned && m) {
		/* Remove manifest files not owned by an installed package. */
		for (size_t i = m->files.n; i-- > 0;) {
			const char *f = m->files.v[i];
			if (strncmp(f, "/var/lib/rpmbootstrap/", 22) == 0)
				continue;
			if (sset_has(&owned, f))
				continue;
			char *rp = path_join(root, f);
			struct stat st;
			if (lstat(rp, &st) == 0) {
				if (S_ISDIR(st.st_mode)) {
					if (rmdir(rp) == 0)
						removed++;
				} else if (unlink(rp) == 0) {
					removed++;
				}
			}
			free(rp);
		}
		LOGI("cleanup: removed %d unowned paths", removed);
	}
	sset_free(&owned);

	const char *caches[] = { "/var/cache/dnf", "/var/cache/libdnf5",
				 "/var/cache/yum", "/var/cache/PackageKit" };
	for (size_t i = 0; i < sizeof caches / sizeof caches[0]; i++) {
		char *cp = path_join(root, caches[i]);
		rmtree(cp);
		free(cp);
	}
	manifest_remove(root);
}
