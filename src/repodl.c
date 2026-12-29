#define _GNU_SOURCE
#include <rb/pkg.h>
#include <rb/repo.h>
#include <rb/util.h>
#include <rb/version.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <librepo/librepo.h>

/* ------------------------------------------------------------------ */
/* repo_meta                                                          */
/* ------------------------------------------------------------------ */
void repo_meta_free(struct repo_meta *m)
{
	free(m->id);
	free(m->baseurl);
	free(m->primary);
	free(m->filelists);
	memset(m, 0, sizeof *m);
}

/* ------------------------------------------------------------------ */
/* librepo helpers                                                    */
/* ------------------------------------------------------------------ */
static LrHandle *new_handle(void)
{
	LrHandle *h = lr_handle_init();
	lr_handle_setopt(h, NULL, LRO_REPOTYPE, LRR_YUM_REPO);
	lr_handle_setopt(h, NULL, LRO_CHECKSUM, 1L);
	lr_handle_setopt(h, NULL, LRO_CONNECTTIMEOUT, 30L);
	lr_handle_setopt(h, NULL, LRO_MAXMIRRORTRIES, 3L);
	lr_handle_setopt(h, NULL, LRO_USERAGENT, "rpmbootstrap/" RB_VERSION);
	return h;
}

/* Download `url` into `dest`.  Returns 0 on success. */
int fetch_file(const char *url, const char *dest, char **err)
{
	char *dir = xstrdup(dest);
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = 0;
		mkdir_p(dir, 0755);
	}
	free(dir);

	LrHandle *h = new_handle();
	int fd = open(dest, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		lr_handle_free(h);
		rb_error(err, "open %s: %s", dest, strerror(errno));
		return -1;
	}
	LOGI("download: starting %s", url);
	GError *gerr = NULL;
	gboolean ok = lr_download_url(h, url, fd, &gerr);
	close(fd);
	lr_handle_free(h);
	if (!ok) {
		rb_error(err, "download %s: %s", url, gerr ? gerr->message : "unknown error");
		if (gerr)
			g_error_free(gerr);
		unlink(dest);
		return -1;
	}
	if (gerr)
		g_error_free(gerr);
	return 0;
}

/* ------------------------------------------------------------------ */
/* metadata download                                                  */
/* ------------------------------------------------------------------ */
static int safe_relpath(const char *path)
{
	if (!path || !*path || path[0] == '/')
		return 0;
	struct strvec parts;
	sv_init(&parts);
	rb_path_components(path, &parts);
	int safe = 1;
	for (size_t i = 0; i < parts.n; i++) {
		if (strcmp(parts.v[i], ".") == 0 ||
		    strcmp(parts.v[i], "..") == 0) {
			safe = 0;
			break;
		}
	}
	sv_free(&parts);
	return safe;
}

static LrYumRepoMdRecord *pick_record(LrYumRepoMd *md, const char *type)
{
	LrYumRepoMdRecord *fallback = NULL;
	for (GSList *it = md->records; it; it = it->next) {
		LrYumRepoMdRecord *r = it->data;
		if (strcmp(r->type, type) != 0 || !r->location_href)
			continue;
		const char *loc = r->location_href;
		size_t n = strlen(loc);
		if ((n >= 4 && strcmp(loc + n - 4, ".zck") == 0) ||
		    strstr(loc, ".sqlite"))
			continue;
		if (strstr(loc, ".xml"))
			return r;
		if (!fallback)
			fallback = r;
	}
	return fallback;
}

int repo_fetch_metadata(const char *id, const char *repo_url,
			const struct dl_opts *opts, struct repo_meta *out, char **err)
{
	int rc = -1;
	char *destdir = NULL;
	char *repomd_path = NULL;
	char *repomd_url = NULL;
	LrYumRepoMd *md = NULL;
	GError *gerr = NULL;

	memset(out, 0, sizeof *out);
	out->id = xstrdup(id);
	char *base = xstrdup(repo_url ? repo_url : "");
	if (!base || !*base) {
		rb_error(err, "repository %s has no baseurl", id);
		free(base);
		goto out;
	}
	/* strip trailing slash */
	size_t bl = strlen(base);
	while (bl > 0 && base[bl - 1] == '/')
		base[--bl] = 0;
	out->baseurl = base;

	destdir = xasprintf("%s/metadata/%s", opts->cache_dir, id);
	repomd_path = path_join(destdir, "repodata/repomd.xml");
	repomd_url = xasprintf("%s/repodata/repomd.xml", base);
	if (fetch_file(repomd_url, repomd_path, err) != 0)
		goto out;
	free(repomd_url);
	repomd_url = NULL;

	md = lr_yum_repomd_init();
	int fd = open(repomd_path, O_RDONLY);
	if (fd < 0) {
		rb_error(err, "open %s: %s", repomd_path, strerror(errno));
		goto out;
	}
	gboolean ok = lr_yum_repomd_parse_file(md, fd, NULL, NULL, &gerr);
	close(fd);
	if (!ok) {
		rb_error(err, "parse %s: %s", repomd_path,
			 gerr ? gerr->message : "parse error");
		goto out;
	}
	free(repomd_path);
	repomd_path = NULL;

	struct {
		const char *type;
		char **slot;
	} want[] = {
		{ "primary", &out->primary },
		{ "filelists", &out->filelists },
	};

	for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		LrYumRepoMdRecord *r = pick_record(md, want[i].type);
		if (!r)
			continue;
		if (!r->checksum || !r->checksum[0]) {
			rb_error(err, "repo %s: %s metadata has no checksum",
				 id, r->type);
			goto out;
		}
		if (!safe_relpath(r->location_href)) {
			rb_error(err, "repo %s: unsafe %s metadata location %s",
				 id, r->type,
				 r->location_href ? r->location_href : "(null)");
			goto out;
		}
		char *local = path_join(destdir, r->location_href);
		char *url = xasprintf("%s/%s", base, r->location_href);
		if (fetch_file(url, local, err) != 0) {
			/* filelists is optional; primary is not */
			if (strcmp(want[i].type, "primary") == 0) {
				free(local);
				free(url);
				goto out;
			}
			LOGW("repo %s: %s metadata unavailable: %s", id,
			     r->type, err && *err ? *err : "?");
			if (err) {
				free(*err);
				*err = NULL;
			}
			free(local);
			free(url);
			continue;
		}
		if (verify_checksum(local, r->checksum_type, r->checksum,
				    err) != 0) {
			unlink(local);
			free(local);
			free(url);
			goto out;
		}
		*want[i].slot = local;
		free(url);
	}

	if (!out->primary) {
		rb_error(err, "repo %s: no primary metadata in repomd.xml", id);
		goto out;
	}
	LOGI("repo %s: metadata ready (%s)", id, out->baseurl);
	rc = 0;
out:
	if (gerr)
		g_error_free(gerr);
	if (md)
		lr_yum_repomd_free(md);
	free(repomd_url);
	free(repomd_path);
	free(destdir);
	return rc;
}

/* ------------------------------------------------------------------ */
/* package download                                                   */
/* ------------------------------------------------------------------ */
int package_download(const struct dl_opts *opts, const struct pkg *p,
		     char **out_path, char **err)
{
	if (!hex_string_valid(p->checksum)) {
		rb_error(err, "package %s has no valid checksum",
			 p->name ? p->name : "?");
		return -1;
	}
	const char *ctype = p->checksum_type && p->checksum_type[0] ? p->checksum_type : "sha256";
	char *dest = xasprintf("%s/packages/%s/%s", opts->cache_dir, ctype,
			       p->checksum);

	if (access(dest, R_OK) == 0 &&
	    verify_checksum(dest, ctype, p->checksum, NULL) == 0) {
		*out_path = dest;
		return 0;
	}
	char *url = xasprintf("%s/%s", p->baseurl, p->location);
	if (fetch_file(url, dest, err) != 0) {
		free(url);
		free(dest);
		return -1;
	}
	free(url);
	if (verify_checksum(dest, ctype, p->checksum, err) != 0) {
		unlink(dest);
		free(dest);
		return -1;
	}
	*out_path = dest;
	return 0;
}
