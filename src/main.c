#define _GNU_SOURCE
#include <rb/bootstrap.h>
#include <rb/options.h>
#include <rb/pm.h>
#include <rb/profile.h>
#include <rb/util.h>
#include <rb/version.h>

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(FILE *f)
{
	fprintf(f,
"rpmbootstrap - bootstrap an RPM-based root filesystem from any Linux host\n"
"\n"
"Usage:\n"
"  rpmbootstrap --early-repo URL [--early-repo URL ...] \\\n"
"                   --package-manager NAME --arch ARCH \\\n"
"                   [--gpg-key URL|PATH] [options] ROOTFS\n"
"\n"
"The bootstrap runtime (rpm + the package manager + a shell) is discovered\n"
"from the repositories by file capability; no package names are required.\n"
"\n"
"A profile is an argument file: --profile FILE reads further options from\n"
"FILE exactly as if they had been typed on the command line.\n"
"\n"
"Options:\n"
"  --profile FILE             read options from FILE (argument file)\n"
"  --early-repo URL           initial repository URL (repeatable)\n"
"  --package-manager NAME     target package manager name\n"
"  --gpg-key URL|PATH         trusted signing key for bootstrap packages\n"
"                             (repeatable); omit to disable GPG checking\n"
"  --arch ARCH                exact RPM target architecture (required)\n"
"  --early-include X          add X to the bootstrap set (repeatable,\n"
"                             comma-separated)\n"
"  --file X:[UID:[GID:]]Y     copy host file X into the target at Y (repeatable)\n"
"  --bootstrap-only           stop after Stage 1 extraction; root is not runnable\n"
"  --with-recommends          include weak dependencies in the bootstrap closure\n"
"                             (ignored with --bootstrap-only and\n"
"                             --print-bootstrap-packages)\n"
"  --print-bootstrap-packages  print the essential resolved bootstrap closure\n"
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

int main(int argc, char **argv)
{
	struct boot_opts o;
	memset(&o, 0, sizeof o);
	sv_init(&o.repos);
	sv_init(&o.early_include);
	sv_init(&o.gpg_keys);
	sv_init(&o.files);

	/*
	 * Splice any profile files into the argument list before parsing, so
	 * the rest of the program sees one flat command line.
	 */
	struct strvec args;
	sv_init(&args);
	char *aerr = NULL;
	if (profile_expand(&args, argc - 1, argv + 1, &aerr) != 0) {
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

	optind = 1;
	int c;
	int ret = 0;
	while ((c = getopt_long(pargc, pargv, "", rb_longopts, NULL)) != -1) {
		switch (c) {
		case OPT_EARLY_REPO: sv_push(&o.repos, optarg); break;
		case OPT_PACKAGE_MANAGER: o.package_manager = optarg; break;
		case OPT_GPG_KEY: sv_push(&o.gpg_keys, optarg); break;
		case OPT_ARCH: o.arch = optarg; break;
		case OPT_EARLY_INCLUDE: split_push(&o.early_include, optarg); break;
		case OPT_FILE: sv_push(&o.files, optarg); break;
		case OPT_BOOTSTRAP_ONLY: o.bootstrap_only = 1; break;
		case OPT_WITH_RECOMMENDS: o.with_recommends = 1; break;
		case OPT_PRINT_BOOTSTRAP: o.print_bootstrap = 1; break;
		case OPT_VERBOSE:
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
	if (o.root && !*o.root) {
		fprintf(stderr, "rpmbootstrap: ROOTFS argument must not be empty\n");
		ret = 2;
		goto finish;
	}
	if (!o.root && !o.print_bootstrap) {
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
	if (!o.package_manager || !*o.package_manager) {
		fprintf(stderr, "rpmbootstrap: --package-manager is required\n");
		ret = 2;
		goto finish;
	}
	if (!o.arch || !*o.arch) {
		fprintf(stderr, "rpmbootstrap: --arch is required\n");
		ret = 2;
		goto finish;
	}
	if (!pm_driver_for(o.package_manager)) {
		fprintf(stderr, "rpmbootstrap: unsupported package manager %s\n",
			o.package_manager);
		ret = 2;
		goto finish;
	}
	rb_log_init(o.debug ? RB_DEBUG : RB_INFO);
	ret = bootstrap_run(&o) == 0 ? 0 : 1;

finish:
	sv_free(&o.repos);
	sv_free(&o.early_include);
	sv_free(&o.gpg_keys);
	sv_free(&o.files);
	sv_free(&args);
	free(pargv);
	return ret;
}
