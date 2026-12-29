#define _GNU_SOURCE
#include <rb/options.h>
#include <rb/profile.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static void flush_token(struct strvec *out, struct strbuf *buf, int *have_token)
{
	if (!*have_token)
		return;
	sv_push(out, sb_str(buf));
	sb_clear(buf);
	*have_token = 0;
}

int profile_read(const char *path, struct strvec *out, char **err)
{
	size_t len = 0;
	char *data = read_file(path, &len);
	if (!data) {
		rb_error(err, "cannot read profile file %s", path);
		return -1;
	}
	struct strbuf buf;
	sb_init(&buf);
	int have_token = 0;
	int rc = 0;
	size_t i = 0;
	while (i < len) {
		unsigned char ch = (unsigned char)data[i];
		if (isspace(ch)) {
			flush_token(out, &buf, &have_token);
			i++;
			continue;
		}
		if (ch == '#' && !have_token) {
			while (i < len && data[i] != '\n')
				i++;
			continue;
		}
		if (ch == '\'') {
			have_token = 1;
			i++;
			while (i < len && data[i] != '\'')
				sb_addc(&buf, data[i++]);
			if (i >= len) {
				rb_error(err, "unterminated single quote in %s",
					 path);
				rc = -1;
				break;
			}
			i++;
			continue;
		}
		if (ch == '"') {
			have_token = 1;
			i++;
			while (i < len && data[i] != '"') {
				if (data[i] == '\\') {
					if (i + 1 >= len) {
						rb_error(err,
							 "unterminated double quote in %s",
							 path);
						rc = -1;
						goto out;
					}
					i++;
				}
				sb_addc(&buf, data[i++]);
			}
			if (i >= len) {
				rb_error(err, "unterminated double quote in %s",
					 path);
				rc = -1;
				break;
			}
			i++;
			continue;
		}
		if (ch == '\\') {
			if (i + 1 >= len) {
				rb_error(err, "trailing backslash in %s", path);
				rc = -1;
				break;
			}
			have_token = 1;
			i++;
			sb_addc(&buf, data[i++]);
			continue;
		}
		have_token = 1;
		sb_addc(&buf, (char)ch);
		i++;
	}
	if (rc == 0)
		flush_token(out, &buf, &have_token);
out:
	sb_free(&buf);
	free(data);
	return rc;
}

int profile_expand(struct strvec *dst, int argc, char **argv, char **err)
{
	int end_opts = 0;
	for (int i = 0; i < argc; i++) {
		const char *a = argv[i];
		if (end_opts) {
			sv_push(dst, a);
			continue;
		}
		if (strcmp(a, "--") == 0) {
			end_opts = 1;
			sv_push(dst, a);
			continue;
		}
		const char *path = NULL;
		if (strcmp(a, "--profile") == 0) {
			if (i + 1 >= argc) {
				rb_error(err, "--profile requires a file argument");
				return -1;
			}
			path = argv[++i];
		} else if (strncmp(a, "--profile=", 10) == 0) {
			path = a + 10;
			if (!*path) {
				rb_error(err, "--profile requires a file argument");
				return -1;
			}
		}
		if (path) {
			struct strvec sub;
			sv_init(&sub);
			if (profile_read(path, &sub, err) != 0) {
				sv_free(&sub);
				return -1;
			}
			for (size_t j = 0; j < sub.n; j++) {
				const char *t = sub.v[j];
				if (strcmp(t, "--profile") == 0 ||
				    strncmp(t, "--profile=", 10) == 0) {
					rb_error(err,
						 "nested profiles are not supported in %s",
						 path);
					sv_free(&sub);
					return -1;
				}
			}
			for (size_t j = 0; j < sub.n; j++)
				sv_push(dst, sub.v[j]);
			sv_free(&sub);
			continue;
		}
		sv_push(dst, a);
		if (rb_option_takes_arg(a) && i + 1 < argc)
			sv_push(dst, argv[++i]);
	}
	return 0;
}
