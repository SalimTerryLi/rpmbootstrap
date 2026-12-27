# Trust model

`rpmbootstrap` never extracts a package that has not been authenticated on the
host. The chain is:

```text
distribution signing key
        |
        v
fetch repository metadata
  (librepo downloads repomd.xml and the metadata it references;
   recorded checksums are verified for integrity, but a signed
   repomd.xml is not enforced)
        |
        v
solve the bootstrap closure (libsolv)
        |
        v
read each package checksum from the trusted metadata
        |
        v
download the RPM (librepo)
        |
        v
librpm/libpgpr: verify package digest and OpenPGP header signature
        |
        v
librpm: extract
```

Host-side verification is implemented with the official libraries — no host
`rpm`, `rpmkeys` or `gpg` binary is invoked, and no signature verification is
reimplemented. Target key import and installation use the target's own `rpm`
and `dnf`.

## Repository metadata

`librepo` downloads `repomd.xml` and the metadata it references. The checksums
recorded in `repomd.xml` are verified with libsolv's checksum routines. A signed
`repomd.xml` (`repomd.xml.asc`) is not downloaded or enforced — Fedora, for
example, does not publish one — so repository metadata is not independently
authenticated at this layer. The primary trust anchor is the package signature.

## Package signatures

`librpm` verifies each package:

- the package digests (`RPMSIGTAG_MD5`, `RPMSIGTAG_SHA1`, `RPMSIGTAG_SHA256`),
- the OpenPGP header signature, through `rpmReadPackageFile` with a keyring
  installed on the transaction set (`rpmKeyringNew`, `rpmKeyringAddKey`).

Host-side and target Stage 2 verification share the same explicit bootstrap
keys supplied with `--gpg-key`. If no key is supplied, both host-side and
target Stage 2 GPG signature checking are disabled (the host sets
`RPMVSF_MASK_NOSIGNATURES`); package checksums/digests are still verified, and
repo package-signing keys are imported after Stage 2.

In a `-DRPMB_CRYPTO=none` build there is no host-side OpenPGP backend:
host-side verification checks package **digests** only (rpm header/payload
signatures are skipped). Supplied `--gpg-key` files are still imported into the
target, so the target's own rpm/dnf can verify signatures.

## Distribution keys

Bootstrap keys are supplied with `--gpg-key` (repeatable); each may be a
remote URL or a local path. An ASCII-armored key file is recommended: a binary
multi-key keyring contributes only its first key on the host, because
`rpmPubkeyRead()` handles armored input and the fallback (`rpmPubkeyNew()`)
reads a single key. `rpmbootstrap` does not download extra packages just to
obtain keys.

Those same keys are copied one at a time into a temporary root-only file inside
the target, imported with the target's own `rpm --import`, and unlinked
immediately. If no `--gpg-key` is supplied, no key is imported for Stage 2.

After Stage 2, rpmbootstrap parses enabled target repo configs (using librepo's
repoconf parser) and imports package-signing keys referenced by their `gpgkey=`
entries where package GPG checking is enabled. Local `file://` keys are
imported directly; remote URLs are fetched via librepo and imported through a
temporary file. Variables (`$releasever`, `$basearch`, `$arch`, etc.) are
resolved from target `dnf --dump-variables` with target architecture and
`/etc/os-release` fallbacks. This runs even without `--include`, importing only
keys actually referenced by enabled repos rather than every file in a key
package. Repository metadata keys used by `repo_gpgcheck` live in DNF's
separate per-repository keyring and remain target-dnf-managed.

## Transport security

No host CA bundle is placed in the target. Instead the target's own
`ca-certificates` package (added with `--early-include`) provides its TLS trust
store, so Stage 3's repository access is verified over TLS. Remote repo
`gpgkey=` URLs fetched during bootstrap key setup use host librepo TLS policy.
Package integrity is also enforced by GPG: when keys are supplied with
`--gpg-key`, the host GPG-verifies every bootstrap and weak-dependency RPM in
Stage 0; the target verifies those same files again on the local install with
the same keys, and Stage 3's dnf verifies `--include` packages against target
repository keys.

## Target-side verification

Trust is reinforced inside the target. Stage 2 imports the supplied
`--gpg-key` files with the target's own `rpm --import` and installs the staged
bootstrap RPMs together with the optional weak-dependency set (when
`--with-recommends` is enabled) in one transaction with the target's own `dnf`
(all repositories disabled), which checks their signatures against those keys.
If no bootstrap key was supplied, Stage 2 warns and disables GPG signature
verification only for that transaction. After Stage 2, package-signing keys
referenced by enabled target repo configs are imported for later use, and
Stage 3's dnf runs with target repository GPG configuration instead of
inheriting the Stage 2 disabled state.

## Two independent layers

- **Host-side** verification (librpm) authenticates the bootstrap packages
  extracted in Stage 1 and the weak dependencies staged for Stage 2 when
  `--gpg-key` keys are supplied.
- **Target-side** verification (target rpm/dnf) uses the same bootstrap keys
  for the authoritative Stage 2 install, and target repository keys for later
  operations.

The layers are independent; when keys are supplied both authenticate the
staged sets, and when none are supplied signature checking is explicitly
disabled rather than importing unused keys.
