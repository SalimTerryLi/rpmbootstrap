#define _GNU_SOURCE
#include <rb/rb.h>

#include <errno.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* mount option handling                                              */
/* ------------------------------------------------------------------ */
static int do_mount(const struct mount_spec *m, const char *target)
{
	unsigned long flags = 0;
	int bind = 0, ro = 0;
	char data[256];
	data[0] = 0;
	for (size_t i = 0; i < m->options.n; i++) {
		const char *o = m->options.v[i];
		if (strcmp(o, "ro") == 0) { flags |= MS_RDONLY; ro = 1; }
		else if (strcmp(o, "rw") == 0) flags &= ~MS_RDONLY;
		else if (strcmp(o, "nosuid") == 0) flags |= MS_NOSUID;
		else if (strcmp(o, "suid") == 0) flags &= ~MS_NOSUID;
		else if (strcmp(o, "nodev") == 0) flags |= MS_NODEV;
		else if (strcmp(o, "dev") == 0) flags &= ~MS_NODEV;
		else if (strcmp(o, "noexec") == 0) flags |= MS_NOEXEC;
		else if (strcmp(o, "exec") == 0) flags &= ~MS_NOEXEC;
		else if (strcmp(o, "remount") == 0) flags |= MS_REMOUNT;
		else if (strcmp(o, "bind") == 0) bind = 1;
		else if (strcmp(o, "rbind") == 0 || strcmp(o, "rec") == 0) { bind = 1; flags |= MS_REC; }
		else if (strcmp(o, "private") == 0 || strcmp(o, "rprivate") == 0 ||
			 strcmp(o, "shared") == 0 || strcmp(o, "rshared") == 0 ||
			 strcmp(o, "slave") == 0 || strcmp(o, "rslave") == 0)
			; /* propagation handled globally */
		else if (*o) {
			if (data[0])
				strncat(data, ",", sizeof data - strlen(data) - 1);
			strncat(data, o, sizeof data - strlen(data) - 1);
		}
	}
	const char *type = m->type ? m->type : "";
	if (strcmp(type, "bind") == 0) {
		bind = 1;
		type = "";
	}
	if (bind)
		flags |= MS_BIND;
	int rc = mount(m->source ? m->source : "", target, type, flags, data);
	if (rc != 0)
		return rc;
	if (bind && ro)
		rc = mount("", target, "", MS_REMOUNT | MS_BIND | MS_RDONLY, "");
	return rc;
}

/* ------------------------------------------------------------------ */
/* host bind-mount fallback for restricted (rootless) user namespaces */
/* ------------------------------------------------------------------ */
/*
 * sysfs and devtmpfs cannot be mounted in a non-initial user namespace: the
 * kernel rejects them with EPERM even when CAP_SYS_ADMIN is present (rootless
 * Docker/Podman run containers in such a namespace).  The host-provided /sys
 * and /dev are already mounted there, so binding them into the target gives
 * the same runtime view without creating a new sysfs/devtmpfs superblock.
 */
static int bind_fallback(const struct mount_spec *m, const char *target)
{
	if (!m->type)
		return -1;
	if (strcmp(m->type, "sysfs") == 0) {
		if (mount("/sys", target, "", MS_BIND, "") != 0)
			return -1;
		if (mount("", target, "",
			  MS_REMOUNT | MS_BIND | MS_RDONLY |
			  MS_NOSUID | MS_NODEV | MS_NOEXEC, "") != 0) {
			umount2(target, MNT_DETACH);
			return -1;
		}
		return 0;
	}
	if (strcmp(m->type, "devtmpfs") == 0)
		return mount("/dev", target, "", MS_BIND, "");
	return -1;
}

/* ------------------------------------------------------------------ */
/* child body                                                         */
/* ------------------------------------------------------------------ */
static void run_command(char *const argv[], int have_ns,
			const struct mount_spec **mounted, size_t nmounted)
{
	if (have_ns) {
		execvp(argv[0], argv);
		fprintf(stderr, "rpmbootstrap: exec %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	pid_t pid = fork();
	if (pid == 0) {
		execvp(argv[0], argv);
		fprintf(stderr, "rpmbootstrap: exec %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	int status = 0;
	if (pid < 0 || waitpid(pid, &status, 0) < 0)
		_exit(1);
	/* Detach the mounts we created in the host namespace. */
	for (size_t i = nmounted; i-- > 0;)
		umount2(mounted[i]->target, MNT_DETACH);
	_exit(WIFEXITED(status) ? WEXITSTATUS(status) : 1);
}

static void child_body(const struct ns_config *cfg, char *const argv[], int capfd)
{
	if (capfd >= 0) {
		dup2(capfd, 1);
		dup2(capfd, 2);
		if (capfd > 2)
			close(capfd);
	}
	int have_ns = (unshare(CLONE_NEWNS) == 0);
	if (have_ns) {
		if (mount("", "/", "", MS_REC | MS_PRIVATE, "") != 0)
			LOGW("namespace: making / private: %s", strerror(errno));
	}
	const struct mount_spec *mounted[64];
	size_t nmounted = 0;
	if (cfg->nmounts > 64)
		LOGW("namespace: too many mounts (%zu); only the first 64 are used", cfg->nmounts);
	for (size_t i = 0; i < cfg->nmounts && i < 64; i++) {
		const struct mount_spec *m = &cfg->mounts[i];
		char *target = path_join(cfg->root, m->target);
		mkdir_p(target, 0755);
		if (do_mount(m, target) != 0) {
			int saved_errno = errno;
			if (bind_fallback(m, target) == 0) {
				LOGW("namespace: %s cannot be mounted here; "
				     "using host bind mount", m->type ? m->type : m->target);
				mounted[nmounted++] = m;
				free(target);
				continue;
			}
			errno = saved_errno;
			if (have_ns) {
				fprintf(stderr, "rpmbootstrap: mount %s on %s: %s\n",
					m->source ? m->source : "", m->target, strerror(errno));
				free(target);
				_exit(1);
			}
			LOGW("namespace: mount %s (fallback): %s", m->target, strerror(errno));
			free(target);
			continue;
		}
		mounted[nmounted++] = m;
		free(target);
	}
	if (chroot(cfg->root) != 0) {
		fprintf(stderr, "rpmbootstrap: chroot %s: %s\n", cfg->root, strerror(errno));
		_exit(1);
	}
	if (chdir("/") != 0)
		_exit(1);
	run_command(argv, have_ns, mounted, nmounted);
	_exit(1);
}

/* ------------------------------------------------------------------ */
/* public API                                                         */
/* ------------------------------------------------------------------ */
int ns_run(const struct ns_config *cfg, char *const argv[], char **err)
{
	if (!cfg->root || !*cfg->root) {
		rb_error(err, "namespace: root is required");
		return 1;
	}
	char cmdbuf[512];
	cmdbuf[0] = 0;
	for (size_t i = 0; argv[i]; i++) {
		if (i) strncat(cmdbuf, " ", sizeof cmdbuf - strlen(cmdbuf) - 1);
		strncat(cmdbuf, argv[i], sizeof cmdbuf - strlen(cmdbuf) - 1);
	}
	LOGI("chroot: %s", cmdbuf);
	pid_t pid = fork();
	if (pid < 0) {
		rb_error(err, "fork: %s", strerror(errno));
		return 1;
	}
	if (pid == 0) {
		child_body(cfg, argv, -1);
		_exit(1);
	}
	int status = 0;
	if (waitpid(pid, &status, 0) < 0) {
		rb_error(err, "waitpid: %s", strerror(errno));
		return 1;
	}
	int rc = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
	if (rc != 0)
		rb_error(err, "command failed (%d): %s", rc, cmdbuf);
	return rc;
}

int ns_output(const struct ns_config *cfg, char *const argv[], char **out, size_t *outlen, char **err)
{
	int pfd[2];
	if (pipe(pfd) != 0) {
		rb_error(err, "pipe: %s", strerror(errno));
		return 1;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(pfd[0]);
		close(pfd[1]);
		rb_error(err, "fork: %s", strerror(errno));
		return 1;
	}
	if (pid == 0) {
		close(pfd[0]);
		child_body(cfg, argv, pfd[1]);
		_exit(1);
	}
	close(pfd[1]);
	size_t cap = 8192, len = 0;
	char *buf = xmalloc(cap);
	for (;;) {
		if (len == cap) {
			cap *= 2;
			buf = xrealloc(buf, cap);
		}
		ssize_t n = read(pfd[0], buf + len, cap - len);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		len += (size_t)n;
	}
	close(pfd[0]);
	int status = 0;
	waitpid(pid, &status, 0);
	buf = xrealloc(buf, len + 1);
	buf[len] = 0;
	*out = buf;
	if (outlen)
		*outlen = len;
	int rc = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
	if (rc != 0)
		rb_error(err, "command failed (%d): %s", rc, argv[0]);
	return rc;
}
