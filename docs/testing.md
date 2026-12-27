# Testing

## Unit tests

`make test` configures the project with CMake, builds everything (including
the static libsolv/librpm libraries) and runs `tests/unit` through CTest. The
unit tests exercise the non-RPM glue: dynamic string vectors, hex/checksum
handling (via libsolv), path joining, architecture mapping,
manifest writing/removal and NEVRA rendering.

```console
$ make test
$ ctest --test-dir build --output-on-failure
```

RPM semantics are deliberately *not* re-implemented for testing; they are
provided by libsolv/librpm and covered by the integration script below.

## Integration test

`scripts/integration-fedora.sh` performs a real bootstrap and validates the
result with the target's own tools. It requires root and network access.

```console
$ sudo ./scripts/integration-fedora.sh 44 /var/tmp/fedora44
```

## Manual checks

A full run (Stage 0/1/2, plus Stage 3 for `--include`):

```console
$ build/rpmbootstrap --profile profiles/fedora.args /var/tmp/fedora44

$ chroot /var/tmp/fedora44 /usr/bin/rpm -q rpm dnf5 bash ca-certificates
$ chroot /var/tmp/fedora44 /usr/bin/dnf5 --version
$ chroot /var/tmp/fedora44 /bin/sh -c 'echo shell-ok'
```

Include the optional weak-dependency set in the Stage 2 transaction:

```console
$ build/rpmbootstrap --profile profiles/fedora.args --with-recommends /var/tmp/fedora44-weak
$ chroot /var/tmp/fedora44-weak /usr/bin/dnf5 repoquery --installed --qf '%{name}\n'
```

The resolved bootstrap closure can be inspected without installing:

```console
$ build/rpmbootstrap --profile profiles/fedora.args --print-bootstrap-packages
```

Stage 1 extraction only (`--bootstrap-only`); the result is intentionally not a
runnable root:

```console
$ build/rpmbootstrap --early-repo "$REPO" --early-gpg-key "$KEY" \
      --early-include fedora-gpg-keys,fedora-repos,fedora-release,ca-certificates \
      --bootstrap-only /var/tmp/rootfs

$ test -x /var/tmp/rootfs/usr/bin/rpm
$ test ! -e /var/tmp/rootfs/var/cache/rpmbootstrap
```

No rpmdb is initialized, no RPMs are staged and no target transaction runs.
Neither `--include` nor `--with-recommends` causes installation in this mode.

Other checks:

```console
$ build/rpmbootstrap --profile profiles/fedora.args --print-bootstrap-packages
$ build/rpmbootstrap --early-repo "$REPO" --print-repositories
```

The openEuler profile can be used as an alternative end-to-end check:

```console
$ build/rpmbootstrap --profile profiles/openeuler-24.03-LTS-SP4.args /var/tmp/openeuler
$ chroot /var/tmp/openeuler /usr/bin/rpm -q rpm dnf bash ca-certificates
$ chroot /var/tmp/openeuler /usr/bin/dnf --version
```

The openRuyi profile targets riscv64. Stage 0/1 can run on any host, but a full
Stage 2+ run requires `binfmt_misc`/qemu-user support for riscv64:

```console
$ build/rpmbootstrap --profile profiles/openruyi-rva23.args --bootstrap-only /var/tmp/openruyi-stage1
$ build/rpmbootstrap --profile profiles/openruyi-rva23.args /var/tmp/openruyi
$ chroot /var/tmp/openruyi /usr/bin/rpm -q rpm dnf5 bash ca-certificates
```

Both profiles exercise the target's own package manager; neither uses a target
distribution name or release value on the host side.

## Security

The extractor (`src/rpmops.c`) normalises payload paths so they cannot contain
`..` or an absolute prefix, resolves each path component under the target root
while following in-root symlinks, and re-checks that the result stays inside
the root. Malicious payload paths and symlink escapes therefore stay inside
the target root. Package digests and signatures are verified by `librpm`
before extraction.
