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

All of this is implemented with the official libraries — no `rpm`, `rpmkeys`
or `gpg` binary is invoked, and no signature verification is reimplemented.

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

Host-side verification uses only the keys supplied with `--early-gpg-key`. If
no key is supplied, host-side GPG checking is implicitly disabled.
`--early-repo` and `--early-gpg-key` are Stage-0 inputs; Stage 4 uses the
target's own repository configuration and keys.

In a `-DRPMB_CRYPTO=none` build there is no OpenPGP backend at all:
host-side verification checks package **digests** only (rpm header/payload
signatures are skipped) and `--early-gpg-key` has no effect. The target-side
layers are unchanged, so the authoritative install is still GPG-verified by the
target's own rpm/dnf.

## Distribution keys

Host-side keys are supplied with `--early-gpg-key` (repeatable); each may be a
remote URL or a local path. An ASCII-armored key file is recommended: a binary
multi-key keyring contributes only its first key, because `rpmPubkeyRead()`
handles armored input and the fallback (`rpmPubkeyNew()`) reads a single key.
`rpmbootstrap` does not download extra packages just to obtain keys.

Target-side keys come from the extracted bootstrap set: when a package such as
`fedora-gpg-keys` or `openruyi-repos` is added with `--early-include`, its
`RPM-GPG-KEY-*` files under `/etc/pki/rpm-gpg/` or
`/usr/share/pki/rpm-gpg/` are imported into the target's keyring with the
target's own `rpm`, before the target installs anything.

## Transport security

No host CA bundle is placed in the target. Instead the target's own
`ca-certificates` package (added with `--early-include`) provides its TLS trust
store, so Stage 4's repository access is verified over TLS. Package integrity
is also enforced by GPG: when keys are supplied with `--early-gpg-key`, the
host GPG-verifies every bootstrap and weak-dependency RPM in Stage 0; the target
verifies those same files again on the local install, and the target's dnf
verifies the `--include` packages (`gpgcheck=1`) against the imported
distribution keys.

## Target-side verification

Trust is reinforced inside the target. Stage 2 imports the distribution keys
with the target's own `rpm --import` and installs the staged bootstrap RPMs
with the target's own `dnf` (all repositories disabled), which checks their
signatures against those keys. Stage 3 does the same offline for the separately
staged weak-dependency set when `--with-recommends` is enabled and the run
reaches Stage 2. Stage 4's
dnf then installs `--include` from the target's repositories over TLS with
`gpgcheck=1`. If no target keys can be found, `rpmbootstrap` warns and disables
GPG checks for those transactions only; the host-side verification already
authenticated the staged RPM sets.

## Two independent layers

- **Host-side** verification (librpm) authenticates the bootstrap packages
  extracted in Stage 1 and the weak dependencies staged for Stage 3.
- **Target-side** verification (target rpm/dnf) authenticates the
  authoritative install.

The two layers are independent and both are desirable: the host proves what it
extracted, and the target proves what it installed.
