/*
 * Unit tests for rpmbootstrap's non-RPM glue. RPM semantics themselves are
 * provided by libsolv/librpm and are exercised by the integration script.
 */
#define _GNU_SOURCE
#include <rb/options.h>
#include <rb/pkg.h>
#include <rb/pm.h>
#include <rb/pm_util.h>
#include <rb/profile.h>
#include <rb/util.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
static int checks;

#define CHECK(cond) do { \
	checks++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)

static int write_test_file(const char *path, const void *data, size_t len)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -1;
	int rc = write_all(fd, data, len);
	if (close(fd) != 0)
		rc = -1;
	return rc;
}

static char *make_tmpdir(const char *name)
{
	char *tmpl = xasprintf("/tmp/rpmbootstrap-test-%s-XXXXXX", name);
	char *dir = mkdtemp(tmpl);
	if (!dir) {
		free(tmpl);
		return NULL;
	}
	return dir;
}

static void test_strvec(void)
{
	struct strvec sv;
	sv_init(&sv);
	sv_push(&sv, "a");
	sv_push(&sv, "b");
	CHECK(sv.n == 2);
	CHECK(sv_contains(&sv, "a"));
	CHECK(!sv_contains(&sv, "c"));
	sv_terminate(&sv);
	CHECK(sv.v[sv.n] == NULL);
	sv_free(&sv);
	CHECK(sv.n == 0);
}

static void test_strbuf(void)
{
	struct strbuf sb;
	sb_init(&sb);
	CHECK(strcmp(sb_str(&sb), "") == 0);
	sb_append(&sb, "ab", 2);
	sb_addc(&sb, 'c');
	CHECK(strcmp(sb_str(&sb), "abc") == 0);
	sb_clear(&sb);
	CHECK(sb.len == 0 && strcmp(sb_str(&sb), "") == 0);
	char *owned = sb_take(&sb);
	CHECK(strcmp(owned, "") == 0);
	free(owned);
	sb_free(&sb);
}

static void test_hex(void)
{
	size_t n = 0;
	unsigned char *b = hex2bin("00ff10", &n);
	CHECK(b && n == 3 && b[0] == 0 && b[1] == 0xff && b[2] == 0x10);
	free(b);
	CHECK(hex2bin("xyz", NULL) == NULL);
	CHECK(hex_string_valid("00ff10"));
	CHECK(!hex_string_valid(""));
	CHECK(!hex_string_valid("0"));
	CHECK(!hex_string_valid("xyz"));
}

static void test_checksum(void)
{
	char *dir = make_tmpdir("cksum");
	CHECK(dir != NULL);
	if (!dir)
		return;
	char *path = path_join(dir, "file");
	const char *data = "hello";
	CHECK(write_test_file(path, data, strlen(data)) == 0);
	const char *sha256 = "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824";
	CHECK(verify_checksum(path, "sha256", sha256, NULL) == 0);
	CHECK(verify_checksum(path, "sha256",
		"0000000000000000000000000000000000000000000000000000000000000000", NULL) != 0);
	CHECK(verify_checksum(path, "sha256", "", NULL) != 0);
	CHECK(verify_checksum(path, "sha256", NULL, NULL) != 0);
	CHECK(verify_checksum(path, "sha256", "xyz", NULL) != 0);
	unlink(path);
	free(path);
	rmdir(dir);
	free(dir);
}

static void test_paths(void)
{
	char *p = path_join("/a/b", "c");
	CHECK(strcmp(p, "/a/b/c") == 0);
	free(p);
	p = path_join("/a/", "/c");
	CHECK(strcmp(p, "/a/c") == 0);
	free(p);

	struct strvec parts;
	sv_init(&parts);
	rb_path_components("/a//b/../c/", &parts);
	CHECK(parts.n == 4);
	if (parts.n == 4) {
		CHECK(strcmp(parts.v[0], "a") == 0);
		CHECK(strcmp(parts.v[1], "b") == 0);
		CHECK(strcmp(parts.v[2], "..") == 0);
		CHECK(strcmp(parts.v[3], "c") == 0);
	}
	sv_free(&parts);
	CHECK(rb_path_depth("/a/b") == 2);
	CHECK(rb_path_depth("a/b") == 1);
	CHECK(rb_path_depth(NULL) == 0);
}

static void test_copy_preserve(void)
{
	char *dir = make_tmpdir("copy");
	CHECK(dir != NULL);
	if (!dir)
		return;
	char *src = path_join(dir, "src");
	CHECK(write_test_file(src, "data", 4) == 0);
	CHECK(chmod(src, 0751) == 0);
	struct timespec times[2] = { { 1000, 0 }, { 2000, 0 } };
	CHECK(utimensat(AT_FDCWD, src, times, 0) == 0);
	struct stat ss, ds;
	CHECK(stat(src, &ss) == 0);

	char *target = path_join(dir, "root");
	char *copied = NULL;
	char *mode_copied = NULL;
	char *err = NULL;
	CHECK(mkdir(target, 0755) == 0);
	CHECK(rb_copy_file_into_target(target, "etc/conf", src, 0644,
				       1, (uid_t)-1, (gid_t)-1,
				       &copied, &err) == 0);
	CHECK(copied != NULL);
	if (copied) {
		CHECK(stat(copied, &ds) == 0);
		CHECK((ds.st_mode & 07777) == 0751);
		CHECK(ds.st_mtim.tv_sec == 2000);
		unlink(copied);
		free(copied);
	}
	CHECK(rb_copy_file_into_target(target, "mode-conf", src, 0600,
				       0, (uid_t)-1, (gid_t)-1,
				       &mode_copied, &err) == 0);
	CHECK(mode_copied != NULL);
	if (mode_copied) {
		CHECK(stat(mode_copied, &ds) == 0);
		CHECK((ds.st_mode & 07777) == 0600);
		unlink(mode_copied);
		free(mode_copied);
	}
	free(err);
	char *etc = path_join(target, "etc");
	rmdir(etc);
	free(etc);
	rmdir(target);
	free(target);

	unlink(src);
	free(src);
	rmdir(dir);
	free(dir);
}

static void test_copy_rules(void)
{
	char *dir = make_tmpdir("copy-rules");
	CHECK(dir != NULL);
	if (!dir)
		return;
	char *root = path_join(dir, "root");
	char *srcdir = path_join(dir, "srcdir");
	char *fifo = path_join(dir, "fifo");
	char *src = path_join(dir, "src");
	char *missing = path_join(dir, "missing");
	char *etc = path_join(root, "etc");
	char *dst = path_join(root, "etc/out");
	char *missing_parent = path_join(root, "new");
	char *fifo_out = path_join(root, "etc/fifo-out");
	char *existing_dir = path_join(root, "existing-dir");
	char *victim = path_join(dir, "victim");
	char *slink = path_join(root, "slink");
	char *dfifo = path_join(root, "dfifo");
	char *err = NULL;
	struct stat st;
	char *data;

	CHECK(mkdir(root, 0755) == 0);
	CHECK(mkdir(srcdir, 0755) == 0);
	CHECK(mkfifo(fifo, 0644) == 0);
	CHECK(write_test_file(src, "new", 3) == 0);

	/* Invalid sources must not create target parent directories. */
	CHECK(rb_copy_file_into_target(root, "new/parent/out", missing, 0644,
				       1, (uid_t)-1, (gid_t)-1,
				       NULL, &err) != 0);
	free(err);
	err = NULL;
	CHECK(access(missing_parent, F_OK) != 0);

	CHECK(mkdir(etc, 0755) == 0);
	CHECK(write_test_file(dst, "keep", 4) == 0);
	/* A directory source is rejected before truncating the destination. */
	CHECK(rb_copy_file_into_target(root, "etc/out", srcdir, 0644, 1,
				       (uid_t)-1, (gid_t)-1, NULL, &err) != 0);
	free(err);
	err = NULL;
	data = read_file(dst, NULL);
	CHECK(data && strcmp(data, "keep") == 0);
	free(data);

	/* A FIFO source is rejected without blocking. */
	CHECK(rb_copy_file_into_target(root, "etc/fifo-out", fifo, 0644, 1,
				       (uid_t)-1, (gid_t)-1, NULL, &err) != 0);
	free(err);
	err = NULL;
	CHECK(access(fifo_out, F_OK) != 0);

	/* Existing directory, symlink and FIFO targets are rejected. */
	CHECK(mkdir(existing_dir, 0755) == 0);
	CHECK(rb_copy_file_into_target(root, "existing-dir", src, 0644, 1,
				       (uid_t)-1, (gid_t)-1, NULL, &err) != 0);
	free(err);
	err = NULL;
	CHECK(lstat(existing_dir, &st) == 0 && S_ISDIR(st.st_mode));

	CHECK(write_test_file(victim, "orig", 4) == 0);
	CHECK(symlink(victim, slink) == 0);
	CHECK(rb_copy_file_into_target(root, "slink", src, 0644, 1,
				       (uid_t)-1, (gid_t)-1, NULL, &err) != 0);
	free(err);
	err = NULL;
	data = read_file(victim, NULL);
	CHECK(data && strcmp(data, "orig") == 0);
	free(data);
	CHECK(lstat(slink, &st) == 0 && S_ISLNK(st.st_mode));

	CHECK(mkfifo(dfifo, 0644) == 0);
	CHECK(rb_copy_file_into_target(root, "dfifo", src, 0644, 1,
				       (uid_t)-1, (gid_t)-1, NULL, &err) != 0);
	free(err);
	err = NULL;
	CHECK(lstat(dfifo, &st) == 0 && S_ISFIFO(st.st_mode));

	/* Existing regular files are replaced atomically with source attrs. */
	CHECK(chmod(src, 0750) == 0);
	struct timespec times[2] = { { 111, 123 }, { 222, 456 } };
	CHECK(utimensat(AT_FDCWD, src, times, 0) == 0);
	if (geteuid() == 0) {
		CHECK(rb_copy_file_into_target(root, "etc/out", src, 0644, 1,
					       1234, 2345, NULL, &err) == 0);
		CHECK(stat(dst, &st) == 0);
		CHECK((st.st_mode & 07777) == 0750);
		CHECK(st.st_uid == 1234 && st.st_gid == 2345);
	} else {
		CHECK(rb_copy_file_into_target(root, "etc/out", src, 0644, 1,
					       (uid_t)-1, (gid_t)-1,
					       NULL, &err) == 0);
		CHECK(stat(dst, &st) == 0);
		CHECK((st.st_mode & 07777) == 0750);
	}
	free(err);
	err = NULL;
	CHECK(stat(dst, &st) == 0);
	CHECK(st.st_mtim.tv_sec == 222 && st.st_mtim.tv_nsec == 456);
	data = read_file(dst, NULL);
	CHECK(data && strcmp(data, "new") == 0);
	free(data);

	unlink(dfifo);
	unlink(slink);
	unlink(victim);
	rmdir(existing_dir);
	unlink(dst);
	rmdir(etc);
	unlink(src);
	unlink(fifo);
	rmdir(srcdir);
	rmdir(root);
	free(dfifo);
	free(slink);
	free(victim);
	free(existing_dir);
	free(fifo_out);
	free(missing_parent);
	free(dst);
	free(etc);
	free(missing);
	free(src);
	free(fifo);
	free(srcdir);
	free(root);
	rmdir(dir);
	free(dir);
}

static void test_target_paths(void)
{
	char *root = make_tmpdir("path");
	CHECK(root != NULL);
	if (!root)
		return;
	char *clean = rb_clean_rel("../../a/./b//");
	CHECK(clean && strcmp(clean, "a/b") == 0);
	free(clean);

	char *out = NULL, *err = NULL;
	CHECK(rb_resolve_target_path(root, "../outside", &out, &err) != 0);
	CHECK(out == NULL);
	free(err);
	err = NULL;
	CHECK(rb_secure_resolve("", "file", &out, &err) != 0);
	CHECK(out == NULL);
	free(err);
	err = NULL;
	CHECK(rb_secure_resolve(root, "../outside", &out, &err) != 0);
	CHECK(out == NULL);
	free(err);
	err = NULL;

	char *uncreated = path_join(root, "should-not-exist");
	CHECK(rb_secure_mkdir_p(root, "should-not-exist/../escape", 0755,
				NULL, &err) != 0);
	CHECK(access(uncreated, F_OK) != 0);
	free(uncreated);
	free(err);
	err = NULL;

	char *sub = path_join(root, "sub");
	char *link = path_join(root, "a");
	CHECK(mkdir(sub, 0755) == 0);
	CHECK(symlink("sub", link) == 0);
	CHECK(rb_resolve_target_path(root, "a/file", &out, &err) == 0);
	char *expect = path_join(root, "sub/file");
	CHECK(out && strcmp(out, expect) == 0);
	free(out);
	free(expect);
	out = NULL;

	char *tmpdir = path_join(root, "tmp");
	char *abslink = path_join(root, "abs");
	CHECK(mkdir(tmpdir, 0755) == 0);
	CHECK(symlink("/tmp", abslink) == 0);
	CHECK(rb_resolve_target_path(root, "abs/file", &out, &err) == 0);
	expect = path_join(root, "tmp/file");
	CHECK(out && strcmp(out, expect) == 0);
	free(out);
	free(expect);
	out = NULL;

	CHECK(rb_prepare_target_path(root, "new/dir/file", &out, &err) == 0);
	expect = path_join(root, "new/dir");
	CHECK(access(expect, F_OK) == 0);
	free(out);
	free(expect);

	char *regular = path_join(root, "regular");
	CHECK(write_test_file(regular, "x", 1) == 0);
	out = NULL;
	CHECK(rb_secure_mkdir_p(root, "regular/sub", 0755, NULL, &err) != 0);
	CHECK(out == NULL);
	free(err);
	err = NULL;
	unlink(regular);
	free(regular);

	char *newdir = path_join(root, "new/dir");
	char *newparent = path_join(root, "new");
	rmdir(newdir);
	rmdir(newparent);
	free(newdir);
	free(newparent);
	unlink(abslink);
	rmdir(tmpdir);
	free(abslink);
	free(tmpdir);
	unlink(link);
	rmdir(sub);
	free(link);
	free(sub);
	rmdir(root);
	free(root);
}

static void test_target_io(void)
{
	char *root = make_tmpdir("io");
	CHECK(root != NULL);
	if (!root)
		return;
	char *etc = path_join(root, "etc");
	char *passwd = path_join(root, "etc/passwd");
	char *link = path_join(root, "escape");
	CHECK(mkdir(etc, 0755) == 0);
	CHECK(write_test_file(passwd, "inside\n", 7) == 0);
	CHECK(symlink("/etc/passwd", link) == 0);
	CHECK(rb_target_access(root, "escape", R_OK) == 0);

	char *esc = path_join(root, "missing-link");
	CHECK(symlink("/does-not-exist", esc) == 0);
	CHECK(rb_target_access(root, "missing-link", F_OK) != 0);

	char *dirlink = path_join(root, "dirlink");
	CHECK(symlink("/tmp", dirlink) == 0);
	char *err = NULL;
	CHECK(rb_secure_mkdir_p(root, "dirlink/newdir", 0755, NULL, &err) == 0);
	free(err);
	char *made = path_join(root, "tmp/newdir");
	struct stat st;
	CHECK(lstat(made, &st) == 0 && S_ISDIR(st.st_mode));
	rmdir(made);
	free(made);
	char *tmpdir = path_join(root, "tmp");
	rmdir(tmpdir);
	free(tmpdir);
	unlink(dirlink);
	free(dirlink);

	unlink(esc);
	free(esc);
	unlink(link);
	unlink(passwd);
	free(link);
	free(passwd);
	rmdir(etc);
	free(etc);
	rmdir(root);
	free(root);
}

static void test_pkg(void)
{
	struct pkg p;
	memset(&p, 0, sizeof p);
	p.name = "bash";
	p.evr = "5.2-1";
	p.arch = "x86_64";
	char *n = pkg_nevra(&p);
	CHECK(strcmp(n, "bash-5.2-1.x86_64") == 0);
	free(n);
	p.location = "Packages/b/bash-5.2-1.x86_64.rpm";
	char *fn = pkg_rpm_filename(&p);
	CHECK(fn && strcmp(fn, "bash-5.2-1.x86_64.rpm") == 0);
	free(fn);
	p.location = "";
	CHECK(pkg_rpm_filename(&p) == NULL);
	p.location = "Packages/";
	CHECK(pkg_rpm_filename(&p) == NULL);
}

static void test_pm_helpers(void)
{
	struct strvec seed;
	sv_init(&seed);
	struct pm_driver pm;
	memset(&pm, 0, sizeof pm);
	pm.binary = "dnf5";
	pm_push_seed_paths(&pm, &seed);
	CHECK(seed.n == 4);
	CHECK(seed.n == 4 && strcmp(seed.v[0], "/usr/bin/dnf5") == 0 &&
	      strcmp(seed.v[1], "/usr/sbin/dnf5") == 0 &&
	      strcmp(seed.v[2], "/bin/dnf5") == 0 &&
	      strcmp(seed.v[3], "/sbin/dnf5") == 0);
	sv_free(&seed);

	char *root = make_tmpdir("pm");
	CHECK(root != NULL);
	if (root) {
		char *usr = path_join(root, "usr");
		char *bin = path_join(root, "usr/bin");
		char *exe = path_join(root, "usr/bin/dnf5");
		CHECK(mkdir(usr, 0755) == 0);
		CHECK(mkdir(bin, 0755) == 0);
		CHECK(write_test_file(exe, "x", 1) == 0);
		CHECK(chmod(exe, 0755) == 0);
		char *resolved = pm_resolve_binary(root, &pm);
		CHECK(resolved && strcmp(resolved, "/usr/bin/dnf5") == 0);
		free(resolved);
		unlink(exe);
		rmdir(bin);
		rmdir(usr);
		free(exe);
		free(bin);
		free(usr);
		rmdir(root);
		free(root);
	}
}

static void test_profile(void)
{
	CHECK(rb_option_takes_arg("--file"));
	CHECK(rb_option_takes_arg("--early-repo"));
	CHECK(!rb_option_takes_arg("--profile"));
	CHECK(!rb_option_takes_arg("--file=x"));
	CHECK(!rb_option_takes_arg("--verbose"));
	CHECK(!rb_option_takes_arg("file"));
	char *dir = make_tmpdir("profile");
	CHECK(dir != NULL);
	if (!dir)
		return;

	char *p = path_join(dir, "p1");
	char *p2 = path_join(dir, "p2");
	char *bad = path_join(dir, "bad");
	char *data = xstrdup(
		"--early-repo \"https://example/a b\"\n"
		"# comment\n"
		"'' '#' e\\ f\n");
	CHECK(write_test_file(p, data, strlen(data)) == 0);
	free(data);
	data = xstrdup("--early-include foo,bar --baz\n");
	CHECK(write_test_file(p2, data, strlen(data)) == 0);
	free(data);
	data = xstrdup("'unterminated\n");
	CHECK(write_test_file(bad, data, strlen(data)) == 0);
	free(data);

	struct strvec out;
	sv_init(&out);
	char *err = NULL;
	CHECK(profile_read(p2, &out, &err) == 0);
	CHECK(out.n == 3);
	CHECK(out.n == 3 && strcmp(out.v[0], "--early-include") == 0 &&
	      strcmp(out.v[1], "foo,bar") == 0 && strcmp(out.v[2], "--baz") == 0);
	sv_free(&out);
	sv_init(&out);
	CHECK(profile_read(bad, &out, &err) != 0);
	CHECK(err != NULL);
	free(err);
	err = NULL;
	sv_free(&out);

	char *argv[] = { "--profile", p, "--file", "--profile",
			 "--", "--profile" };
	sv_init(&out);
	CHECK(profile_expand(&out, 6, argv, &err) == 0);
	CHECK(out.n == 9);
	if (out.n == 9) {
		CHECK(strcmp(out.v[0], "--early-repo") == 0);
		CHECK(strcmp(out.v[1], "https://example/a b") == 0);
		CHECK(strcmp(out.v[2], "") == 0);
		CHECK(strcmp(out.v[3], "#") == 0);
		CHECK(strcmp(out.v[4], "e f") == 0);
		CHECK(strcmp(out.v[5], "--file") == 0);
		CHECK(strcmp(out.v[6], "--profile") == 0);
		CHECK(strcmp(out.v[7], "--") == 0);
		CHECK(strcmp(out.v[8], "--profile") == 0);
	}
	sv_free(&out);
	sv_init(&out);

	char *nested = path_join(dir, "nested");
	data = xasprintf("--profile %s\n", p2);
	CHECK(write_test_file(nested, data, strlen(data)) == 0);
	free(data);
	char *nargv[] = { "--profile", nested };
	CHECK(profile_expand(&out, 2, nargv, &err) != 0);
	CHECK(err != NULL);
	free(err);
	err = NULL;
	sv_free(&out);

	unlink(p);
	unlink(p2);
	unlink(bad);
	unlink(nested);
	free(p);
	free(p2);
	free(bad);
	free(nested);
	rmdir(dir);
	free(dir);
}

int main(void)
{
	test_strvec();
	test_strbuf();
	test_hex();
	test_checksum();
	test_paths();
	test_copy_preserve();
	test_copy_rules();
	test_target_paths();
	test_target_io();
	test_pkg();
	test_profile();
	test_pm_helpers();
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
