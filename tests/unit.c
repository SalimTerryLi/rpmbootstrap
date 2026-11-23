/*
 * Unit tests for rpmbootstrap's non-RPM glue. RPM semantics themselves are
 * provided by libsolv/librpm and are exercised by the integration script.
 */
#define _GNU_SOURCE
#include <rb/rb.h>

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

static void test_hex(void)
{
	size_t n = 0;
	unsigned char *b = hex2bin("00ff10", &n);
	CHECK(b && n == 3 && b[0] == 0 && b[1] == 0xff && b[2] == 0x10);
	free(b);
	CHECK(hex2bin("xyz", NULL) == NULL);
}

static void test_checksum(void)
{
	const char *path = "/tmp/rpmbootstrap-test-cksum";
	const char *data = "hello";
	CHECK(write_file(path, data, strlen(data)) == 0);
	const char *sha256 = "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824";
	CHECK(verify_checksum(path, "sha256", sha256, NULL) == 0);
	CHECK(verify_checksum(path, "sha256",
		"0000000000000000000000000000000000000000000000000000000000000000", NULL) != 0);
	unlink(path);
}

static void test_paths(void)
{
	char *p = path_join("/a/b", "c");
	CHECK(strcmp(p, "/a/b/c") == 0);
	free(p);
	p = path_join("/a/", "/c");
	CHECK(strcmp(p, "/a/c") == 0);
	free(p);
}

static void test_config_helpers(void)
{
	CHECK(strcmp(arch_canon("amd64"), "x86_64") == 0);
	CHECK(strcmp(arch_canon("arm64"), "aarch64") == 0);
	CHECK(strcmp(arch_canon("aarch64"), "aarch64") == 0);
	CHECK(arch_canon(NULL) == NULL);
	CHECK(strcmp(arch_basearch("i686"), "i386") == 0);
	CHECK(strcmp(arch_basearch("x86_64"), "x86_64") == 0);
	char *u = tmpl_expand("https://x/{basearch}/{arch}", "x86_64", "x86_64");
	CHECK(strcmp(u, "https://x/x86_64/x86_64") == 0);
	free(u);
}

static void test_manifest(void)
{
	const char *root = "/tmp/rpmbootstrap-test-root";
	const char *meta = "/tmp/rpmbootstrap-test-root/var/lib/rpmbootstrap/bootstrap-metadata";
	struct manifest m;
	manifest_init(&m);
	sv_push(&m.nevras, "bash-5.2-1.x86_64");
	sv_push(&m.repo_ids, "fedora");
	sv_push(&m.checksum_types, "sha256");
	sv_push(&m.checksums, "abc");
	sv_push(&m.locations, "Packages/b/bash.rpm");
	sv_push(&m.files, "/usr/bin/bash");
	char *err = NULL;
	CHECK(manifest_save(root, &m, &err) == 0);
	CHECK(access(meta, F_OK) == 0);
	manifest_free(&m);

	CHECK(manifest_remove(root) == 0);
	CHECK(access(meta, F_OK) != 0);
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
}

static void test_digest_helpers(void)
{
	CHECK(strcmp(rb_digest_algo_name(0), "MD5") == 0);
	CHECK(strcmp(rb_digest_algo_name(2), "SHA1") == 0);
	CHECK(strcmp(rb_digest_algo_name(8), "SHA256") == 0);
	CHECK(strcmp(rb_digest_algo_name(12), "SHA3-256") == 0);
	CHECK(strcmp(rb_digest_algo_name(99), "unknown") == 0);
	CHECK(!rb_digest_is_modern(1));   /* MD5    */
	CHECK(!rb_digest_is_modern(2));   /* SHA1   */
	CHECK(!rb_digest_is_modern(11));  /* SHA224 */
	CHECK(rb_digest_is_modern(8));    /* SHA256 */
	CHECK(rb_digest_is_modern(10));   /* SHA512 */
	CHECK(rb_digest_is_modern(13));   /* SHA3-384 */
}

int main(void)
{
	test_strvec();
	test_hex();
	test_checksum();
	test_paths();
	test_config_helpers();
	test_manifest();
	test_pkg();
	test_digest_helpers();
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
