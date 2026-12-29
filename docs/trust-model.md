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
and selected package manager.

## Repository metadata

`librepo` downloads `repomd.xml` and the metadata it references. The checksums
recorded in `repomd.xml` are verified with libsolv's checksum routines. A signed
`repomd.xml` (`repomd.xml.asc`) is not downloaded or enforced — many
repositories do not publish one — so repository metadata is not independently
authenticated at this layer. The primary trust anchor is the package signature.

## Package signatures

`librpm` verifies each package:

- the package digests (`RPMSIGTAG_MD5`, `RPMSIGTAG_SHA1`, `RPMSIGTAG_SHA256`),
- the OpenPGP header signature, through `rpmReadPackageFile` with a keyring
  installed on the transaction set (`rpmKeyringNew`, `rpmKeyringAddKey`).

Host-side and target Stage 2 verification share the same explicit bootstrap
keys supplied with `--gpg-key`. If no key is supplied, both host-side and
target Stage 2 GPG signature checking are disabled (the host sets
`RPMVSF_MASK_NOSIGNATURES`); package checksums/digests are still verified.

In a `-DRPMB_CRYPTO=none` build there is no host-side OpenPGP backend:
host-side verification checks package **digests** only (rpm header/payload
signatures are skipped). Supplied `--gpg-key` files are still imported into the
target, so the target's own rpm and package manager can verify signatures.
Because host-side OpenPGP parsing is unavailable, the ASCII-armored key-file
requirement is not validated on the host in this build; validation is left to
the target rpm's import.

## Distribution keys

Bootstrap keys are supplied with `--gpg-key` (repeatable); each may be a
remote URL or a local path. Key files must be ASCII-armored public key blocks
and may contain one or more public key certificates; every certificate is added
to the host keyring and imported into the target rpmdb. Unarmored or binary key
files are rejected. In a `-DRPMB_CRYPTO=none` build host-side OpenPGP
parsing is unavailable, so this validation is skipped on the host and left to
the target rpm's import. `rpmbootstrap` does not download extra packages just
to obtain keys.

Those same keys are copied one at a time into a temporary root-only file inside
the target, imported with the target's own `rpm --import`, and unlinked
immediately. If no `--gpg-key` is supplied, no key is imported for Stage 2.
rpmbootstrap does not read target repository configuration or import repository
package-signing keys: GPG keys shipped inside installed packages (for example
a distribution's `*-gpg-keys` or `*-repos` package) or listed in installed
repositories (`gpgkey=`) remain unimported for the target's own package manager
or the user to import later.

## Transport security

No host CA bundle is placed in the target. Instead the target's own
`ca-certificates` package (added with `--early-include`) provides its TLS trust
store for later package-manager use. Remote `--gpg-key` URLs use host librepo
TLS policy. Package integrity is also
enforced by GPG: when keys are supplied with `--gpg-key`, the host
GPG-verifies every bootstrap and weak-dependency RPM in Stage 0; the target
verifies those same files again on the local install with the same keys.

## Target-side verification

Trust is reinforced inside the target. Stage 2 imports the supplied
`--gpg-key` files with the target's own `rpm --import` and installs the staged
bootstrap RPMs together with the optional weak-dependency set (when
`--with-recommends` is enabled) in one transaction with the selected target
package manager (repositories disabled), which checks their signatures against
those keys. If no bootstrap key was supplied, Stage 2 warns and disables GPG
signature verification only for that transaction.

## Two independent layers

- **Host-side** verification (librpm) authenticates the bootstrap packages
  extracted in Stage 1 and the weak dependencies staged for Stage 2 when
  `--gpg-key` keys are supplied.
- **Target-side** verification (target rpm and package manager) uses the same
  bootstrap keys for the authoritative Stage 2 install.

The layers are independent; when keys are supplied both authenticate the
staged sets, and when none are supplied signature checking is explicitly
disabled.
