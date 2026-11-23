#define _GNU_SOURCE
#include <rb/rb.h>

#include <ctype.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	OPT_EARLY_REPO = 1000,
	OPT_EARLY_GPG_KEY,
	OPT_ARCH,
	OPT_EARLY_INCLUDE,
	OPT_FILE,
	OPT_INCLUDE,
	OPT_EXCLUDE,
	OPT_BOOTSTRAP_ONLY,
	OPT_WITH_RECOMMENDS,
	OPT_PRINT_PACKAGES,
	OPT_PRINT_BOOTSTRAP,
	OPT_PRINT_SYSTEM,
	OPT_PRINT_REPOS,
	OPT_VERBOSE,
	OPT_DEBUG,
	OPT_VERSION,
	OPT_HELP,
};

static void usage(FILE *f)
{
	fprintf(f,
"rpmbootstrap - bootstrap an RPM-based root filesystem from any Linux host\n"
"\n"
"Usage:\n"
"  rpmbootstrap --early-repo URL [--early-repo URL ...] \\\n"
"                   [--early-gpg-key URL|PATH] [options] ROOTFS\n"
"\n"
"The bootstrap runtime (rpm + the package manager + a shell) is discovered\n"
"from the repositories by file capability; no package names are required.\n"
"Extra packages are installed by the target's own dnf.\n"
"\n"
"A profile is an argument file: --profile FILE reads further options from\n"
"FILE exactly as if they had been typed on the command line.\n"
"\n"
"Options:\n"
"  --profile FILE             read options from FILE (argument file)\n"
"  --early-repo URL           initial repository URL (repeatable)\n"
"  --early-gpg-key URL|PATH   initial trusted signing key (repeatable),\n"
"                             omit to disable gpg-check\n"
"  --arch ARCH                target architecture (default: host)\n"
"  --early-include X          add X to the bootstrap set (repeatable)\n"
"  --file X:Y                 copy host file X into the target at Y (repeatable)\n"
"  --include PKG              extra package for the final transaction (repeatable)\n"
"  --exclude PKG              never install PKG (repeatable)\n"
"  --bootstrap-only           stop after Stage 1 extraction; root is not runnable\n"
"  --with-recommends          install weak dependencies of the bootstrap set\n"
"  --print-packages           print bootstrap, weak (if enabled) and extra sets\n"
"  --print-bootstrap-packages  print the resolved bootstrap closure\n"
"  --print-system-policy      print the extra (--include) package set\n"
"  --print-repositories       print the loaded repositories\n"
"  --verbose, --debug         enable debug logging\n"
"  --version                  print the version and exit\n"
"  --help                     show this help\n");
}

static void split_push(struct strvec *sv, const char *arg)
{
	char *copy = xstrdup(arg);
	char *save = NULL;
	for (char *t = strtok_r(copy, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
		while (*t == ' ' || *t == '\t')
			t++;
		size_t n = strlen(t);
		while (n && (t[n - 1] == ' ' || t[n - 1] == '\t'))
			t[--n] = 0;
		if (*t)
			sv_push(sv, t);
	}
	free(copy);
}

/* ------------------------------------------------------------------ */
/* profile (argument file) handling                                   */
/*                                                                    */
/* A profile is nothing more than a tokenised argument list.  Its     */
/* tokens are spliced into the command line before option parsing, so */
/* it can express anything the command line can -- there is no        */
/* profile-specific option handling and no built-in profile.          */
/* ------------------------------------------------------------------ */

static void buf_reserve(char **buf, size_t *cap, size_t need)
{
	if (need + 1 > *cap) {
		while (*cap < need + 1)
			*cap = *cap ? *cap * 2 : 64;
		*buf = xrealloc(*buf, *cap);
	}
}

static void buf_add(char **buf, size_t *cap, size_t *len, char c)
{
	buf_reserve(buf, cap, *len + 1);
	(*buf)[(*len)++] = c;
}

static void buf_flush(char **buf, size_t *cap, size_t *len, struct strvec *out)
{
	buf_reserve(buf, cap, *len);
	(*buf)[*len] = 0;
	sv_push(out, *buf);
	*len = 0;
}

/*
 * Tokenise an argument file: whitespace-separated words, with single quotes,
 * double quotes, backslash escapes and `#` line comments.  Each token is
 * appended to `out` exactly as it would appear in argv.
 */
static int arg_file_push(const char *path, struct strvec *out, char **err)
{
	size_t len = 0;
	char *data = read_file(path, &len);
	if (!data) {
		rb_error(err, "cannot read profile file %s", path);
		return -1;
	}
	char *buf = NULL;
	size_t cap = 0, bl = 0;
	size_t i = 0;
	while (i < len) {
		unsigned char ch = (unsigned char)data[i];
		if (isspace(ch)) {
			if (bl)
				buf_flush(&buf, &cap, &bl, out);
			i++;
			continue;
		}
		if (ch == '#' && bl == 0) {
			while (i < len && data[i] != '\n')
				i++;
			continue;
		}
		if (ch == '\'') {
			i++;
			while (i < len && data[i] != '\'')
				buf_add(&buf, &cap, &bl, data[i++]);
			if (i < len)
				i++;
			continue;
		}
		if (ch == '"') {
			i++;
			while (i < len && data[i] != '"') {
				if (data[i] == '\\' && i + 1 < len)
					i++;
				buf_add(&buf, &cap, &bl, data[i++]);
			}
			if (i < len)
				i++;
			continue;
		}
		if (ch == '\\' && i + 1 < len) {
			i++;
			buf_add(&buf, &cap, &bl, data[i++]);
			continue;
		}
		buf_add(&buf, &cap, &bl, (char)ch);
		i++;
	}
	if (bl)
		buf_flush(&buf, &cap, &bl, out);
	free(buf);
	free(data);
	return 0;
}

/*
 * Expand every --profile/--profile=FILE occurrence (recursively) into `dst`.
 */
static int expand_into(struct strvec *dst, int argc, char **argv, int depth, char **err)
{
	if (depth > 32) {
		rb_error(err, "profile nesting too deep (cycle?)");
		return -1;
	}
	for (int i = 0; i < argc; i++) {
		const char *a = argv[i];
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
			if (arg_file_push(path, &sub, err) != 0) {
				sv_free(&sub);
				return -1;
			}
			int rc = expand_into(dst, (int)sub.n, sub.v, depth + 1, err);
			sv_free(&sub);
			if (rc != 0)
				return -1;
			continue;
		}
		sv_push(dst, a);
	}
	return 0;
}

int main(int argc, char **argv)
{
	struct boot_opts o;
	memset(&o, 0, sizeof o);
	sv_init(&o.repos);
	sv_init(&o.early_include);
	sv_init(&o.include);
	sv_init(&o.exclude);
	sv_init(&o.gpg_keys);
	sv_init(&o.files);

	/*
	 * Splice any profile files into the argument list before parsing, so
	 * the rest of the program sees one flat command line.
	 */
	struct strvec args;
	sv_init(&args);
	char *aerr = NULL;
	if (expand_into(&args, argc - 1, argv + 1, 0, &aerr) != 0) {
		fprintf(stderr, "rpmbootstrap: %s\n", aerr ? aerr : "argument error");
		free(aerr);
		sv_free(&args);
		return 2;
	}
	int pargc = (int)args.n + 1;
	char **pargv = xcalloc((size_t)pargc + 1, sizeof *pargv);
	pargv[0] = argv[0];
	for (size_t i = 0; i < args.n; i++)
		pargv[i + 1] = args.v[i];
	pargv[pargc] = NULL;

	static struct option longopts[] = {
		{ "early-repo", required_argument, 0, OPT_EARLY_REPO },
		{ "early-gpg-key", required_argument, 0, OPT_EARLY_GPG_KEY },
		{ "arch", required_argument, 0, OPT_ARCH },
		{ "early-include", required_argument, 0, OPT_EARLY_INCLUDE },
		{ "file", required_argument, 0, OPT_FILE },
		{ "include", required_argument, 0, OPT_INCLUDE },
		{ "exclude", required_argument, 0, OPT_EXCLUDE },
		{ "bootstrap-only", no_argument, 0, OPT_BOOTSTRAP_ONLY },
		{ "with-recommends", no_argument, 0, OPT_WITH_RECOMMENDS },
		{ "print-packages", no_argument, 0, OPT_PRINT_PACKAGES },
		{ "print-bootstrap-packages", no_argument, 0, OPT_PRINT_BOOTSTRAP },
		{ "print-system-policy", no_argument, 0, OPT_PRINT_SYSTEM },
		{ "print-repositories", no_argument, 0, OPT_PRINT_REPOS },
		{ "verbose", no_argument, 0, OPT_VERBOSE },
		{ "debug", no_argument, 0, OPT_DEBUG },
		{ "version", no_argument, 0, OPT_VERSION },
		{ "help", no_argument, 0, OPT_HELP },
		{ 0, 0, 0, 0 },
	};

	optind = 1;
	int c;
	int ret = 0;
	while ((c = getopt_long(pargc, pargv, "", longopts, NULL)) != -1) {
		switch (c) {
		case OPT_EARLY_REPO: sv_push(&o.repos, optarg); break;
		case OPT_EARLY_GPG_KEY: sv_push(&o.gpg_keys, optarg); break;
		case OPT_ARCH: o.arch = optarg; break;
		case OPT_EARLY_INCLUDE: split_push(&o.early_include, optarg); break;
		case OPT_FILE: sv_push(&o.files, optarg); break;
		case OPT_INCLUDE: split_push(&o.include, optarg); break;
		case OPT_EXCLUDE: split_push(&o.exclude, optarg); break;
		case OPT_BOOTSTRAP_ONLY: o.bootstrap_only = 1; break;
		case OPT_WITH_RECOMMENDS: o.with_recommends = 1; break;
		case OPT_PRINT_PACKAGES: o.print_packages = 1; break;
		case OPT_PRINT_BOOTSTRAP: o.print_bootstrap = 1; break;
		case OPT_PRINT_SYSTEM: o.print_system = 1; break;
		case OPT_PRINT_REPOS: o.print_repos = 1; break;
		case OPT_VERBOSE: o.verbose = 1; break;
		case OPT_DEBUG: o.debug = 1; break;
		case OPT_VERSION:
			printf("rpmbootstrap %s\n", RB_VERSION);
			goto finish;
		case OPT_HELP:
			usage(stdout);
			goto finish;
		default:
			usage(stderr);
			ret = 2;
			goto finish;
		}
	}
	if (optind < pargc)
		o.root = pargv[optind++];
	if (optind < pargc) {
		fprintf(stderr, "rpmbootstrap: unexpected extra arguments\n");
		ret = 2;
		goto finish;
	}
	int print_mode = o.print_packages || o.print_bootstrap || o.print_system || o.print_repos;
	if (!o.root && !print_mode) {
		fprintf(stderr, "rpmbootstrap: missing ROOTFS argument\n");
		usage(stderr);
		ret = 2;
		goto finish;
	}
	if (o.repos.n == 0) {
		fprintf(stderr, "rpmbootstrap: at least one --early-repo is required\n");
		ret = 2;
		goto finish;
	}
	rb_log_init((o.debug || o.verbose) ? RB_DEBUG : RB_INFO);
	ret = bootstrap_run(&o) == 0 ? 0 : 1;

finish:
	sv_free(&o.repos);
	sv_free(&o.early_include);
	sv_free(&o.include);
	sv_free(&o.exclude);
	sv_free(&o.gpg_keys);
	sv_free(&o.files);
	sv_free(&args);
	free(pargv);
	return ret;
}
