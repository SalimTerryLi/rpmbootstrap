#ifndef RB_UTIL_H
#define RB_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>

/* ------------------------------------------------------------------ */
/* dynamic string vector                                              */
/* ------------------------------------------------------------------ */
struct strvec {
	char **v;
	size_t n, cap;
};

void sv_init(struct strvec *sv);
void sv_push(struct strvec *sv, const char *s);
void sv_push_owned(struct strvec *sv, char *s);
void sv_terminate(struct strvec *sv);
int sv_contains(const struct strvec *sv, const char *s);
void sv_free(struct strvec *sv);

struct strbuf {
	char *v;
	size_t len, cap;
};

void sb_init(struct strbuf *sb);
void sb_clear(struct strbuf *sb);
void sb_append(struct strbuf *sb, const char *s, size_t n);
void sb_addc(struct strbuf *sb, char c);
const char *sb_str(const struct strbuf *sb);
char *sb_take(struct strbuf *sb);
void sb_free(struct strbuf *sb);

/* Target-side scratch directory for transient bootstrap files. */
#define RB_TARGET_SCRATCH_DIR "var/cache/rpmbootstrap"

/* ------------------------------------------------------------------ */
/* memory / strings / files / logging                                 */
/* ------------------------------------------------------------------ */
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xasprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

char *path_join(const char *a, const char *b);
int mkdir_p(const char *path, int mode);
/*
 * Resolve `rel` below `root` while following in-root symlinks and staying
 * inside the root; raw `..` components in `rel` are rejected.
 * rb_prepare_target_path() creates missing parent directories;
 * rb_resolve_target_path() does not.  rb_target_access() resolves the path
 * with the same confinement before touching the host filesystem.
 */
char *rb_clean_rel(const char *name);
/* Advance over the next non-empty path component in *cursor.  Returns 0 once
 * no components remain; start and len describe the component. */
int rb_next_path_component(const char **cursor, const char **start,
			   size_t *len);
/* Append every non-empty path component to out ("." and ".." are kept). */
void rb_path_components(const char *path, struct strvec *out);
/* Number of path separators in path; used for shallow/deep ordering. */
size_t rb_path_depth(const char *path);
int rb_secure_mkdir_p(const char *root, const char *rel, int mode,
		      struct strvec *created, char **err);
int rb_secure_resolve(const char *root, const char *rel, char **out, char **err);
int rb_prepare_target_path(const char *root, const char *rel, char **out,
			   char **err);
int rb_resolve_target_path(const char *root, const char *rel, char **out,
			   char **err);
int rb_target_access(const char *root, const char *rel, int mode);
/* Atomically copy the regular host file src into the target at rel, creating
 * missing parent directories.  An existing regular destination is replaced;
 * directories and other non-regular targets are rejected.  When preserve_attrs
 * is set, the source mode bits and timestamps are preserved.  uid/gid of
 * (uid_t)-1/(gid_t)-1 leave ownership unchanged.  When out_path is non-NULL,
 * it receives the resolved destination path. */
int rb_copy_file_into_target(const char *root, const char *rel,
			     const char *src, mode_t mode,
			     int preserve_attrs, uid_t uid, gid_t gid,
			     char **out_path, char **err);
int write_all(int fd, const void *buf, size_t len);
char *read_file(const char *path, size_t *lenp);

void rb_error(char **err, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

enum rb_loglevel { RB_DEBUG = 0, RB_INFO = 1, RB_WARN = 2, RB_ERROR = 3 };
void rb_log_init(int level);
void rb_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#define LOGD(...) rb_log(RB_DEBUG, __VA_ARGS__)
#define LOGI(...) rb_log(RB_INFO, __VA_ARGS__)
#define LOGW(...) rb_log(RB_WARN, __VA_ARGS__)
#define LOGE(...) rb_log(RB_ERROR, __VA_ARGS__)

/* Verify the checksum of `path` against a hex digest using libsolv. */
int verify_checksum(const char *path, const char *type, const char *hex, char **err);
/* True for a non-empty even-length string of hex digits. */
int hex_string_valid(const char *hex);
/* Convert a hex string to bytes; returns malloced buffer or NULL. */
unsigned char *hex2bin(const char *hex, size_t *lenp);

#endif /* RB_UTIL_H */
