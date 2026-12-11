# rpmbootstrap Implementation Guide

This file describes the implementation that exists in this tree. User-facing
behavior belongs in `README.md`; detailed design notes belong in `docs/`.

## Notes for Agent

- Build in `/workspace/workspace`, not in the project source tree. See
  `/workspace/workspace/ENV.md` for environment and network restrictions.
- Install missing build tools with `apt-get` when necessary.
- Keep `README.md`, `docs/`, `AGENTS.md`, CLI help, and code in sync when
  behavior changes.
- Do not describe unimplemented roadmap features as current behavior.

## 1. Purpose and Scope

`rpmbootstrap` creates the minimal RPM runtime needed to execute a target
distribution's own package manager. It does not build a complete base system.

The host may lack `rpm`, `dnf`, `dnf5`, a compatible RPM database backend or a
compatible libsolv/libdnf stack. Therefore the host must not perform RPM
installation semantics.

The tool is distribution-unaware:

- no distribution name or release is required;
- repositories, signing keys and bootstrap extras are supplied explicitly;
- the bootstrap runtime is found by capability paths;
- the final root is built by the target's own RPM/DNF stack.

The implementation is C and links the RPM ecosystem libraries statically:

| Concern | Library |
| --- | --- |
| RPM-MD parsing and dependency solving | libsolv / libsolvext |
| Package reading, verification, payload extraction | librpm / librpmio |
| OpenPGP backend | libpgpr, built into librpmio |
| Repository metadata/package download | librepo |

## 2. Semantic Boundary

Host-side responsibilities:

- repository metadata download and checksum verification;
- RPM-MD parsing;
- dependency solving;
- package download and host-side verification;
- raw payload extraction;
- staging verified RPMs;
- mount namespace / chroot orchestration.

Target-side responsibilities:

- RPM database creation;
- authoritative package transaction;
- scriptlets, triggers and file triggers;
- file ownership and metadata restoration;
- transaction ordering and dependency/version enforcement;
- weak-dependency policy;
- RPM macro and distribution-specific policy.

The host's RPM implementation, RPM configuration and RPM database are never
used for correctness-critical work. `rpmReadConfigFiles()` is not called: only
`rpmInitCrypto()` is initialized on the host so built-in librpm macros remain
self-contained and host rpmrc/macros cannot affect package parsing or
verification.

The host must not require `rpm`, `dnf`, `dnf5`, `rpm2cpio` or a host RPM
database. The executable links `librpm`/`librpmio`, `libsolv`/`libsolvext` and
`librepo` statically. Other external libraries remain dynamic.

## 3. Stages

### Stage 0 — resolve, download, verify (host)

1. Expand `--profile` argument files into the command line.
2. Resolve the host/target architecture.
3. Download `repodata/repomd.xml`, primary metadata and filelists metadata for
   each `--early-repo`.
4. Verify metadata checksums and parse RPM-MD with libsolv.
5. Resolve the bootstrap closure with a capability seed:
   `/usr/bin/rpm`, `/usr/bin/dnf5`, `/usr/bin/dnf`, `/bin/sh`, `/usr/bin/sh`,
   plus exact package names from `--early-include`.
6. Follow hard dependencies only (`SOLVER_FLAG_IGNORE_RECOMMENDED`).
7. If `--with-recommends` is enabled, perform a second solve on the exact
   resolved bootstrap packages with recommends enabled. The difference against
   the bootstrap set is the weak-dependency set. A `--bootstrap-only` execution
   suppresses this solve; `--print-packages` still computes it for display.
8. Download and verify all selected RPMs.

The bootstrap solve uses file provides for capability paths. Missing
capabilities are skipped, so one seed works across distributions. `--exclude`
removes package names from both the bootstrap solve and the weak-dependency
solve.

### Stage 1 — raw extraction and staging (host)

- Open packages with librpm, decompress the payload according to
  `RPMTAG_PAYLOADCOMPRESSOR`, and iterate the cpio archive.
- Extract bootstrap payloads into the target root. This does not mean
  "installed": no rpmdb entry is created and no scriptlet or trigger runs.
- Pre-create symlinks from the package file lists, shallowest first, so paths
  through links such as `/lib64 -> usr/lib64` resolve correctly.
- Write the manifest under `/var/lib/rpmbootstrap/`.
- Copy explicit `--file SRC:DEST` entries.
- In normal install mode, stage verified bootstrap RPMs under
  `var/cache/rpmbootstrap/rpms/` and, when applicable, weak-dependency RPMs
  under `var/cache/rpmbootstrap/recommends/`.

`--bootstrap-only` stops after Stage 1 extraction. In that mode no RPMs are
staged, no resolver/DNS is prepared, no rpmdb is created, and no install stage
runs. The root is intentionally not runnable. `--with-recommends` and
`--include` do not add install stages in this mode.

### Stage 2 — authoritative bootstrap install (target)

Inside a private mount namespace and chroot:

1. Initialize the target RPM database with the target's own
   `rpmdb --initdb` (or `rpm --initdb`).
2. Import distribution key files from `/etc/pki/rpm-gpg/` and
   `/usr/share/pki/rpm-gpg/` with the target's own `rpm --import`.
3. Install the staged bootstrap RPMs with the target's own `dnf`, all
   repositories disabled, or with `rpm` if the target has no dnf.

The install is offline, uses exactly the resolved versions, and appears in dnf
history as the first transaction.

### Stage 3 — optional weak dependencies (target)

Enabled by `--with-recommends`. The weak RPMs resolved in Stage 0 and staged
separately are installed offline by the target's own `dnf`/`rpm`, with weak
dependencies disabled because the closure is already complete.

### Stage 4 — optional extra packages (target)

When `--include` is non-empty, the target's own `dnf` installs those packages
from its repository configuration over TLS. The release package is already
installed, so dnf determines `releasever` itself. `--exclude` filters this set.
An empty `--include` skips Stage 4.

## 4. Current CLI

```text
--profile FILE
--early-repo URL (repeatable)
--early-gpg-key URL|PATH (repeatable)
--arch ARCH
--early-include X (repeatable; comma separated)
--include PKG (repeatable; comma separated)
--exclude PKG (repeatable; comma separated)
--file SRC:DEST (repeatable)
--bootstrap-only
--with-recommends
--print-packages
--print-bootstrap-packages
--print-system-policy
--print-repositories
--verbose
--debug
--version
--help
```

`--profile` is an argument file: quotes, backslash escapes, `#` comments and
nested `--profile` references are supported.

Print modes do not require a rootfs. `--print-packages` prints the bootstrap
set, the weak set when `--with-recommends` is enabled, and the extra
`--include` set.

## 5. Dependency Solving

libsolv is the only resolver. Do not implement RPM dependency semantics by
hand. Dependencies may be package names, versioned capabilities, file paths,
shared-library capabilities, virtual provides or rich dependencies.

Bootstrap details:

- Capability seed entries are registered as dependencies of a throwaway
  solvable before `pool_addfileprovides()`, so seed paths resolve even when no
  package requires that exact path.
- Hard dependencies only by default.
- `--exclude` is applied through `pool->considered` before solving.
- `--with-recommends` performs a second solve with exact bootstrap solvable
  IDs as jobs and recommends enabled. The difference from the bootstrap set is
  the weak-dependency set.

## 6. Repository and Download Details

Only RPM-MD repositories are supported:

- `repodata/repomd.xml`;
- primary metadata;
- filelists metadata when available.

`librepo` performs downloads. Repository URLs may contain `{arch}` and
`{basearch}` templates. Proxy environment variables are honored. Metadata
checksums recorded in `repomd.xml` are verified; a signed `repomd.xml` is not
required or enforced.

The host-side download cache is selected by:

1. `RPMBOOTSTRAP_CACHE`;
2. `$XDG_CACHE_HOME/rpmbootstrap`;
3. `$HOME/.cache/rpmbootstrap`;
4. `/var/cache/rpmbootstrap`.

Layout:

```text
<cache>/metadata/<repo-id>/repodata/...
<cache>/packages/<checksum-type>/<digest>
<cache>/keys/key-N
```

Packages are content-addressed by repository checksum. There is no persistent
run state. Rerunning the command restarts from Stage 0 and reuses cached
packages; metadata is downloaded again.

## 7. Trust Model

Host-side verification:

- repository metadata checksums are checked;
- every selected RPM is downloaded from the repository location recorded in
  metadata;
- its checksum is verified;
- `librpm` verifies package digests and, when keys are supplied, the OpenPGP
  signature.

`--early-gpg-key` keys are used only on the host. If no key is supplied,
host-side signature checking is implicitly disabled, but package digests are
still verified.

Target-side verification:

- distribution keys from an early-included `*-gpg-keys` or `*-repos` package are
  imported into the target with the target's own `rpm`;
- Stage 2 and Stage 3 install staged RPMs offline with the target's own
  dnf/rpm;
- Stage 4 uses the target's repository configuration and TLS trust store.

No host CA bundle is injected into the target. The target's own
`ca-certificates` package provides the TLS trust store.

With `-DRPMB_CRYPTO=none`, OpenPGP is disabled and host-side verification is
digest-only; the target side still verifies.

## 8. Extraction Safety

All package payload paths are normalized under the target root:

- `clean_rel()` removes leading slashes and collapses `.`, `//` and `..`;
- `secure_resolve()` resolves each component under the root, follows in-root
  symlinks and rejects escapes;
- targets are unlinked before files, symlinks and hardlinks are created;
- directory symlinks are materialized before writing files through them.

Stage 1 does not run scriptlets, triggers, `%pre`, `%post` or `%pretrans`, and
does not create an RPM database. Stage 2 is the authoritative install and
restores final metadata, ownership and package state.

## 9. Mount Namespace and Target Execution

A private mount namespace is used when available. The target receives
`/proc`, `/sys`, `/dev`, `/dev/pts` and `/run`.

In a non-initial user namespace (rootless Docker/Podman), the kernel rejects
new `sysfs` and `devtmpfs` mounts. The implementation falls back to binding the
host's existing `/sys` read-only and `/dev`; `devpts`, `tmpfs`, `proc` and
ordinary bind mounts remain available.

If namespaces are unavailable, mounts are created in the host namespace and
detached afterwards.

Cross-architecture targets use the same command and rely on `binfmt_misc`
(for example `qemu-user-static`).

Before Stage 2 the target must execute `/bin/sh` and `/usr/bin/rpm`. A failed
health check aborts before the authoritative transaction.

## 10. Manifest, Cleanup and Restart

The manifest directory in the target is `/var/lib/rpmbootstrap/`. It records
package NEVRAs, repository origins, checksums, locations and extracted paths.

Cleanup:

- query owned files from the target rpmdb;
- remove extracted Stage 1 paths not owned by an installed package;
- remove temporary `/etc/resolv.conf` if one was installed;
- remove target package-manager caches;
- remove the manifest directory;
- staged RPM directories are removed after their install transactions.

There is no numeric state/resume file. A normal failed run is restarted by
rerunning the command; `--bootstrap-only` intentionally stops after Stage 1.

## 11. Build

CMake is the build system:

- `cmake/ExternalDeps.cmake` builds libsolv, librpm/librpmio, libpgpr and
  librepo from pinned source archives;
- the RPM `rpm` binary, tools, rpmbuild, plugins, bindings and rpmdb backends
  are disabled;
- `third_party/patches/patch-rpm.sh` relaxes build-only requirements for
  components that are not built (scdoc, libmagic, libarchive, docs, tools);
- the executable is C; librpm is C++ and the final link uses the C++ driver.

Compile-time options:

```text
-DRPMB_CRYPTO=openssl|none
-DRPMB_WITH_ZLIB=OFF
-DRPMB_WITH_BZIP2=OFF
-DRPMB_WITH_LZMA=OFF
-DRPMB_WITH_ZSTD=OFF
-DRPMB_BUILD_TESTS=OFF
-DRPMB_DEPS_SRC_DIR=<dir>
```

`RPMB_DEPS_SRC_DIR` is an all-or-nothing offline source directory. When set,
the archives below (or the URL-derived names accepted by
`cmake/ExternalDeps.cmake`) must exist and remote fallback is disabled:

```text
libsolv-0.7.32.tar.gz
rpm-6.0.2.tar.gz
libpgpr-1.3.tar.gz
librepo-1.21.2.tar.gz
```

Without `RPMB_DEPS_SRC_DIR`, a complete `deps-src` directory next to the
source or build tree is used automatically when present. Otherwise the
archives are downloaded into `<build>/src`; that directory is also the
download cache, so a rebuild does not fetch them again. Cached archives may
be named canonically (as above) or as ExternalProject derives them from the
remote URL (for example `0.7.32.tar.gz`). The `Makefile` forwards
`DEPS_SRC=<dir>` and an exported `RPMB_DEPS_SRC_DIR` to CMake.

Build dependencies (Debian names): `cmake g++ pkg-config`, glib/gio, libxml2,
libcurl, gpgme, Lua, popt, OpenSSL, zlib, bzip2, xz and zstd development
packages.

Installation installs the executable and the shipped `profiles/*.args` files.

## 12. Profiles

A profile is only an argument file. `--profile FILE` tokenizes and splices its
words into the command line exactly as command-line arguments. There is no
profile-specific handling or templating.

Shipped profiles:

- `profiles/fedora.args` — Fedora 44, x86_64;
- `profiles/openeuler-24.03-LTS-SP4.args` — openEuler 24.03 LTS SP4,
  x86_64;
- `profiles/openruyi-rva23.args` — openRuyi stable rva23, riscv64.

## 13. Code Layout

```text
src/main.c       command line, profiles, option parsing
src/config.c     architecture and repository URL helpers
src/repodl.c     librepo metadata/package download
src/solve.c      libsolv solving, including optional weak-dependency solve
src/rpmops.c     librpm verification and payload extraction
src/ns.c         mount namespace, chroot, process execution
src/manifest.c   manifest, cleanup helpers
src/bootstrap.c  stage orchestration
src/pkg.c        package list helpers
src/util.c       strings, files, logging, checksums
include/rb/rb.h  shared data structures and API
tests/unit.c     unit tests
cmake/           CMake modules and external dependency build
profiles/        argument-file profiles
scripts/         integration scripts
third_party/     RPM build patch and crypto-free digest shim
docs/            architecture, trust model, testing
```

## 14. Testing

```console
$ make test
$ ctest --test-dir build --output-on-failure
```

Integration:

```console
$ sudo scripts/integration-fedora.sh 44 /var/tmp/fedora44
```

Manual full run:

```console
$ build/rpmbootstrap --profile profiles/fedora.args /var/tmp/fedora44
```

Weak-dependency stage:

```console
$ build/rpmbootstrap --profile profiles/fedora.args \
    --with-recommends /var/tmp/fedora44-weak
```

Stage 1-only extraction:

```console
$ build/rpmbootstrap --profile profiles/fedora.args \
    --bootstrap-only /var/tmp/fedora44-stage1
```

The Stage 1-only result is not expected to run. Unit tests cover the
non-RPM glue; real RPM semantics are exercised by the integration script and
manual full-bootstrap runs.

## 15. Invariants

1. The host RPM implementation is not used for solving, parsing, verification
   or extraction.
2. Stage 1 extraction never means "installed".
3. The target RPM implementation creates the authoritative rpmdb.
4. The target DNF/RPM stack performs the authoritative transactions.
5. Every extracted bootstrap package is verified before use.
6. Bootstrap and final-system package sets remain distinct.
7. All extraction is constrained to the target root.
8. Temporary configuration, staged RPMs and manifests are removed after use.
9. The final root is understandable through its target package manager.
10. The authoritative bootstrap install uses exactly the resolved RPM versions.
11. Stages 0–2 and Stage 3 use only `--early-repo` repositories.
12. Stage 4 is the only stage that uses the target's repository configuration.
13. `Recommends` are installed only when `--with-recommends` explicitly enables
    Stage 3.
14. `--bootstrap-only` stops after Stage 1 and produces an intentionally
    non-runnable root.
