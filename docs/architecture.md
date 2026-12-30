# Architecture

`rpmbootstrap` is written in C and builds directly on the official RPM
ecosystem libraries. It implements only the bootstrap orchestration; all RPM
semantics are delegated:

- **libsolv / libsolvext** parse RPM-MD metadata and solve dependencies.
- **librpm / librpmio** read packages, extract payloads and verify digests and
  OpenPGP signatures (via the in-tree **libpgpr** backend).
- **librepo** downloads repository metadata and packages and parses
  `repomd.xml`.

## Scope: Stages 0+1+2 are the bootstrap

The bootstrap proper is **Stage 0** (resolve, download, verify) **+ Stage 1**
(extract and stage) **+ Stage 2** (authoritative local install). Two properties
define it, and both are critical design choices:

- It runs **only** against the repositories passed with `--early-repo` (the
  explicitly provided bootstrap repositories). The target's own repository
  configuration is never consulted or read by rpmbootstrap.
- It follows **hard dependencies only** (`SOLVER_FLAG_IGNORE_RECOMMENDED`):
  weak dependencies (`Recommends` and `Supplements`, resolved by libsolv) are
  never installed by default, matching the default `install_weak_deps=False`
  policy of the target transactions. This keeps the bootstrap minimal,
  deterministic, and independent of whatever repository configuration the
  target will use later. With `--with-recommends`, the weak-dependency closure
  of the resolved bootstrap packages is added to the same offline Stage 2
  transaction, still resolved from the same early repositories.

The output of Stages 0+1+2 is therefore a minimal **seed** that can execute the
target's own package manager — not a base system. Building a usable final
system is delegated to the target's package manager after bootstrap, the
optional `--with-recommends` closure installed in Stage 2, or later
configuration by the user. This departs from debootstrap, which builds a
complete base system from a single mirror using its own priority rules; see the
README section "Relationship to debootstrap".

## Build and dependency model

CMake manages the build (`CMakeLists.txt`, `cmake/ExternalDeps.cmake`). The
RPM-project libraries are compiled from source into **static archives** and
linked into the executable, so the runtime host does not need
`librpm`/`libsolv`/`librepo`:

- `librepo` (also from `rpm-software-management`) is built as a static archive
  (`librepo-static`); its external dependencies (glib/gio, libcurl, libxml2,
  libcrypto, gpgme) remain dynamic.
- `libsolv` + `libsolvext` are built with only the required features
  (`ENABLE_RPMMD`, `ENABLE_COMPS`, `ENABLE_COMPLEX_DEPS` and the
  zlib/lzma/bzip2/zstd compressors).
- RPM is built with **only** the `librpm` and `librpmio` targets; the
  `rpm` binary, tools, rpmbuild, plugins, bindings and rpmdb backends are
  disabled. A patch script relaxes the build-only requirements of the
  components that are not built (libmagic, scdoc, libarchive, docs, tools).
- OpenPGP parsing and verification use **libpgpr**
  (`rpm-software-management/libpgpr`), a C library dropped into
  `rpmio/rpmpgp_legacy/` and built in-tree as rpm's legacy OpenPGP backend
  (`-DWITH_SEQUOIA=OFF -DWITH_LEGACY_OPENPGP=ON`). This avoids the Rust
  `rpm-sequoia` dependency and is statically linked into `librpmio`.

The build targets the **latest RPM series (6.x)** and produces a single
executable. A single executable is sufficient for both RPM 4 and RPM 6
targets: the on-disk package format is version independent and `librpm` is
backward compatible, and the series that performs the authoritative install is
the target's own, invoked in Stage 2.

No user-facing package format option exists: packages are accepted exactly as
`librpm` verifies them.

`-DRPMB_CRYPTO` chooses the crypto backend of the RPM stack: `openssl`
(default) or `none`. `none` removes crypto from the RPM stack (rpm's digest
layer is backed by libsolv's bundled hashes, OpenPGP is the dummy backend, and
host-side signature verification is skipped — the target still verifies);
librepo always requires libcrypto, so OpenSSL remains linked either way, which
is why there is no libgcrypt alternative. For the same reason libsolv always
uses libxml2 (librepo requires it), so there is no expat alternative.

The compression formats are selected per format (`-DRPMB_WITH_ZLIB`,
`-DRPMB_WITH_BZIP2`, `-DRPMB_WITH_LZMA`, `-DRPMB_WITH_ZSTD`, all on by
default); disabling one removes it from both librpm (payloads) and libsolv
(repository metadata).

External libraries (glib/gio, libcurl, libxml2, libcrypto, gpgme,
zlib, zstd, xz, bzip2, popt, Lua) remain normal
dynamic dependencies. The RPM-project libraries (`librpm`/`librpmio` +
in-tree `libpgpr`, `libsolv`/`libsolvext`, `librepo`) are linked statically;
only the executable and the shipped profiles are installed.

## Bootstrap seed and host-file policy

The bootstrap seed is a list of **capabilities**, not package names: the file
paths `/usr/bin/rpm`, `/bin/sh`, and `/usr/bin/sh`, plus executable path
candidates for the selected package manager. libsolv resolves each to its
providing package through file provides; missing capabilities and package-manager
path candidates are skipped, so a single seed works across distributions and
only `Requires` determine the rest of the runtime closure. `--early-include`
adds further early-stage entries; entries are package names or other provide
capabilities (for example a distribution's `*-gpg-keys`, `*-repos` and
`*-release` packages), resolved through repository provides like the capability
seeds, and a missing entry is an error.

`--package-manager NAME` is required and selects a driver from the table in
`src/pm.c`: currently `dnf5`, `dnf`, and `zypper`. Each driver declares the
executable basename it actually runs. rpmbootstrap searches the common target
prefixes `/usr/bin`, `/usr/sbin`, `/bin`, and `/sbin` for that executable,
adds the candidates to the bootstrap seed so repository file provides pick the
real location, and after Stage 1 resolves the actual executable path inside the
target for Stage 2. A driver also supplies the Stage 2 local-install command.
New package managers are added by implementing a
`struct pm_driver` and registering it in that table.

**`--early-repo` is a Stage-0 input.** It is used to fetch the bootstrap
packages and is never written into the target's repository configuration.
The URL is used as-is.
**`--gpg-key` is the bootstrap trust key**: it is used for host-side
verification in Stage 0 and the same key files are imported into the target
rpmdb before Stage 2 (via a temporary in-target file removed after import). If
none is supplied, both host-side GPG and target Stage 2 GPG verification are
disabled (there is no `--no-gpg-check` flag; package checksums and digests are
still verified). Target repository configuration comes from packages installed
with `--early-include` (the distribution's `*-repos`, `*-release`, `*-gpg-keys`)
or from files copied with `--file SRC:[UID:[GID:]]DEST`; it is managed by the target's own
package manager and never read by rpmbootstrap. GPG keys shipped by installed
packages (for example `*-gpg-keys` or `*-repos`) and repository
`gpgkey=` entries are not imported automatically; the target's own
`rpm`/package-manager tooling must import them before using those repositories.

The target root filesystem must contain **no host-side files**. Nothing from
the host is copied into it except explicit `--file` entries (regular files
copied atomically, preserving the source permission bits and timestamps, with
optional numeric owner override), the verified bootstrap RPMs (staged,
installed and then removed), and temporary `--gpg-key` files (imported and
removed immediately): no CA bundle, no persistent host key files, no generated
repository configuration. Host-side RPM
configuration is not consulted either: `rpmReadConfigFiles()` is never called,
so the host's `rpmrc`, macro files and user macros cannot influence package
parsing, verification or extraction. The target's TLS trust store comes from
its own `ca-certificates` package, added with `--early-include`, for later
package-manager use. Package integrity is additionally enforced by GPG: when
`--gpg-key` keys are supplied, the host verifies every bootstrap and
weak-dependency package in Stage 0, and the target's own package manager
verifies the staged files again on the local install with the same keys.
rpmbootstrap does not inject the host's `/etc/resolv.conf`; a target that needs
DNS resolution later can receive one explicitly with `--file`. Failed runs leave
their intermediate state in place for inspection.

## Stages

### Stage 0 — resolve and download

`--print-bootstrap-packages` prints only the essential hard-dependency bootstrap
closure; it neither resolves nor prints the optional weak-dependency set even
when `--with-recommends` is given.

1. Splice any `--profile` argument files into the command line and parse it.
2. Use the required `--arch` RPM target architecture name as-is (no aliases or
   canonicalization).
3. For each repository, `librepo` downloads `repodata/repomd.xml`, parses it
   (`lr_yum_repomd_parse_file`) and downloads the primary metadata plus the
   filelists metadata when available (filelists are needed to resolve
   dependencies on file paths). Recorded checksums are verified with libsolv's
   checksum routines.
4. `libsolv` builds a pool from the metadata
   (`repo_add_rpmmd`, `pool_addfileprovides`, `pool_createwhatprovides`) and
   solves the bootstrap seed closure (`solver_solve`). The resulting
   transaction (`transaction_installedresult`) yields the exact NEVRA,
   location, checksum and size of every package.

   Only **hard** dependencies are followed (`SOLVER_FLAG_IGNORE_RECOMMENDED`);
   weak dependencies (`Recommends` and `Supplements`) are not installed,
   matching the default `install_weak_deps=False` policy of the target
   transactions. The closure is therefore exactly the capability seeds plus
   their transitive `Requires`.

   A seed entry that is a file path (for example `/usr/bin/rpm`) is resolved
   through the repositories' file lists. Because `pool_addfileprovides()` only
   learns the provider of a path that some package *depends* on, the seed
   paths are registered as dependencies of a throwaway solvable first, so a
   capability resolves even when no package references that exact path.
5. When `--with-recommends` is enabled and the run is neither
   `--bootstrap-only` nor `--print-bootstrap-packages`, a second solve installs
   the exact resolved bootstrap packages by solvable id, with libsolv's
   weak-dependency pass enabled (`Recommends` and `Supplements`). Everything
   added relative to the bootstrap list is the weak-dependency set (including
   the hard closure of those packages). `--bootstrap-only` stops before this
   and `--print-bootstrap-packages` prints only the essential closure; neither
   has a weak set.
6. Each bootstrap package, plus any weak-dependency packages when applicable,
   is downloaded by `librepo` and verified: repository checksum plus, with
   `librpm`, the package digest and OpenPGP signature.

The result is the `bootstrap_set`: only enough packages to make the target's
own DNF/RPM stack executable. The optional weak-dependency set is kept separate
during Stage 1 extraction (it is never raw-extracted into the bootstrap
runtime), but it is staged with the bootstrap RPMs and installed in the same
Stage 2 transaction.

### Stage 1 — extract the bootstrap runtime

Stage 1 requires effective root privileges. The print mode exits before this
check.

`src/rpmops.c` opens each RPM with `rpmReadPackageFile` (which verifies
digests and signatures), attaches the payload decompressor
(`Fdopen(fd, "r.zstd" | "r.xz" | "r.gzip" | "r.bzip2")`) and iterates the cpio
archive with `rpmfiNewArchiveReader` / `rpmfiArchiveReadToFile`. It does not
create an RPM database or run scriptlets or triggers.

Extraction is constrained to the target root. `clean_rel()` collapses `.`,
`//` and `..` and strips any leading slash, so a payload path can never contain
`..`. `secure_resolve()` then resolves each remaining component under the root,
following symlinks (so `/lib64 -> usr/lib64` works), including relative link
targets that contain `..`, and re-checks that the result stays inside the root;
the final path is unlinked before a file, symlink or hardlink is created.

Before any payload is written, the symlinks recorded in the packages' file
lists are materialised (shallowest first). This ensures that a directory
symlink such as `/lib64 -> usr/lib64` exists before files below it are
extracted, so those files are written to their real location instead of
creating a conflicting directory.

The verified RPM files are copied into the target under
`/var/cache/rpmbootstrap/rpms/`
preserving their original repository filenames, so the authoritative install needs no
repository access. When `--with-recommends` is
set (and the run is neither `--bootstrap-only` nor
`--print-bootstrap-packages`), the separately resolved weak-dependency RPMs
are staged alongside the bootstrap RPMs in the same directory without being
extracted; Stage 2 installs the complete set in one transaction.

With `--bootstrap-only`, the run stops after Stage 1 extraction. No RPMs are
staged, no rpmdb is created and no install stage runs; the resulting root is
intentionally not runnable.

### Stage 2 — authoritative local installation

`src/ns.c` forks a child that creates a private mount namespace
(`unshare(CLONE_NEWNS)`), makes the mount tree private, mounts `/proc`,
`/sys`, `/dev`, `/dev/pts` and `/run` inside the target, then runs the command
in a chrooted grandchild. If the mount namespace cannot be created it warns
that it is falling back to the host mount namespace; target mounts are still
explicitly detached after the command exits. If the new namespace cannot be
made private, the command fails. All target mounts are explicitly detached
after the command exits, including when the command or mount setup fails;
unmount failures make the command fail rather than relying on kernel namespace
teardown. In a non-initial user
namespace where the kernel refuses new `sysfs`/`devtmpfs` mounts, those targets
are bind-mounted from the host's `/sys` and `/dev`. A mount failure is fatal in
a private namespace; in the host-namespace fallback it is logged as a warning
and the command continues without that mount.

Execution is architecture-agnostic: a target of a different ISA is run exactly
like a native one, relying on `binfmt_misc` (for example `qemu-user-static`) to
execute the target binaries. Before the health check, rpmbootstrap runs the
target's `ldconfig` when present so libraries installed in non-default
`ld.so.conf.d` paths resolve before the first target command.

The authoritative sequence is:

```text
rpmdb --initdb                              # the target's own rpm creates its database
rpm --import <bootstrap keys>               # --gpg-key keys, if supplied
<pm> install <staged rpms>                  # Stage 2: bootstrap + optional weak RPMs, offline
```

Stage 2 installs all the exact RPM files that were resolved, downloaded and
verified in Stage 0, using the selected target package manager with repositories
disabled (`dnf5`/`dnf`: `--disablerepo='*'`; `zypper`:
`--reposd-dir /var/cache/rpmbootstrap/repos.d --servicesd-dir
/var/cache/rpmbootstrap/services.d --no-refresh --no-remote --no-recommends`,
pointing at nonexistent/empty directories so no target repositories or
services are loaded while the temporary local-RPM cache still works). Because there is no
repository access, the resolved versions are pinned and no release value is
needed; the target package manager performs and records the authoritative
transaction. The staged files are removed once the install succeeds, so the
user only ever sees the completed root. If no `--gpg-key` was supplied, Stage 2
skips target GPG verification. Keys shipped in installed packages or listed in
target repository configuration are left untouched and not imported.

When `--with-recommends` is enabled, Stage 0 performed the second solve on the
exact resolved bootstrap packages with `SOLVER_FLAG_IGNORE_RECOMMENDED` cleared.
The packages added relative to the bootstrap set form the weak-dependency
closure (including hard dependencies of the recommended packages). Each was
downloaded and verified on the host from the same `--early-repo` repositories
and staged alongside the bootstrap RPMs without being raw-extracted. Stage 2
installs both sets together in one transaction with weak dependencies disabled,
because the closure is already complete.

## Invariants

1. The host RPM implementation is not used for solving, parsing or extracting;
   those come from libsolv/librpm.
2. Stage 1 extraction never means "installed".
3. The target RPM implementation creates the authoritative rpmdb.
4. The target DNF/RPM stack performs the authoritative transaction.
5. Every extracted bootstrap package is verified before use.
6. The bootstrap and final-system package sets are distinct and user-controlled.
7. All extraction is constrained to the target root.
8. Temporary bootstrap configuration and staged RPMs are removed after
   installation.
9. The final root filesystem is understandable through its target package
   manager.
10. The authoritative bootstrap install uses exactly the resolved RPM versions
    (no re-resolution, no release derivation).
11. The bootstrap (Stages 0–2), including optional weak dependencies, uses only
    the repositories explicitly provided with `--early-repo`; the target's own
    repository configuration is never read by rpmbootstrap.
12. Hard dependencies only by default; weak dependencies (`Recommends` and
    `Supplements`) are installed only when `--with-recommends` explicitly
    enables them for the staged bootstrap closure in Stage 2.

## No persisted run state

There is no resume state. A normal invocation runs Stage 0, Stage 1 and Stage 2;
`--bootstrap-only` stops after Stage 1.
Repository metadata is always fetched again; the content-addressed package
cache is reused after checksum verification, and no progress marker is written.
The target directory must be new or empty; a non-empty target is rejected before
any target files are written. Staged RPMs are removed only after a successful
Stage 2 install; failed runs leave the intermediate state in place for
inspection, and a fresh run uses a new empty target.
