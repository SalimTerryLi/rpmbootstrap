# rpmbootstrap

## Disclaimer

Designed by human.

** Completely developed by agents without human code review. **

## Intro

`rpmbootstrap` materializes a minimal RPM runtime — the target's own `rpm`, its
package manager and a shell — directly from a set of explicitly provided
repositories, then hands the root filesystem over to the target's own package
manager, which performs the authoritative installation.

It is **not** a drop-in debootstrap equivalent. `debootstrap` builds a complete
base system from one mirror using its own package-priority rules; `rpmbootstrap`
builds only the *bootstrap runtime* required to run the target package manager.

Producing a usable base or final system is a separate, target-side step, isolated
from any host side tools includes this one.

It is written in C and built on the official libraries:

| Concern | Library | Linked |
| --- | --- | --- |
| RPM-MD metadata parsing and dependency solving | **libsolv** / **libsolvext** | static (built from source) |
| Package reading, signature verification, payload extraction | **librpm** / **librpmio** | static (built from source) |
| OpenPGP parsing and signature verification | **libpgpr** (in-tree into `librpmio`) | static (built from source) |
| Repository/package download and `repomd.xml` | **librepo** | static (built from source) |

Design choice of statically linking those things hopes reduce host-side deps,
as it is already known to cause trouble, by using host binaries or default
configurations for rootfs builds.

## Stages

1. **Stage 0** (host): fetch repository metadata, resolve a bootstrap runtime,
   download and verify the RPMs. `--early-repo` is used **only** here;
   `--gpg-key` is used here for host verification and later for target Stage 2
   verification. With `--with-recommends` the weak-dependency closure is also
   resolved, downloaded and verified here.
2. **Stage 1** (host): extract the bootstrap payloads into the target root.
   If `--bootstrap-only` is not specified, also stage the verified RPM files
   inside it — the bootstrap set, plus the weak-dependency set when
   `--with-recommends` is enabled. Then continue the next stage.
3. **Stage 2** (target): the target's own `rpm` imports the supplied
   `--gpg-key` files; the selected target package manager then installs 
   *exactly* all staged RPM files in one offline transaction with repositories
   disabled. If no `--gpg-key` was supplied, Stage 2 skips GPG signature
   verification. The whole stage is skipped with `--bootstrap-only`.

**Stages 0+1+2 together are the bootstrap.** They run entirely against the
repositories passed with `--early-repo` (the explicitly provided bootstrap
repositories) and produce a working rootfs.

With `--bootstrap-only` the generated rootfs will leave rpmdb uninitialized,
if that is desired. But the file state and attribute will possibly be wrong
as well. Useful for some scenario.

No packages are installed from the target's own repository configuration, and
this tool does not read it.

## Example Bootstrap

No distribution name or release is backed into code. The bootstrap runtime is
found by **capability** — the file paths of the tools that must exist. The
package manager is selected by name; its driver supplies the actual executable
name, which is searched under the common target prefixes `/usr/bin`,
`/usr/sbin`, `/bin`, and `/sbin`:

```
/usr/bin/rpm  <--package-manager NAME>  /bin/sh  /usr/bin/sh
```

libsolv maps each capability to whichever package provides it; capabilities
absent from the repositories are skipped. Everything else is pulled by `Requires`.

A full bootstrap, including Stage 1 raw extraction, requires effective root
privileges (run as root or via `sudo`); the print mode can run unprivileged.

```console
$ sudo build/rpmbootstrap \
      --early-repo https://dl.fedoraproject.org/pub/fedora/linux/releases/44/Everything/x86_64/os \
      --package-manager dnf5 \
      --arch x86_64 \
      --gpg-key /etc/pki/rpm-gpg/RPM-GPG-KEY-fedora-44-primary \
      --early-include fedora-gpg-keys,fedora-repos,fedora-release,ca-certificates \
      /var/lib/rootfs/rootfs
```

- **`--early-repo URL`** — repository base URL (repeatable). Used for **Stage 0
  only**. Not saved into target rootfs.
- **`--package-manager NAME`** — required package manager driver name.
  Currently `dnf5`, `dnf`, and `zypper` are supported.
- **`--arch ARCH`** — required RPM target architecture name (for example
  `x86_64`, `aarch64`, or `riscv64`), passed through as-is.
- **`--gpg-key URL|PATH`** — trusted ASCII-armored signing key file for
  bootstrap packages (repeatable; a file may contain multiple public keys).
  Used for Stage 0 host verification and imported into the target rpmdb for
  Stage 2 verification. If none is supplied, both Stage 0 and Stage 2 skip GPG
  signature verification. In a `-DRPMB_CRYPTO=none` build, only host side check
  is skipped, not affecting the check performed by target package manager.
- **`--early-include X`** — add `X` to the *bootstrap* set (Stage 0/1), so it
  is extracted with `rpm` and the package manager and installed locally in
  Stage 2. Entries are package names or other provide capabilities (comma
  separated), e.g.
  the distribution's key, repository and release packages (the example command
  above shows concrete names) plus `ca-certificates`; each entry is resolved
  through repository provides like the capability seeds, and an entry not
  provided by any repository is an error. This is how the distribution's
  key/repository packages, repository configuration and release files become
  available to the target. Including the distribution's
  `ca-certificates` package here gives the resulting target a TLS trust store
  for later package-manager use.
- **`--with-recommends`** — with the bootstrap, install the weak dependencies
  (`Recommends` and `Supplements`, resolved by libsolv) of the resolved
  bootstrap packages. It has no effect with `--bootstrap-only`, which stops 
  before Stage 2, or with `--print-bootstrap-packages`, which prints only the
  essential bootstrap closure.
- **`--file SRC:[UID:[GID:]]DEST`** — explicitly copy one regular host file
  into the target after RPM extraction. `DEST` is an exact target file path
  confined to the target root; missing parent directories are created and a
  trailing `/` is rejected. An existing regular target is replaced atomically;
  an existing directory or other non-regular target is rejected. The source is
  validated as a regular file before the target is modified. The destination
  keeps the source file's permission bits and timestamps. If numeric `UID`
  and optionally `GID` are given, they set the destination owner; an omitted
  `GID` leaves the group unchanged.

GPG keys supplied by `--gpg-key` will be imported into target rootfs to let its
package manager verify the authoritive installation. But the keys listed in
target repo files are not automatically imported, and should be done outside
this tool.

Cross-architecture targets need no special mode: the target's binaries are
executed through `binfmt_misc` (for example `qemu-user-static`) just like native
ones.

## Profiles

A profile is **just an argument file**: `--profile FILE` tokenises `FILE` and
splices its words into the command line as if they had been typed. There is no
profile-specific handling, no templating and no built-in profile, so a profile
can express exactly what the current command line can.

```console
$ build/rpmbootstrap --profile profiles/fedora-44-x86_64.args /var/lib/rootfs/fedora44
```

Shipped profiles are supplements under `profiles/`.

Arguments are whitespace-separated; single quotes, double quotes, backslash
escapes and `#` comments are supported.

Profiles may not contain `--profile` and are not expanded recursively. See
[`profiles/README.md`](profiles/README.md).

## Foreign File Exceptions

Most files in the completed rootfs come from installed RPM payloads. The
following files or directories are created or copied during bootstrapping
outside package payloads:

- **`--file SRC:[UID:[GID:]]DEST`** — explicit host files copied in Stage 1.
  They are not cleaned and persist in the final rootfs.
- **`/var/cache/rpmbootstrap/rpms/*.rpm`** — verified RPMs staged for Stage 2.
  Not created by `--bootstrap-only`; removed immediately after the target local
  install succeeds; left behind if the install or run fails.
- **`/var/cache/rpmbootstrap/.tmp-key-*`** — temporary copies of `--gpg-key`
  files used for target `rpm --import`. Each is unlinked immediately after the
  import attempt.
- **Mountpoint directories** (`/proc`, `/sys`, `/dev`, `/dev/pts`, `/run`) —
  created in the target if missing so Stage 2 commands can run in a chroot. The
  mounts are detached when the command exits, but the empty directories remain
  in the rootfs.
- **Target-generated state** — the target `rpmdb`, package-manager state and
  cache trees (for example `/var/lib/dnf`, `/var/cache/dnf`, `/var/lib/zypp`),
  and files produced by target tools such as `ldconfig` (for example
  `/etc/ld.so.cache`) are created or updated by the target itself.

Stage 1 extracts payloads directly, so files or packages that the target
package manager skips in Stage 2 (for example due to `nodocs` configuration)
can remain in the rootfs.

Staged RPMs are removed after a successful Stage 2 install. Failed runs and
`--bootstrap-only` intentionally leave intermediate bootstrap files in the
target for inspection.

## Host Side File Cache

Downloaded metadata and packages live in a cache directory. Its location
defaults to `${RPMBOOTSTRAP_CACHE}`, else `$XDG_CACHE_HOME/rpmbootstrap`, else
`$HOME/.cache/rpmbootstrap`, else `/var/cache/rpmbootstrap`.

Repository metadata is always fetched again on each run; only downloaded 
packages are content-addressed and reused when their checksum still matches.

## Entering a bootstrapped target

To enter the target with the same mounts and chroot used by the target stages
(needs root):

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

Note `/etc/resolv.conf` may already exists as a symlink to something, depends
on distribution. So take care when writting to that.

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
only package digests are checked on the host; the target's rpm/package manager
still verifies). Because host-side OpenPGP parsing is unavailable in that build,
ASCII-armored key-file validation is also skipped on the host and left to the
target rpm. OpenSSL/libcrypto and libxml2 are always required by librepo anyway,
so there are no expat/libgcrypt alternatives; libsolv always uses libxml2.

Disabling BZIP2, LZMA or ZSTD removes it from both librpm (payloads) and libsolv
(repository metadata), so packages/metadata using it can no longer be read.
`RPMB_WITH_ZLIB=OFF` disables gzip metadata support in libsolv; librpm still
requires and links zlib.
`RPMB_DEPS_SRC_DIR=<dir>` points the source build at pre-downloaded tarballs
(offline builds).

### Preparing external sources for packaging

All external sources are pinned in `cmake/ExternalDeps.cmake` and can be
prepared before the build starts. Place these files in a directory and pass it
as `RPMB_DEPS_SRC_DIR`; the build then uses them instead of downloading.

The exact download URLs are recorded in `cmake/ExternalDeps.cmake`.

For example, from an RPM spec:

```spec
%build
cmake -S . -B build -DRPMB_DEPS_SRC_DIR=%{_sourcedir}
cmake --build build -j%{?_smp_mflags}
```

The directory only needs to be prepared before the CMake build step; CMake
configuration itself does not fetch anything. When `RPMB_DEPS_SRC_DIR` is
specified, all four archives must already exist there and **no remote fallback
is attempted**. Without `RPMB_DEPS_SRC_DIR`, the archives are downloaded into
`<build>/src` and kept there, so later builds run offline. `make build DEPS_SRC=<dir>` (or exporting
`RPMB_DEPS_SRC_DIR`) passes the directory through; cached archives may use
either the canonical names or the names derived from the download URL (for
example `0.7.42.tar.gz`).

Build dependencies (distribution package names):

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
