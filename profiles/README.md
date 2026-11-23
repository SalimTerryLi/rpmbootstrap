# Profiles

A profile is **just an argument file**.  `--profile FILE` tokenises `FILE`
and splices its words into the command line exactly as if they had been typed
there.  The rest of the program cannot tell the difference: there is no
profile-specific option handling, no templating and no built-in profiles.

Because of this, a profile can express anything the command line can.
Arguments are separated by whitespace; single quotes, double quotes,
backslash escapes and `#` line comments are supported.  Profiles may nest
(one may contain `--profile`).

The `ROOTFS` positional argument is normally supplied on the command line:

```console
$ rpmbootstrap --profile profiles/fedora.args /var/lib/rootfs/fedora44
```

## Shipped profiles

- `fedora.args` — Fedora 44, x86_64.
- `openeuler-24.03-LTS-SP4.args` — openEuler 24.03 LTS SP4, x86_64
  (everything + update repositories on the ISCAS mirror).
- `openruyi-rva23.args` — openRuyi stable `rva23`, riscv64, from
  `https://boat.openruyi.cn/stable/rva23/`. Host-side key verification is not
  enabled because the mirror publishes no standalone key; the target imports
  keys from `openruyi-repos`.

These are supplements only and may be edited or copied freely.  They are not
embedded in the binary.
