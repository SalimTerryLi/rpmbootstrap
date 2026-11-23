#define _GNU_SOURCE
#include <rb/rb.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <solv/chksum.h>

/* ------------------------------------------------------------------ */
/* memory                                                             */
/* ------------------------------------------------------------------ */
static void oom(void)
{
	fputs("rpmbootstrap: out of memory\n", stderr);
	abort();
}

void *xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);
	if (!p)
		oom();
	return p;
}

void *xcalloc(size_t n, size_t sz)
{
	void *p = calloc(n ? n : 1, sz ? sz : 1);
	if (!p)
		oom();
	return p;
}

void *xrealloc(void *p, size_t n)
{
	void *q = realloc(p, n ? n : 1);
	if (!q)
		oom();
	return q;
}

char *xstrdup(const char *s)
{
	if (!s)
		return NULL;
	size_t n = strlen(s) + 1;
	char *p = xmalloc(n);
	memcpy(p, s, n);
	return p;
}

char *xstrndup(const char *s, size_t n)
{
	char *p = xmalloc(n + 1);
	memcpy(p, s, n);
	p[n] = 0;
	return p;
}

char *xasprintf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	va_list ap2;
	va_copy(ap2, ap);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0)
		return xstrdup("");
	char *p = xmalloc((size_t)n + 1);
	vsnprintf(p, (size_t)n + 1, fmt, ap2);
	va_end(ap2);
	return p;
}

void rb_error(char **err, const char *fmt, ...)
{
	if (!err)
		return;
	char buf[2048];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	free(*err);
	*err = xstrdup(buf);
}

/* ------------------------------------------------------------------ */
/* string vector                                                      */
/* ------------------------------------------------------------------ */
void sv_init(struct strvec *sv)
{
	sv->v = NULL;
	sv->n = sv->cap = 0;
}

static void sv_grow(struct strvec *sv)
{
	if (sv->n < sv->cap)
		return;
	sv->cap = sv->cap ? sv->cap * 2 : 8;
	sv->v = xrealloc(sv->v, sv->cap * sizeof(*sv->v));
}

void sv_push(struct strvec *sv, const char *s)
{
	if (!s)
		return;
	sv_grow(sv);
	sv->v[sv->n++] = xstrdup(s);
}

void sv_push_owned(struct strvec *sv, char *s)
{
	if (!s)
		return;
	sv_grow(sv);
	sv->v[sv->n++] = s;
}

/* Ensure a NULL terminator follows the last element (argv style). */
void sv_terminate(struct strvec *sv)
{
	if (sv->n == sv->cap) {
		sv->cap = sv->cap ? sv->cap * 2 : 8;
		sv->v = xrealloc(sv->v, sv->cap * sizeof(*sv->v));
	}
	sv->v[sv->n] = NULL;
}

int sv_contains(const struct strvec *sv, const char *s)
{
	if (!s)
		return 0;
	for (size_t i = 0; i < sv->n; i++)
		if (strcmp(sv->v[i], s) == 0)
			return 1;
	return 0;
}

void sv_free(struct strvec *sv)
{
	for (size_t i = 0; i < sv->n; i++)
		free(sv->v[i]);
	free(sv->v);
	sv->v = NULL;
	sv->n = sv->cap = 0;
}

/* ------------------------------------------------------------------ */
/* logging                                                            */
/* ------------------------------------------------------------------ */
static int g_log_level = RB_INFO;

void rb_log_init(int level) { g_log_level = level; }

void rb_log(int level, const char *fmt, ...)
{
	if (level < g_log_level)
		return;
	static const char *names[] = { "DEBUG", "INFO", "WARN", "ERROR" };
	const char *name = (level >= 0 && level <= RB_ERROR) ? names[level] : "?";
	char ts[32];
	time_t now = time(NULL);
	struct tm tm;
	gmtime_r(&now, &tm);
	strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", &tm);
	fprintf(stderr, "%s [%s] ", ts, name);
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	fflush(stderr);
}

/* ------------------------------------------------------------------ */
/* paths and files                                                    */
/* ------------------------------------------------------------------ */
char *path_join(const char *a, const char *b)
{
	if (!a || !*a)
		return xstrdup(b ? b : "");
	if (!b || !*b)
		return xstrdup(a);
	size_t la = strlen(a);
	int slash = (a[la - 1] == '/');
	while (*b == '/')
		b++;
	return slash ? xasprintf("%s%s", a, b) : xasprintf("%s/%s", a, b);
}

int mkdir_p(const char *path, int mode)
{
	if (!path || !*path)
		return 0;
	char *tmp = xstrdup(path);
	size_t len = strlen(tmp);
	while (len > 1 && tmp[len - 1] == '/')
		tmp[--len] = 0;
	for (char *p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = 0;
			if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
				free(tmp);
				return -1;
			}
			*p = '/';
		}
	}
	int rc = 0;
	if (mkdir(tmp, mode) != 0 && errno != EEXIST)
		rc = -1;
	free(tmp);
	return rc;
}

int write_all(int fd, const void *buf, size_t len)
{
	const char *p = buf;
	while (len) {
		ssize_t n = write(fd, p, len);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		p += n;
		len -= (size_t)n;
	}
	return 0;
}

int write_file(const char *path, const void *data, size_t len)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -1;
	int rc = write_all(fd, data, len);
	close(fd);
	return rc;
}

char *read_file(const char *path, size_t *lenp)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return NULL;
	struct stat st;
	if (fstat(fd, &st) != 0) {
		close(fd);
		return NULL;
	}
	size_t len = (size_t)st.st_size;
	char *buf = xmalloc(len + 1);
	size_t off = 0;
	while (off < len) {
		ssize_t n = read(fd, buf + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			free(buf);
			close(fd);
			return NULL;
		}
		if (n == 0)
			break;
		off += (size_t)n;
	}
	close(fd);
	buf[off] = 0;
	if (lenp)
		*lenp = off;
	return buf;
}

int copy_file(const char *src, const char *dst)
{
	int in = open(src, O_RDONLY);
	if (in < 0)
		return -1;
	int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out < 0) {
		close(in);
		return -1;
	}
	char buf[65536];
	int rc = 0;
	for (;;) {
		ssize_t n = read(in, buf, sizeof buf);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			rc = -1;
			break;
		}
		if (n == 0)
			break;
		if (write_all(out, buf, (size_t)n) != 0) {
			rc = -1;
			break;
		}
	}
	close(in);
	close(out);
	return rc;
}

/* ------------------------------------------------------------------ */
/* RPM package format detection helpers (no librpm dependency)        */
/* ------------------------------------------------------------------ */
const char *rb_digest_algo_name(int algo)
{
	switch (algo) {
	case 0:
	case 1:
		return "MD5";
	case 2:
		return "SHA1";
	case 8:
		return "SHA256";
	case 9:
		return "SHA384";
	case 10:
		return "SHA512";
	case 11:
		return "SHA224";
	case 12:
		return "SHA3-256";
	case 13:
		return "SHA3-384";
	case 14:
		return "SHA3-512";
	default:
		return "unknown";
	}
}

int rb_digest_is_modern(int algo)
{
	/* SHA-256/384/512 and the SHA-3 family; SHA-224 is not "modern" here. */
	return algo == 8 || algo == 9 || algo == 10 ||
	       algo == 12 || algo == 13 || algo == 14;
}

/* ------------------------------------------------------------------ */
/* checksums (libsolv)                                                */
/* ------------------------------------------------------------------ */
unsigned char *hex2bin(const char *hex, size_t *lenp)
{
	if (!hex)
		return NULL;
	size_t n = strlen(hex);
	if (n % 2)
		return NULL;
	unsigned char *out = xmalloc(n / 2 + 1);
	for (size_t i = 0; i < n / 2; i++) {
		int hi, lo;
		char a = hex[2 * i], b = hex[2 * i + 1];
		if (a >= '0' && a <= '9') hi = a - '0';
		else if (a >= 'a' && a <= 'f') hi = a - 'a' + 10;
		else if (a >= 'A' && a <= 'F') hi = a - 'A' + 10;
		else { free(out); return NULL; }
		if (b >= '0' && b <= '9') lo = b - '0';
		else if (b >= 'a' && b <= 'f') lo = b - 'a' + 10;
		else if (b >= 'A' && b <= 'F') lo = b - 'A' + 10;
		else { free(out); return NULL; }
		out[i] = (unsigned char)((hi << 4) | lo);
	}
	if (lenp)
		*lenp = n / 2;
	return out;
}

int verify_checksum(const char *path, const char *type, const char *hex, char **err)
{
	if (!hex || !*hex)
		return 0;
	Id tid = solv_chksum_str2type(type ? type : "sha256");
	if (tid == 0) {
		rb_error(err, "unsupported checksum type %s", type ? type : "(null)");
		return -1;
	}
	Chksum *chk = solv_chksum_create(tid);
	if (!chk) {
		rb_error(err, "cannot create %s checksum", type);
		return -1;
	}
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		solv_chksum_free(chk, NULL);
		rb_error(err, "open %s: %s", path, strerror(errno));
		return -1;
	}
	char buf[65536];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof buf);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			solv_chksum_free(chk, NULL);
			rb_error(err, "read %s: %s", path, strerror(errno));
			return -1;
		}
		if (n == 0)
			break;
		solv_chksum_add(chk, buf, (int)n);
	}
	close(fd);
	int len = 0;
	const unsigned char *sum = solv_chksum_get(chk, &len);
	size_t want_len = 0;
	unsigned char *want = hex2bin(hex, &want_len);
	int rc = 0;
	if (!sum || !want || (size_t)len != want_len || memcmp(sum, want, want_len) != 0) {
		rb_error(err, "%s checksum mismatch for %s", type ? type : "sha256", path);
		rc = -1;
	}
	free(want);
	solv_chksum_free(chk, NULL);
	return rc;
}
