#define _GNU_SOURCE
#include <rb/ns.h>
#include <rb/pm.h>

#include <string.h>

/* ------------------------------------------------------------------ */
/* dnf / dnf5 driver                                                  */
/* ------------------------------------------------------------------ */
static int run_target_argv(const struct pm_context *ctx, struct strvec *args,
			   char **err)
{
	sv_terminate(args);
	int rc = ns_run(ctx->root, args->v, err);
	sv_free(args);
	return rc;
}

static int dnf_install_local(const struct pm_context *ctx,
			     const struct strvec *rpms, int gpg_disabled,
			     char **err)
{
	struct strvec args;
	sv_init(&args);
	sv_push(&args, ctx->pm_path);
	sv_push(&args, "--disablerepo=*");
	sv_push(&args, "-y");
	sv_push(&args, "--setopt=install_weak_deps=False");
	if (gpg_disabled) {
		sv_push(&args, "--nogpgcheck");
		sv_push(&args, "--setopt=gpgcheck=False");
		sv_push(&args, "--setopt=localpkg_gpgcheck=False");
	} else {
		sv_push(&args, "--setopt=localpkg_gpgcheck=True");
	}
	sv_push(&args, "install");
	for (size_t i = 0; i < rpms->n; i++)
		sv_push(&args, rpms->v[i]);
	return run_target_argv(ctx, &args, err);
}

/* ------------------------------------------------------------------ */
/* zypper driver                                                      */
/* ------------------------------------------------------------------ */
static int zypper_install_local(const struct pm_context *ctx,
				const struct strvec *rpms, int gpg_disabled,
				char **err)
{
	struct strvec args;
	sv_init(&args);
	sv_push(&args, ctx->pm_path);
	sv_push(&args, "--non-interactive");
	/*
	 * Point zypper at empty repository/service directories so the target's
	 * own repo configuration is not read. --disable-repositories cannot be
	 * used here because it also disables the temporary local-RPM cache
	 * zypper needs to resolve dependencies between the staged RPMs.
	 */
	sv_push(&args, "--reposd-dir");
	sv_push(&args, "/var/cache/rpmbootstrap/repos.d");
	sv_push(&args, "--servicesd-dir");
	sv_push(&args, "/var/cache/rpmbootstrap/services.d");
	sv_push(&args, "--no-refresh");
	sv_push(&args, "--no-remote");
	if (gpg_disabled)
		sv_push(&args, "--no-gpg-checks");
	sv_push(&args, "install");
	sv_push(&args, "--no-recommends");
	for (size_t i = 0; i < rpms->n; i++)
		sv_push(&args, rpms->v[i]);
	return run_target_argv(ctx, &args, err);
}

/* ------------------------------------------------------------------ */
/* driver table                                                       */
/* ------------------------------------------------------------------ */
#define DNF_DRIVER(NAME) \
	{ \
		.name = NAME, \
		.binary = NAME, \
		.install_local = dnf_install_local, \
	}

static const struct pm_driver pm_dnf5 = DNF_DRIVER("dnf5");
static const struct pm_driver pm_dnf = DNF_DRIVER("dnf");

static const struct pm_driver pm_zypper = {
	.name = "zypper",
	.binary = "zypper",
	.install_local = zypper_install_local,
};

static const struct pm_driver *const pm_drivers[] = {
	&pm_dnf5,
	&pm_dnf,
	&pm_zypper,
	NULL
};

const struct pm_driver *pm_driver_for(const char *name)
{
	if (!name || !*name)
		return NULL;
	for (size_t i = 0; pm_drivers[i]; i++)
		if (strcmp(pm_drivers[i]->name, name) == 0)
			return pm_drivers[i];
	return NULL;
}
