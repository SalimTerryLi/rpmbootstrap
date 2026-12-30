#define _GNU_SOURCE
#include <rb/util.h>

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
/* string builder                                                     */
/* ------------------------------------------------------------------ */
void sb_init(struct strbuf *sb)
{
	memset(sb, 0, sizeof *sb);
}

void sb_clear(struct strbuf *sb)
{
	sb->len = 0;
	if (sb->v)
		sb->v[0] = 0;
}

void sb_append(struct strbuf *sb, const char *s, size_t n)
{
	if (sb->len + n + 1 > sb->cap) {
		size_t cap = sb->cap ? sb->cap : 64;
		while (cap < sb->len + n + 1)
			cap *= 2;
		sb->v = xrealloc(sb->v, cap);
		sb->cap = cap;
	}
	if (n)
		memcpy(sb->v + sb->len, s, n);
	sb->len += n;
	sb->v[sb->len] = 0;
}

void sb_addc(struct strbuf *sb, char c)
{
	sb_append(sb, &c, 1);
}

const char *sb_str(const struct strbuf *sb)
{
	return sb->v ? sb->v : "";
}

char *sb_take(struct strbuf *sb)
{
	char *s = sb->v ? sb->v : xstrdup("");
	memset(sb, 0, sizeof *sb);
	return s;
}

void sb_free(struct strbuf *sb)
{
	free(sb->v);
	memset(sb, 0, sizeof *sb);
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

static int ensure_dir(const char *path, int mode)
{
	if (mkdir(path, mode) == 0)
		return 0;
	if (errno != EEXIST)
		return -1;
	struct stat st;
	if (stat(path, &st) != 0)
		return -1;
	if (!S_ISDIR(st.st_mode)) {
		errno = ENOTDIR;
		return -1;
	}
	return 0;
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
			if (ensure_dir(tmp, mode) != 0) {
				free(tmp);
				return -1;
			}
			*p = '/';
		}
	}
	int rc = ensure_dir(tmp, mode);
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

static char *dirname_dup(const char *path);

static int copy_file_atomic(const char *dst, int in, const struct stat *st,
			    mode_t create_mode, int preserve_attrs,
			    uid_t uid, gid_t gid)
{
	char *dir = dirname_dup(dst);
	char *tmp = xasprintf("%s/.rpmbootstrap.tmp-XXXXXX", dir);
	free(dir);
	int out = mkostemp(tmp, O_CLOEXEC);
	if (out < 0) {
		int e = errno;
		free(tmp);
		errno = e;
		return -1;
	}
	int rc = 0;
	int saved_errno = 0;
	char buf[65536];
	for (;;) {
		ssize_t n = read(in, buf, sizeof buf);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			saved_errno = errno;
			rc = -1;
			break;
		}
		if (n == 0)
			break;
		if (write_all(out, buf, (size_t)n) != 0) {
			saved_errno = errno;
			rc = -1;
			break;
		}
	}
	if (rc == 0 && (uid != (uid_t)-1 || gid != (gid_t)-1)) {
		if (fchown(out, uid, gid) != 0) {
			saved_errno = errno;
			rc = -1;
		}
	}
	if (rc == 0) {
		mode_t mode = preserve_attrs ? (st->st_mode & 07777)
					     : create_mode;
		if (fchmod(out, mode) != 0) {
			saved_errno = errno;
			rc = -1;
		}
	}
	if (rc == 0 && preserve_attrs) {
		struct timespec times[2] = { st->st_atim, st->st_mtim };
		if (futimens(out, times) != 0) {
			saved_errno = errno;
			rc = -1;
		}
	}
	if (close(out) != 0 && rc == 0) {
		saved_errno = errno;
		rc = -1;
	}
	if (rc == 0 && rename(tmp, dst) != 0) {
		saved_errno = errno;
		rc = -1;
	}
	if (rc != 0) {
		int unlink_errno = 0;
		if (unlink(tmp) != 0)
			unlink_errno = errno;
		if (unlink_errno)
			LOGW("cannot remove temporary file %s: %s", tmp,
			     strerror(unlink_errno));
		errno = saved_errno ? saved_errno : EIO;
	}
	free(tmp);
	return rc;
}

int rb_copy_file_into_target(const char *root, const char *rel,
			     const char *src, mode_t mode,
			     int preserve_attrs, uid_t uid, gid_t gid,
			     char **out_path, char **err)
{
	if (out_path)
		*out_path = NULL;
	int in = open(src, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
	if (in < 0) {
		int e = errno;
		rb_error(err, "cannot copy %s to %s: %s", src, rel,
			 strerror(e));
		return -1;
	}
	struct stat st;
	if (fstat(in, &st) != 0) {
		int e = errno;
		close(in);
		rb_error(err, "cannot copy %s to %s: %s", src, rel,
			 strerror(e));
		return -1;
	}
	if (!S_ISREG(st.st_mode)) {
		close(in);
		rb_error(err, "cannot copy %s to %s: source is not a regular file",
			 src, rel);
		return -1;
	}
	char *dst = NULL;
	if (rb_prepare_target_path(root, rel, &dst, err) != 0) {
		close(in);
		return -1;
	}
	struct stat dst_st;
	if (lstat(dst, &dst_st) == 0) {
		if (S_ISDIR(dst_st.st_mode)) {
			rb_error(err, "cannot copy %s to %s: destination is a directory",
				 src, rel);
			close(in);
			free(dst);
			return -1;
		}
		if (!S_ISREG(dst_st.st_mode)) {
			rb_error(err, "cannot copy %s to %s: destination is not a regular file",
				 src, rel);
			close(in);
			free(dst);
			return -1;
		}
	} else if (errno != ENOENT) {
		int e = errno;
		rb_error(err, "cannot copy %s to %s: %s", src, rel,
			 strerror(e));
		close(in);
		free(dst);
		return -1;
	}
	if (copy_file_atomic(dst, in, &st, mode, preserve_attrs, uid, gid) != 0) {
		int e = errno;
		rb_error(err, "cannot copy %s to %s: %s", src, rel,
			 strerror(e));
		close(in);
		free(dst);
		return -1;
	}
	close(in);
	if (out_path)
		*out_path = dst;
	else
		free(dst);
	return 0;
}

/* ------------------------------------------------------------------ */
/* target path handling                                               */
/* ------------------------------------------------------------------ */
int rb_next_path_component(const char **cursor, const char **start,
			   size_t *len)
{
	const char *p = *cursor;
	while (*p == '/')
		p++;
	if (!*p) {
		*cursor = p;
		return 0;
	}
	const char *s = p;
	while (*p && *p != '/')
		p++;
	*start = s;
	*len = (size_t)(p - s);
	*cursor = p;
	return 1;
}

void rb_path_components(const char *path, struct strvec *out)
{
	const char *p = path ? path : "", *start;
	size_t len;
	while (rb_next_path_component(&p, &start, &len))
		sv_push_owned(out, xstrndup(start, len));
}

size_t rb_path_depth(const char *path)
{
	size_t depth = 0;
	for (; path && *path; path++)
		if (*path == '/')
			depth++;
	return depth;
}

static char *clean_rel_impl(const char *name, int reject_dotdot, char **err)
{
	/* Collapse ".", "//" and ".." and strip any leading slash. */
	struct strvec parts;
	sv_init(&parts);
	const char *p = name, *start;
	size_t len;
	while (rb_next_path_component(&p, &start, &len)) {
		if (len == 1 && start[0] == '.')
			continue;
		if (len == 2 && start[0] == '.' && start[1] == '.') {
			if (reject_dotdot) {
				rb_error(err, "target path %s contains '..'", name);
				sv_free(&parts);
				return NULL;
			}
			if (parts.n)
				free(parts.v[--parts.n]);
			continue;
		}
		sv_push_owned(&parts, xstrndup(start, len));
	}
	size_t total = 0;
	for (size_t i = 0; i < parts.n; i++)
		total += strlen(parts.v[i]) + 1;
	char *out = xmalloc(total + 1);
	out[0] = 0;
	for (size_t i = 0; i < parts.n; i++) {
		if (i)
			strcat(out, "/");
		strcat(out, parts.v[i]);
	}
	sv_free(&parts);
	return out;
}

char *rb_clean_rel(const char *name)
{
	return clean_rel_impl(name, 0, NULL);
}

static char *dirname_dup(const char *path)
{
	const char *slash = strrchr(path, '/');
	if (!slash)
		return xstrdup(".");
	if (slash == path)
		return xstrdup("/");
	return xstrndup(path, (size_t)(slash - path));
}

static const char *basename_ptr(const char *path)
{
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

/* Push the components of `s` onto the stack in reverse order, so that popping
 * from the back yields them left to right.  Empty components and "." are
 * dropped; ".." is kept (it is resolved against the current directory). */
static void push_components_rev(struct strvec *stack, const char *s)
{
	struct strvec fwd;
	sv_init(&fwd);
	rb_path_components(s, &fwd);
	for (size_t i = fwd.n; i-- > 0;) {
		if (strcmp(fwd.v[i], ".") == 0) {
			free(fwd.v[i]);
			continue;
		}
		sv_push_owned(stack, fwd.v[i]); /* move ownership */
	}
	free(fwd.v);
}

/* Resolve rel under root, following symlinks while staying inside root. */
int rb_secure_resolve(const char *root, const char *rel, char **out, char **err)
{
	if (!root || !*root) {
		rb_error(err, "target root path is empty");
		return -1;
	}
	struct strvec stack;
	sv_init(&stack);
	char *clean = clean_rel_impl(rel, 1, err);
	if (!clean)
		return -1;
	push_components_rev(&stack, clean);
	free(clean);

	char *cur = xstrdup(root);
	int rc = 0;
	size_t hops = 0;
	unsigned long steps = 0;
	while (stack.n) {
		if (++steps > 1000000) {
			rb_error(err, "path resolution too long for %s", rel);
			rc = -1;
			break;
		}
		char *part = stack.v[--stack.n]; /* take ownership */
		if (strcmp(part, "..") == 0) {
			free(part);
			if (strcmp(cur, root) == 0) {
				rb_error(err, "path %s escapes root", rel);
				rc = -1;
				break;
			}
			char *parent = dirname_dup(cur);
			free(cur);
			cur = parent;
			continue;
		}
		char *next = xasprintf("%s/%s", cur, part);
		struct stat st;
		if (lstat(next, &st) == 0 && S_ISLNK(st.st_mode)) {
			if (++hops > 256) {
				rb_error(err, "symlink cycle resolving %s", rel);
				free(next); free(part);
				rc = -1;
				break;
			}
			char linkbuf[4096];
			ssize_t l = readlink(next, linkbuf, sizeof linkbuf - 1);
			if (l < 0) {
				rb_error(err, "readlink %s: %s", next, strerror(errno));
				free(next); free(part);
				rc = -1;
				break;
			}
			linkbuf[l] = 0;
			free(next);
			free(part);
			if (linkbuf[0] == '/') {
				free(cur);
				cur = xstrdup(root);
			}
			/* The link target is resolved before the remaining
			 * components, relative to cur for a relative link. */
			push_components_rev(&stack, linkbuf);
			continue;
		}
		free(part);
		free(cur);
		cur = next;
	}
	sv_free(&stack);

	if (rc == 0) {
		size_t rl = strlen(root);
		if (strcmp(cur, root) != 0 &&
		    (strncmp(cur, root, rl) != 0 || cur[rl] != '/')) {
			rb_error(err, "path %s escapes root", rel);
			rc = -1;
		}
	}
	if (rc == 0)
		*out = cur;
	else
		free(cur);
	return rc;
}

int rb_secure_mkdir_p(const char *root, const char *rel, int mode,
		      struct strvec *created, char **err)
{
	char *clean = clean_rel_impl(rel, 1, err);
	if (!clean)
		return -1;
	struct strvec parts;
	sv_init(&parts);
	rb_path_components(clean, &parts);
	free(clean);

	char *prefix = xstrdup("");
	char *target = NULL;
	int rc = 0;
	for (size_t i = 0; i < parts.n && rc == 0; i++) {
		char *next = *prefix
			? xasprintf("%s/%s", prefix, parts.v[i])
			: xstrdup(parts.v[i]);
		free(prefix);
		prefix = next;
		if (rb_secure_resolve(root, prefix, &target, err) != 0) {
			rc = -1;
			break;
		}
		struct stat st;
		int is_dir = 0;
		if (lstat(target, &st) == 0) {
			if (!S_ISDIR(st.st_mode)) {
				rb_error(err, "%s exists and is not a directory",
					 target);
				rc = -1;
			} else {
				is_dir = 1;
			}
		} else if (errno != ENOENT) {
			rb_error(err, "cannot inspect %s: %s", target,
				 strerror(errno));
			rc = -1;
		} else {
			mode_t m = i + 1 == parts.n ? (mode_t)mode : 0755;
			if (mkdir(target, m) != 0) {
				rb_error(err, "cannot create %s: %s", target,
					 strerror(errno));
				rc = -1;
			} else {
				is_dir = 1;
				if (created)
					sv_push(created, prefix);
			}
		}
		if (rc == 0 && i + 1 == parts.n && is_dir &&
		    chmod(target, (mode_t)mode) != 0) {
			rb_error(err, "chmod %s: %s", target, strerror(errno));
			rc = -1;
		}
		free(target);
		target = NULL;
	}
	if (rc == 0 && parts.n == 0) {
		if (rb_secure_resolve(root, "", &target, err) != 0 ||
		    mkdir_p(target, mode) != 0) {
			if (target == NULL)
				rb_error(err, "cannot create %s: %s", root,
					 strerror(errno));
			rc = -1;
		}
		free(target);
	}
	free(prefix);
	sv_free(&parts);
	return rc;
}
static int parent_target(const char *root, const char *rel, int create_parents,
			 char **out, char **err)
{
	char *dir = dirname_dup(rel);
	char *pd = NULL;
	if (rb_secure_resolve(root, dir, &pd, err) != 0) {
		free(dir);
		return -1;
	}
	if (create_parents && mkdir_p(pd, 0755) != 0) {
		rb_error(err, "mkdir %s: %s", pd, strerror(errno));
		free(pd);
		free(dir);
		return -1;
	}
	free(dir);
	*out = xasprintf("%s/%s", pd, basename_ptr(rel));
	free(pd);
	return 0;
}

static char *validated_clean_rel(const char *rel, char **err)
{
	if (!rel || !*rel) {
		rb_error(err, "empty target path");
		return NULL;
	}
	char *clean = clean_rel_impl(rel, 1, err);
	if (!clean)
		return NULL;
	if (!*clean) {
		rb_error(err, "empty target path");
		free(clean);
		return NULL;
	}
	return clean;
}

int rb_prepare_target_path(const char *root, const char *rel, char **out,
			   char **err)
{
	char *clean = validated_clean_rel(rel, err);
	if (!clean)
		return -1;
	int rc = parent_target(root, clean, 1, out, err);
	free(clean);
	return rc;
}

int rb_resolve_target_path(const char *root, const char *rel, char **out,
			   char **err)
{
	char *clean = validated_clean_rel(rel, err);
	if (!clean)
		return -1;
	int rc = parent_target(root, clean, 0, out, err);
	free(clean);
	return rc;
}

int rb_target_access(const char *root, const char *rel, int mode)
{
	char *path = NULL;
	char *err = NULL;
	if (rb_secure_resolve(root, rel, &path, &err) != 0) {
		free(err);
		return -1;
	}
	int rc = access(path, mode);
	free(path);
	return rc;
}

/* ------------------------------------------------------------------ */
/* checksums (libsolv)                                                */
/* ------------------------------------------------------------------ */
static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

int hex_string_valid(const char *hex)
{
	if (!hex || !*hex)
		return 0;
	size_t n = 0;
	for (; hex[n]; n++)
		if (hex_digit(hex[n]) < 0)
			return 0;
	return n % 2 == 0;
}

unsigned char *hex2bin(const char *hex, size_t *lenp)
{
	if (!hex)
		return NULL;
	size_t n = strlen(hex);
	if (n % 2)
		return NULL;
	unsigned char *out = xmalloc(n / 2 + 1);
	for (size_t i = 0; i < n / 2; i++) {
		int hi = hex_digit(hex[2 * i]);
		int lo = hex_digit(hex[2 * i + 1]);
		if (hi < 0 || lo < 0) {
			free(out);
			return NULL;
		}
		out[i] = (unsigned char)((hi << 4) | lo);
	}
	if (lenp)
		*lenp = n / 2;
	return out;
}

int verify_checksum(const char *path, const char *type, const char *hex, char **err)
{
	size_t want_len = 0;
	unsigned char *want = hex2bin(hex, &want_len);
	if (!want || want_len == 0) {
		free(want);
		rb_error(err, "invalid %s checksum", type ? type : "sha256");
		return -1;
	}
	Id tid = solv_chksum_str2type(type ? type : "sha256");
	if (tid == 0) {
		free(want);
		rb_error(err, "unsupported checksum type %s", type ? type : "(null)");
		return -1;
	}
	Chksum *chk = solv_chksum_create(tid);
	if (!chk) {
		free(want);
		rb_error(err, "cannot create %s checksum", type);
		return -1;
	}
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		solv_chksum_free(chk, NULL);
		free(want);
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
			free(want);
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
	int rc = 0;
	if (!sum || (size_t)len != want_len ||
	    memcmp(sum, want, want_len) != 0) {
		rb_error(err, "%s checksum mismatch for %s", type ? type : "sha256", path);
		rc = -1;
	}
	free(want);
	solv_chksum_free(chk, NULL);
	return rc;
}
