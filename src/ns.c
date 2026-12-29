#define _GNU_SOURCE
#include <rb/ns.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int wait_child(pid_t pid, char **err);

/* ------------------------------------------------------------------ */
/* fixed target mounts                                                */
/* ------------------------------------------------------------------ */
struct fixed_mount {
	const char *source;
	const char *target;
	const char *type;
	unsigned long flags;
	const char *data;
};

static const struct fixed_mount fixed_mounts[] = {
	{ "proc", "/proc", "proc",
	  MS_NOSUID | MS_NOEXEC | MS_NODEV, "" },
	{ "sysfs", "/sys", "sysfs",
	  MS_NOSUID | MS_NOEXEC | MS_NODEV, "" },
	{ "devtmpfs", "/dev", "devtmpfs",
	  MS_NOSUID, "mode=0755" },
	{ "devpts", "/dev/pts", "devpts",
	  MS_NOSUID | MS_NOEXEC,
	  "gid=5,mode=0620,ptmxmode=0666" },
	{ "tmpfs", "/run", "tmpfs",
	  MS_NOSUID | MS_NODEV, "mode=0755" },
};

/*
 * In a non-initial user namespace the kernel refuses new sysfs/devtmpfs
 * mounts.  Bind the host's existing mounts into the target instead so that
 * restricted rootless containers can still run the target command.
 */
static int bind_fallback(const struct fixed_mount *m, const char *target)
{
	if (strcmp(m->type, "sysfs") == 0) {
		if (mount("/sys", target, "", MS_BIND, "") != 0)
			return -1;
		if (mount("", target, "",
			  MS_REMOUNT | MS_BIND | MS_RDONLY |
			  MS_NOSUID | MS_NODEV | MS_NOEXEC, "") != 0) {
			int saved_errno = errno;
			LOGW("namespace: cannot remount sysfs bind %s read-only: %s",
			     target, strerror(saved_errno));
			if (umount2(target, MNT_DETACH) != 0)
				LOGW("namespace: cannot detach failed sysfs bind %s: %s",
				     target, strerror(errno));
			return -1;
		}
		return 0;
	}
	if (strcmp(m->type, "devtmpfs") == 0)
		return mount("/dev", target, "", MS_BIND, "");
	return -1;
}

static int detach_mounts(char *const targets[], size_t n)
{
	int rc = 0;
	for (size_t i = n; i-- > 0;) {
		if (umount2(targets[i], MNT_DETACH) != 0) {
			LOGE("namespace: cannot detach mount %s: %s",
			     targets[i], strerror(errno));
			rc = -1;
		}
		free(targets[i]);
	}
	return rc;
}

static int run_command(const char *root, char *const argv[])
{
	pid_t pid = fork();
	if (pid < 0) {
		fprintf(stderr, "rpmbootstrap: fork: %s\n", strerror(errno));
		return 1;
	}
	if (pid == 0) {
		if (chroot(root) != 0) {
			fprintf(stderr, "rpmbootstrap: chroot %s: %s\n",
				root, strerror(errno));
			_exit(1);
		}
		if (chdir("/") != 0) {
			fprintf(stderr, "rpmbootstrap: chdir /: %s\n",
				strerror(errno));
			_exit(1);
		}
		execvp(argv[0], argv);
		fprintf(stderr, "rpmbootstrap: exec %s: %s\n", argv[0],
			strerror(errno));
		_exit(127);
	}
	return wait_child(pid, NULL);
}

/* ------------------------------------------------------------------ */
/* child body                                                         */
/* ------------------------------------------------------------------ */
static void redirect_fd(int fd, int target)
{
	if (fd < 0)
		return;
	if (dup2(fd, target) < 0) {
		fprintf(stderr, "rpmbootstrap: dup2: %s\n", strerror(errno));
		_exit(1);
	}
	if (fd > 2)
		close(fd);
}

#define NMOUNTS (sizeof(fixed_mounts) / sizeof(fixed_mounts[0]))

static void child_body(const char *root, char *const argv[],
		       int outfd, int errfd)
{
	int have_ns = (unshare(CLONE_NEWNS) == 0);
	if (!have_ns)
		LOGW("namespace: unshare mount namespace: %s; falling back to "
		     "host namespace (target mounts will still be detached "
		     "explicitly)", strerror(errno));
	redirect_fd(outfd, 1);
	redirect_fd(errfd, 2);
	if (have_ns &&
	    mount("", "/", "", MS_REC | MS_PRIVATE, "") != 0) {
		fprintf(stderr, "rpmbootstrap: make mounts private: %s\n",
			strerror(errno));
		_exit(1);
	}

	char *mounted[NMOUNTS];
	size_t nmounted = 0;
	int rc = 1;
	for (size_t i = 0; i < NMOUNTS; i++) {
		const struct fixed_mount *m = &fixed_mounts[i];
		char *target = NULL;
		char *err = NULL;
		if (rb_secure_resolve(root, m->target, &target, &err) != 0) {
			fprintf(stderr, "rpmbootstrap: resolve mount %s: %s\n",
				m->target, err ? err : "?");
			free(err);
			rc = 1;
			goto out;
		}
		mkdir_p(target, 0755);
		if (mount(m->source, target, m->type, m->flags, m->data) != 0) {
			int saved_errno = errno;
			if (bind_fallback(m, target) == 0) {
				LOGW("namespace: %s cannot be mounted here; "
				     "using host bind mount",
				     m->type ? m->type : m->target);
				mounted[nmounted++] = target;
				continue;
			}
			errno = saved_errno;
			if (have_ns) {
				fprintf(stderr,
					"rpmbootstrap: mount %s on %s: %s\n",
					m->source, m->target, strerror(errno));
				free(target);
				rc = 1;
				goto out;
			}
			LOGW("namespace: mount %s (fallback): %s", m->target,
			     strerror(errno));
			free(target);
			continue;
		}
		mounted[nmounted++] = target;
	}
	rc = run_command(root, argv);
out:
	if (detach_mounts(mounted, nmounted) != 0 && rc == 0)
		rc = 1;
	_exit(rc);
}

static pid_t spawn_child(const char *root, char *const argv[],
			 int outfd, int errfd, int closefd1, int closefd2,
			 char **err)
{
	pid_t pid = fork();
	if (pid < 0) {
		rb_error(err, "fork: %s", strerror(errno));
		return -1;
	}
	if (pid == 0) {
		if (closefd1 >= 0)
			close(closefd1);
		if (closefd2 >= 0)
			close(closefd2);
		child_body(root, argv, outfd, errfd);
		_exit(1);
	}
	return pid;
}

/* ------------------------------------------------------------------ */
/* public API                                                         */
/* ------------------------------------------------------------------ */
static int wait_child(pid_t pid, char **err)
{
	int status = 0;
	for (;;) {
		if (waitpid(pid, &status, 0) == pid)
			break;
		if (errno == EINTR)
			continue;
		rb_error(err, "waitpid: %s", strerror(errno));
		return 1;
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status)) {
		rb_error(err, "command terminated by signal %d",
			 WTERMSIG(status));
		return 128 + WTERMSIG(status);
	}
	rb_error(err, "command did not exit normally");
	return 1;
}

int ns_run(const char *root, char *const argv[], char **err)
{
	if (!root || !*root) {
		rb_error(err, "namespace: root is required");
		return 1;
	}
	struct strbuf cmd;
	sb_init(&cmd);
	for (size_t i = 0; argv[i]; i++) {
		if (i)
			sb_addc(&cmd, ' ');
		sb_append(&cmd, argv[i], strlen(argv[i]));
	}
	LOGI("chroot: %s", sb_str(&cmd));
	pid_t pid = spawn_child(root, argv, -1, -1, -1, -1, err);
	if (pid < 0) {
		sb_free(&cmd);
		return 1;
	}
	char *werr = NULL;
	int rc = wait_child(pid, &werr);
	if (rc != 0) {
		if (werr)
			rb_error(err, "%s: %s", werr, sb_str(&cmd));
		else
			rb_error(err, "command failed (%d): %s", rc, sb_str(&cmd));
	}
	sb_free(&cmd);
	free(werr);
	return rc;
}

static void capture_finish(struct strbuf *sb, char **out)
{
	if (out)
		*out = sb_take(sb);
	else
		sb_free(sb);
}

static char *first_line_dup(const char *s)
{
	while (*s == '\n' || *s == '\r')
		s++;
	const char *end = strchr(s, '\n');
	if (!end)
		end = s + strlen(s);
	while (end > s && (end[-1] == '\r' || end[-1] == ' ' ||
			   end[-1] == '\t'))
		end--;
	return xstrndup(s, (size_t)(end - s));
}

int ns_output(const char *root, char *const argv[], char **out,
	      char **errout, char **err)
{
	int out_pipe[2], err_pipe[2];
	if (pipe(out_pipe) != 0) {
		rb_error(err, "pipe: %s", strerror(errno));
		return 1;
	}
	if (pipe(err_pipe) != 0) {
		close(out_pipe[0]);
		close(out_pipe[1]);
		rb_error(err, "pipe: %s", strerror(errno));
		return 1;
	}
	pid_t pid = spawn_child(root, argv, out_pipe[1], err_pipe[1],
				out_pipe[0], err_pipe[0], err);
	if (pid < 0) {
		close(out_pipe[0]);
		close(out_pipe[1]);
		close(err_pipe[0]);
		close(err_pipe[1]);
		return 1;
	}
	close(out_pipe[1]);
	close(err_pipe[1]);

	struct strbuf outbuf, errbuf;
	sb_init(&outbuf);
	sb_init(&errbuf);
	struct pollfd fds[2] = {
		{ .fd = out_pipe[0], .events = POLLIN },
		{ .fd = err_pipe[0], .events = POLLIN },
	};
	int open_fds = 2;
	char buf[8192];
	while (open_fds > 0) {
		int prc = poll(fds, 2, -1);
		if (prc < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		for (size_t i = 0; i < 2; i++) {
			if (fds[i].fd < 0)
				continue;
			if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
				continue;
			ssize_t n = read(fds[i].fd, buf, sizeof buf);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				close(fds[i].fd);
				fds[i].fd = -1;
				open_fds--;
				continue;
			}
			if (n == 0) {
				close(fds[i].fd);
				fds[i].fd = -1;
				open_fds--;
				continue;
			}
			sb_append(i == 0 ? &outbuf : &errbuf, buf,
				  (size_t)n);
		}
	}
	if (fds[0].fd >= 0)
		close(fds[0].fd);
	if (fds[1].fd >= 0)
		close(fds[1].fd);

	char *werr = NULL;
	int rc = wait_child(pid, &werr);
	if (rc != 0 && !werr)
		werr = xasprintf("command failed (%d)", rc);
	capture_finish(&outbuf, out);
	capture_finish(&errbuf, errout);
	if (rc != 0) {
		const char *label = werr ? werr : "command failed";
		if (errout && *errout) {
			char *line = first_line_dup(*errout);
			if (*line)
				rb_error(err, "%s: %s: %s", label, line, argv[0]);
			else
				rb_error(err, "%s: %s", label, argv[0]);
			free(line);
		} else {
			rb_error(err, "%s: %s", label, argv[0]);
		}
	}
	free(werr);
	return rc;
}
