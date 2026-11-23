#define _GNU_SOURCE
#include <rb/rb.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <librepo/librepo.h>

/* ------------------------------------------------------------------ */
/* repo_meta                                                          */
/* ------------------------------------------------------------------ */
void repo_meta_init(struct repo_meta *m)
{
	memset(m, 0, sizeof *m);
}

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
	/* Honour proxy environment variables explicitly. */
	const char *proxy = getenv("https_proxy");
	if (!proxy || !*proxy)
		proxy = getenv("HTTPS_PROXY");
	if (!proxy || !*proxy)
		proxy = getenv("http_proxy");
	if (!proxy || !*proxy)
		proxy = getenv("HTTP_PROXY");
	if (proxy && *proxy) {
		char *p = xstrdup(proxy);
		char *scheme = strstr(p, "://");
		if (scheme) {
			*scheme = 0;
			lr_handle_setopt(h, NULL, LRO_PROXY, scheme + 3);
			if (strcmp(p, "socks5") == 0)
				lr_handle_setopt(h, NULL, LRO_PROXYTYPE, LR_PROXY_SOCKS5);
			else if (strcmp(p, "socks4") == 0)
				lr_handle_setopt(h, NULL, LRO_PROXYTYPE, LR_PROXY_SOCKS4);
			else
				lr_handle_setopt(h, NULL, LRO_PROXYTYPE, LR_PROXY_HTTP);
		} else {
			lr_handle_setopt(h, NULL, LRO_PROXY, p);
		}
		free(p);
	}
	return h;
}

/* Download `url` into `dest`.  Returns 0 on success. */
static int download_url(const char *url, const char *dest, char **err)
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

int fetch_file(const char *url, const char *dest, char **err)
{
	return download_url(url, dest, err);
}

/* ------------------------------------------------------------------ */
/* metadata download                                                  */
/* ------------------------------------------------------------------ */
static int is_zck_or_db(const char *loc)
{
	if (!loc)
		return 1;
	size_t n = strlen(loc);
	if (n >= 4 && strcmp(loc + n - 4, ".zck") == 0)
		return 1;
	if (strstr(loc, ".sqlite"))
		return 1;
	return 0;
}

static LrYumRepoMdRecord *pick_record(LrYumRepoMd *md, const char *type)
{
	LrYumRepoMdRecord *fallback = NULL;
	for (GSList *it = md->records; it; it = it->next) {
		LrYumRepoMdRecord *r = it->data;
		if (strcmp(r->type, type) != 0)
			continue;
		if (is_zck_or_db(r->location_href))
			continue;
		if (strstr(r->location_href, ".xml"))
			return r;
		if (!fallback)
			fallback = r;
	}
	return fallback;
}

/* ------------------------------------------------------------------ */
/* metadata download                                                  */
/* ------------------------------------------------------------------ */
int repo_fetch_metadata(const struct repo_spec *spec, const char *arch,
			const struct dl_opts *opts, struct repo_meta *out, char **err)
{
	repo_meta_init(out);
	out->id = xstrdup(spec->id);
	const char *basearch = arch_basearch(arch);
	char *base = tmpl_expand(spec->baseurl, arch, basearch);
	if (!base || !*base) {
		rb_error(err, "repository %s has no baseurl", spec->id);
		free(base);
		return -1;
	}
	/* strip trailing slash */
	size_t bl = strlen(base);
	while (bl > 0 && base[bl - 1] == '/')
		base[--bl] = 0;
	out->baseurl = base;

	char *destdir = path_join(opts->cache_dir, "metadata");
	destdir = xrealloc(destdir, strlen(destdir) + strlen(spec->id) + 2);
	strcat(destdir, "/");
	strcat(destdir, spec->id);
	mkdir_p(destdir, 0755);

	char *repomd_path = path_join(destdir, "repodata/repomd.xml");
	char *repomd_url = xasprintf("%s/repodata/repomd.xml", base);
	if (download_url(repomd_url, repomd_path, err) != 0) {
		free(destdir); free(repomd_path); free(repomd_url);
		return -1;
	}
	free(repomd_url);

	LrYumRepoMd *md = lr_yum_repomd_init();
	int fd = open(repomd_path, O_RDONLY);
	if (fd < 0) {
		rb_error(err, "open %s: %s", repomd_path, strerror(errno));
		free(destdir); free(repomd_path);
		return -1;
	}
	GError *gerr = NULL;
	gboolean ok = lr_yum_repomd_parse_file(md, fd, NULL, NULL, &gerr);
	close(fd);
	if (!ok) {
		rb_error(err, "parse %s: %s", repomd_path, gerr ? gerr->message : "parse error");
		if (gerr)
			g_error_free(gerr);
		lr_yum_repomd_free(md);
		free(destdir); free(repomd_path);
		return -1;
	}
	free(repomd_path);

	struct {
		const char *type;
		const char *alt;
		char **slot;
	} want[] = {
		{ "primary", NULL, &out->primary },
		{ "filelists", NULL, &out->filelists },
	};

	for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		LrYumRepoMdRecord *r = pick_record(md, want[i].type);
		if (!r && want[i].alt)
			r = pick_record(md, want[i].alt);
		if (!r)
			continue;
		char *local = path_join(destdir, r->location_href);
		char *url = xasprintf("%s/%s", base, r->location_href);
		if (download_url(url, local, err) != 0) {
			/* filelists is optional; primary is not */
			if (strcmp(want[i].type, "primary") == 0) {
				free(local); free(url);
				lr_yum_repomd_free(md);
				free(destdir);
				return -1;
			}
			LOGW("repo %s: %s metadata unavailable: %s", spec->id, r->type, *err ? *err : "?");
			free(local); free(url);
			continue;
		}
		if (r->checksum && r->checksum[0]) {
			if (verify_checksum(local, r->checksum_type, r->checksum, err) != 0) {
				free(local); free(url);
				lr_yum_repomd_free(md);
				free(destdir);
				return -1;
			}
		}
		*want[i].slot = local;
		free(url);
	}
	lr_yum_repomd_free(md);
	free(destdir);

	if (!out->primary) {
		rb_error(err, "repo %s: no primary metadata in repomd.xml", spec->id);
		return -1;
	}
	LOGI("repo %s: metadata ready (%s)", spec->id, out->baseurl);
	return 0;
}

/* ------------------------------------------------------------------ */
/* package download                                                   */
/* ------------------------------------------------------------------ */
int package_download(const struct dl_opts *opts, const struct pkg *p,
		     char **out_path, char **err)
{
	const char *ctype = p->checksum_type && p->checksum_type[0] ? p->checksum_type : "sha256";
	char *dest;
	if (p->checksum && p->checksum[0])
		dest = xasprintf("%s/packages/%s/%s", opts->cache_dir, ctype, p->checksum);
	else
		dest = xasprintf("%s/packages/url/%s", opts->cache_dir, p->name);

	if (access(dest, R_OK) == 0) {
		if (!p->checksum || !p->checksum[0] ||
		    verify_checksum(dest, ctype, p->checksum, NULL) == 0) {
			*out_path = dest;
			return 0;
		}
	}
	char *url = xasprintf("%s/%s", p->baseurl, p->location);
	if (download_url(url, dest, err) != 0) {
		free(url);
		free(dest);
		return -1;
	}
	free(url);
	if (p->checksum && p->checksum[0]) {
		if (verify_checksum(dest, ctype, p->checksum, err) != 0) {
			unlink(dest);
			free(dest);
			return -1;
		}
	}
	*out_path = dest;
	return 0;
}
