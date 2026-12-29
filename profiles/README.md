# Profiles

A profile is **just an argument file**.  `--profile FILE` tokenises `FILE`
and splices its words into the command line exactly as if they had been typed
there.  The rest of the program cannot tell the difference: there is no
profile-specific option handling, no templating and no built-in profiles.

Because of this, a profile can express anything the command line can.
Arguments are separated by whitespace; single quotes, double quotes,
backslash escapes and `#` line comments are supported.  Profiles are not
expanded recursively and may not contain `--profile`.

The `ROOTFS` positional argument is normally supplied on the command line:

```console
$ rpmbootstrap --profile profiles/fedora-44-x86_64.args /var/lib/rootfs/fedora44
```

## Shipped profiles

The shipped profiles under `profiles/` cover x86_64 targets with `dnf5`, `dnf`
and `zypper`, and riscv64/RVA23 targets with `dnf5` and `dnf`. See the `*.args`
files for their
repository URLs and key settings. Some profiles leave key verification disabled
because no standalone key is published; keys shipped in installed packages are
not imported automatically.

These are supplements only and may be edited or copied freely.  They are not
embedded in the binary.
