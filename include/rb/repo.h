#ifndef RB_REPO_H
#define RB_REPO_H

#include <stddef.h>

#include <rb/pkg.h>

/* ------------------------------------------------------------------ */
/* repository metadata + downloads (librepo)                          */
/* ------------------------------------------------------------------ */
struct repo_meta {
	char *id;
	char *baseurl;
	char *primary;    /* local path */
	char *filelists;  /* local path or NULL */
};

struct dl_opts {
	const char *cache_dir;
};

void repo_meta_free(struct repo_meta *m);

/* Download repomd.xml and the selected metadata for one repository. */
int repo_fetch_metadata(const char *id, const char *repo_url,
			const struct dl_opts *opts, struct repo_meta *out,
			char **err);

/* Download a single package into the cache; returns its local path. */
int package_download(const struct dl_opts *opts, const struct pkg *p,
		     char **out_path, char **err);

/* Fetch a small file (e.g. a signing key) to dest. */
int fetch_file(const char *url, const char *dest, char **err);

#endif /* RB_REPO_H */
