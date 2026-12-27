# rpmbootstrap

Designed by human. ** Completely developed by agents without human code review. **

## Intro

`rpmbootstrap` materializes a minimal RPM runtime — the target's own `rpm`, its
package manager and a shell — directly from a set of explicitly provided
repositories, then hands the root filesystem over to the target's own package
manager, which performs the authoritative installation.

It is **not** a drop-in debootstrap equivalent. `debootstrap` builds a complete
base system from one mirror using its own package-priority rules; `rpmbootstrap`
builds only the *bootstrap runtime* required to run the target package manager
(it follows hard dependencies only by default and uses only the repositories you
supply; `--with-recommends` optionally enables weak dependencies for the
bootstrap closure and `--include` installs).
Producing a usable base or final system is a separate, target-side step (see
[Relationship to debootstrap](#relationship-to-debootstrap)).

It is written in C and built on the official libraries:

| Concern | Library | Linked |
| --- | --- | --- |
| RPM-MD metadata parsing and dependency solving | **libsolv** / **libsolvext** | static (built from source) |
| Package reading, signature verification, payload extraction | **librpm** / **librpmio** | static (built from source) |
| OpenPGP parsing and signature verification | **libpgpr** (in-tree into `librpmio`) | static (built from source) |
| Repository/package download and `repomd.xml` | **librepo** | static (built from source) |

Design choice of statically linking those things hopes reduce host-side deps,
as it is already known to cause trouble, by using host binaries or default
configurations.

## Stages

1. **Stage 0** (host): fetch repository metadata, resolve a bootstrap runtime,
   download and verify the RPMs. `--early-repo` is used **only** here;
   `--gpg-key` is used here for host verification and later for target Stage 2
   verification. With `--with-recommends` (unless `--bootstrap-only`), the
   weak-dependency closure is also resolved, downloaded and verified here.
2. **Stage 1** (host): extract the bootstrap payloads into the target root and
   stage the verified RPM files inside it — the bootstrap set, plus the
   weak-dependency set when `--with-recommends` is enabled (staging is skipped by
   `--bootstrap-only`).
3. **Stage 2** (target): the target's own `rpm` imports the supplied
   `--gpg-key` files; the target's own `dnf` then installs *exactly* all staged
   RPM files in one transaction with all repositories disabled — offline, so the
   resolved versions are pinned and no release value is needed, and the install
   is recorded in the dnf history (with a fall back to `rpm` if the target has
   no dnf). This single transaction covers the bootstrap set and, when
   requested, its weak-dependency closure. If no `--gpg-key` was supplied,
   Stage 2 skips GPG signature verification.
4. **Stage 3** (target, optional): the target's own `dnf` installs the extra
   `--include` packages from its repository configuration over verified TLS
   (using the target's own CA bundle). The release package is now registered, so
   dnf determines `releasever` itself. Weak dependencies of `--include` packages
   follow `--with-recommends`: enabled with it, disabled without it.

After Stage 2, package-signing keys referenced by enabled target repository
configurations are imported into the target rpmdb (local `file://` keys
directly, remote URLs fetched and imported via a temporary file). This happens
even when `--include` is empty, so the target is ready for later package
operations without importing unused keys from key packages. Repository metadata
keys for `repo_gpgcheck` remain managed separately by target `dnf`.

**Stages 0+1+2 together are the bootstrap.** They run entirely against the
repositories passed with `--early-repo` (the explicitly provided bootstrap
repositories) and follow **hard dependencies only** — `Recommends` (weak
dependencies) are never installed by default. This is a deliberate, critical
design choice: it makes the bootstrap minimal, deterministic and independent of
whatever repository configuration the target will use later. The result is only
the runtime needed to execute the target's own package manager, not a base
system.

`--with-recommends` is opt-in and adds the weak-dependency closure of exactly
the resolved bootstrap packages to the installed root. Those packages remain
part of the offline Stage 2 transaction and use the same early repositories.

Stage 3 is the only part that uses the target's own repository configuration,
and it is skipped when `--include` is empty.

## Distro-unaware bootstrap

No distribution name or release is required. The bootstrap runtime is
found by **capability** — the file paths of the tools that must exist:

```
/usr/bin/rpm  /usr/bin/dnf5  /usr/bin/dnf  /bin/sh  /usr/bin/sh
```

libsolv maps each to whichever package provides it; capabilities absent from
the repositories are skipped. Everything else is pulled by `Requires`.

```console
$ build/rpmbootstrap \
      --early-repo https://dl.fedoraproject.org/pub/fedora/linux/releases/44/Everything/x86_64/os \
      --gpg-key /etc/pki/rpm-gpg/RPM-GPG-KEY-fedora-44-primary \
      --early-include fedora-gpg-keys,fedora-repos,fedora-release,ca-certificates \
      /var/lib/rootfs/rootfs
```

- **`--early-repo URL`** — repository base URL (repeatable). Used for **Stage 0
  only**.
- **`--gpg-key URL|PATH`** — trusted signing key for bootstrap packages
  (repeatable). Used for Stage 0 host verification and imported into the target
  rpmdb for Stage 2 verification; the temporary in-target key file is removed.
  If none is supplied, both Stage 0 and Stage 2 skip GPG signature verification.
- **`--early-include X`** — add `X` to the *bootstrap* set (Stage 0/1), so it
  is extracted with `rpm` and the package manager and installed locally in
  Stage 2. Entries are exact package names (comma separated), e.g.
  `fedora-gpg-keys,fedora-repos,fedora-release,ca-certificates`. This is how the
  distribution's key/repository packages, repository configuration and release
  files become available to the target. Include the distribution's `ca-certificates` package
  here so the target has a TLS trust store for Stage 3's network access.
- **`--with-recommends`** — with the bootstrap, install the weak dependencies
  (`Recommends`) of the resolved bootstrap packages. The extra closure is
  resolved from the same `--early-repo` repositories, downloaded and verified on
  the host, staged together with the bootstrap RPMs, and installed offline by
  the target's own `dnf`/`rpm` in the same Stage 2 transaction. It also enables
  weak dependencies for the target's Stage 3 `--include` transaction; without
  it, that transaction uses hard dependencies only. It has no execution effect
  with `--bootstrap-only`, which stops before Stage 2.
- **`--include PKG`** — extra packages installed by the target's dnf in
  Stage 3, after the local bootstrap install (weak dependencies enabled only
  with `--with-recommends`).
- **`--file SRC:DEST`** — explicitly copy a host file into the target. This is
  the only way host files enter the root, and only on request (for example a
  repository configuration when `--early-include` is not enough). If `DEST`
  ends in `/`, the source basename is kept.

`--early-repo` is deliberately **not** turned into target configuration:
Stage 3 uses whatever repository configuration the target has, which comes from
packages installed via `--early-include` or from `--file`.

Stage 2 installs all staged RPM files with the target's own `dnf` (all
repositories disabled), so there is no repository access, no release-value
derivation, and the install appears in `dnf history` as the first transaction.
This includes the weak-dependency set when `--with-recommends` is given. If the
target has no dnf, `rpm` is used instead. Stage 3's dnf reads the release from
the now-installed release package.

## Relationship to debootstrap

`rpmbootstrap` addresses the same problem as `debootstrap` — bootstrap a foreign
distribution's root filesystem from a host that may lack its package manager —
but it deliberately solves a narrower problem and behaves differently:

| | debootstrap | rpmbootstrap |
| --- | --- | --- |
| What it installs | a complete base system in one pass | only the runtime needed to run the target package manager (`rpm` + package manager + shell + `--early-include`), plus the optional weak-dependency closure (`--with-recommends`) |
| Dependency policy | the mirror's own priority/required rules | hard dependencies of the capability seeds and `--early-include`; **`Recommends` are excluded** unless `--with-recommends` enables them |
| Repositories | the single mirror being bootstrapped | the explicit `--early-repo` URLs for the bootstrap (Stages 0–2), including optional weak dependencies; the target's own configuration only for the optional `--include` step (Stage 3) |
| End state | the final system is produced by debootstrap | a *seed* that can run the target's own package manager; the final system is whatever that manager (or the user) installs afterwards |

The key consequence: Stages 0+1+2 are a minimal, deterministic **bootstrap
seed**, not a base-system builder. `rpmbootstrap` should therefore not be
treated as producing a debootstrap `--variant=minbase`-equivalent root; a usable
system is built afterwards with the target's own tooling.

## No host files in the target

Nothing from the host is copied into the target except explicit `--file`
entries, the verified RPM files of the bootstrap and weak-dependency sets
(which are staged inside the target, installed by its own package manager, and
then removed), and temporary key files for `--gpg-key` (imported by target
`rpm` and removed immediately). No CA bundle is injected from the host: the
target's own `ca-certificates` package (added with `--early-include`) provides
its TLS trust store, and Stage 3's dnf verifies HTTPS normally. Package
integrity is additionally enforced by GPG: when `--gpg-key` keys are supplied,
the host verifies every bootstrap and weak-dependency RPM in Stage 0, and the
target imports the same keys and verifies the staged files again on the local
install. After Stage 2, package-signing keys referenced by enabled target repo
configurations are imported for later operations. Package checksums are always
verified on the host. The only other temporary host input is `resolv.conf`,
which is removed afterwards.

## Profiles

A profile is **just an argument file**: `--profile FILE` tokenises `FILE` and
splices its words into the command line as if they had been typed. There is no
profile-specific handling, no templating and no built-in profile, so a profile
can express exactly what the current command line can.

```console
$ build/rpmbootstrap --profile profiles/fedora.args /var/lib/rootfs/fedora44
```

`profiles/fedora.args` (Fedora 44),
`profiles/openeuler-24.03-LTS-SP4.args` (openEuler 24.03 LTS SP4) and
`profiles/openruyi-rva23.args` (openRuyi stable rva23, riscv64) are shipped
supplements. Arguments are whitespace-separated; single quotes, double quotes,
backslash escapes and `#` comments are supported, and profiles may nest. See
[`profiles/README.md`](profiles/README.md).

## Options

```
--profile FILE
--early-repo URL (repeatable)                                    Stage 0
--gpg-key URL|PATH (repeatable)                                  bootstrap key
--arch ARCH / --early-include X / --include PKG / --exclude PKG
--with-recommends
--file SRC:DEST
--bootstrap-only
--print-bootstrap-packages / --print-repositories
--verbose / --debug / --version / --help
```

Downloaded metadata and packages live in a cache directory. Its location
defaults to `$RPMBOOTSTRAP_CACHE`, else `$XDG_CACHE_HOME/rpmbootstrap`, else
`$HOME/.cache/rpmbootstrap`. There is no resume state: rerunning the command
starts again from Stage 0 while reusing the cached metadata/packages, and no
numeric state file is written.

`--bootstrap-only` stops after Stage 1 raw extraction and skips Stage 2 and
Stage 3. The resulting root is intentionally **not runnable**: it has the
extracted bootstrap payloads but no authoritative rpmdb, staged RPMs, target
weak dependencies or `--include` packages. `--with-recommends` does not change
this mode because no install stage runs.

A full bootstrap, including Stage 1 raw extraction, requires effective root
privileges (run as root or via `sudo`); print modes can run unprivileged.

Cross-architecture targets need no special mode: when `--arch` differs from the
host, the target's binaries are executed through `binfmt_misc` (for example
`qemu-user-static`) just like native ones.

## Entering a bootstrapped target

To enter the target with the same mounts and chroot used by Stage 3 (needs
root):

```bash
ROOT=/tmp/rpmbootstrap

sudo env ROOT="$ROOT" unshare --mount --propagation private --fork \
  bash -eux -c '
mount --make-rprivate /

mkdir -p "$ROOT/proc" "$ROOT/sys" "$ROOT/dev" "$ROOT/dev/pts" "$ROOT/run"

mount -t proc    proc     "$ROOT/proc"    -o nosuid,noexec,nodev
mount -t sysfs   sysfs    "$ROOT/sys"     -o nosuid,noexec,nodev
mount -t devtmpfs devtmpfs "$ROOT/dev"    -o mode=0755,nosuid
mount -t devpts  devpts   "$ROOT/dev/pts" -o nosuid,noexec,gid=5,mode=0620,ptmxmode=0666
mount -t tmpfs   tmpfs    "$ROOT/run"     -o mode=0755,nosuid,nodev

rm -f "$ROOT/etc/resolv.conf"
cp /etc/resolv.conf "$ROOT/etc/resolv.conf"

exec chroot "$ROOT" /bin/sh -i
'
```

The `bash -c` form keeps stdin attached to your terminal; the final `exec`
replaces the shell with the target shell. Use the same block with the final
line replaced by:

```sh
chroot "$ROOT" /usr/bin/dnf5 -y install <package>
```

for a non-interactive install (a here-document would also work there). The
private mount namespace is discarded on exit. The copied `/etc/resolv.conf`
persists in the rootfs, so remove it if you want to keep the target clean:

```bash
sudo rm -f /tmp/rpmbootstrap/etc/resolv.conf
```

In a restricted rootless container where `sysfs`/`devtmpfs` mounts fail, use
the bind-mount fallback:

```bash
mount --bind /sys "$ROOT/sys"
mount -o remount,bind,ro,nosuid,nodev,noexec "$ROOT/sys"
mount --bind /dev "$ROOT/dev"
```

Cross-architecture targets (for example riscv64 on x86_64) rely on
`binfmt_misc`/`qemu-user`; they execute inside the chroot the same way they did
during the bootstrap.

## Building

CMake builds the RPM libraries from source and links them statically into the
executable (`cmake/ExternalDeps.cmake`); the external libraries are only
consumed from their build trees. Installation installs the executable and the
shipped argument-file profiles. Only `librpm` and `librpmio` are built; the
`rpm` binary, tools, rpmbuild, plugins, bindings and rpmdb backends are
disabled.

```console
$ make                       # cmake -S . -B build && cmake --build build
$ make test                  # ctest
```

Compile-time choices and feature flags:

```
-DRPMB_CRYPTO=openssl      # openssl (default) | none
-DRPMB_WITH_ZLIB=OFF       # disable zlib/gzip (rpm still requires zlib)
-DRPMB_WITH_BZIP2=OFF      # disable bzip2 payload/metadata compression
-DRPMB_WITH_LZMA=OFF       # disable xz/lzma payload/metadata compression
-DRPMB_WITH_ZSTD=OFF       # disable zstd payload/metadata compression
-DRPMB_BUILD_TESTS=OFF     # do not build the unit tests
```

**`RPMB_CRYPTO`**: `openssl` (default) keeps OpenPGP (in-tree libpgpr) and uses
OpenSSL for digests; `none` disables OpenPGP and serves rpm digests from
libsolv's bundled hashes (host-side signature verification is then unavailable —
only package digests are checked on the host; the target's rpm/dnf still
verifies). OpenSSL/libcrypto and libxml2 are always required by librepo anyway,
so there are no expat/libgcrypt alternatives; libsolv always uses libxml2.

Disabling a compression removes it from both librpm (payloads) and libsolv
(repository metadata), so packages/metadata using it can no longer be read.
`RPMB_DEPS_SRC_DIR=<dir>` points the source build at pre-downloaded tarballs
(offline builds).

### Preparing external sources for packaging

All external sources are pinned in `cmake/ExternalDeps.cmake` and can be
prepared before the build starts. Place these files in a directory and pass it
as `RPMB_DEPS_SRC_DIR`; the build then uses them instead of downloading:

```text
libsolv-0.7.32.tar.gz   https://github.com/openSUSE/libsolv/archive/refs/tags/0.7.32.tar.gz
rpm-6.0.2.tar.gz        https://github.com/rpm-software-management/rpm/archive/refs/tags/rpm-6.0.2-release.tar.gz
libpgpr-1.3.tar.gz      https://github.com/rpm-software-management/libpgpr/archive/refs/tags/1.3.tar.gz
librepo-1.21.2.tar.gz   https://github.com/rpm-software-management/librepo/archive/refs/tags/1.21.2.tar.gz
```

For example, from an RPM spec:

```spec
%build
cmake -S . -B build -DRPMB_DEPS_SRC_DIR=%{_sourcedir}
cmake --build build -j%{?_smp_mflags}
```

The directory only needs to be prepared before the CMake build step; CMake
configuration itself does not fetch anything. When `RPMB_DEPS_SRC_DIR` is
specified, all four archives must already exist there and **no remote fallback
is attempted**. Without `RPMB_DEPS_SRC_DIR`, a complete `deps-src` directory
next to the source tree or next to the build tree is used automatically when
present. Otherwise the archives are downloaded into `<build>/src` and kept
there, so later builds run offline. `make build DEPS_SRC=<dir>` (or exporting
`RPMB_DEPS_SRC_DIR`) passes the directory through; cached archives may use
either the canonical names above or the names derived from the download URL
(for example `0.7.32.tar.gz`).

Build dependencies (Debian names):

```
cmake g++ pkg-config
libglib2.0-dev libxml2-dev libcurl4-openssl-dev libgpgme-dev   # librepo deps
liblua5.4-dev libpopt-dev libssl-dev
zlib1g-dev libbz2-dev liblzma-dev libzstd-dev
```

External libraries (glib/gio, libcurl, libxml2, libcrypto, gpgme, zlib, zstd,
xz, bzip2, popt, Lua, OpenSSL) remain normal dynamic dependencies. The RPM
libraries (`librpm`/`librpmio`, the in-tree `libpgpr` OpenPGP backend),
`libsolv`/`libsolvext` and **librepo** are linked statically.

## Documentation

- [`docs/architecture.md`](docs/architecture.md)
- [`docs/trust-model.md`](docs/trust-model.md)
- [`docs/testing.md`](docs/testing.md)
- [`profiles/README.md`](profiles/README.md)

## License

See [`LICENSE`](LICENSE).
