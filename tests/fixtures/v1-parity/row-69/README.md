# v1 parity fixture, PORTS row 69: the macOS sandbox profile's Mach-lookup floor

Row 69 (docs PORTS, v1.0.72, PR #1823, main commit 554923c1d, in main 01058c7a and v1.0.80): the walled macOS profile drops
the `com.apple.SecurityServer` Mach lookup (securityd, the user Keychain IPC) and keeps `com.apple.trustd.agent`
for TLS trust evaluation. The row's v2 home is `app/wall/policy.cpp` `build_plan`, which writes
`WallPlan::darwin.profile_text` (the floor block is near line 1768 at 2542e007f).

Scope of this fixture: the Darwin profile text only. The row's two Linux parts (`/dev/shm` without execute, a
linked `resolv.conf` granting only the resolved file and nothing under net-deny; `tools/sandbox/rules.go`,
`app/wall/linux.cpp`) are not covered here.

All data is synthetic: the test makes its own temporary AI home; no real paths, names or secrets.

| File | What | v1 source (git show 01058c7a:...; the same at v1.0.80) |
|---|---|---|
| `floor-mach-lookup.sbpl` | the floor `(allow mach-lookup ...)` block, verbatim; must appear exactly once | `tools/sandbox/darwin.sb.tmpl:48-51` |
| `forbidden.txt` | text no generated profile holds (case-insensitive): `com.apple.SecurityServer`; an unqualified `(allow mach-lookup)` | `darwin.sb.tmpl:45-47`; `tools/sandbox/profile_test.go:225` |
| `required.txt` | the three floor global names, trustd among them | `darwin.sb.tmpl:49-51`; `profile_test.go:226` |
| `cases.tsv` | five plan variants (net deny, loopback, egress 443, net open, GPU) each checked against the three files above | v1 renders the same floor block for every spec: `darwin.sb.tmpl:48-51` has no marker, `tools/sandbox/profile.go:33` (GPU) adds only `xpc-service-name` |

The v1 regression test is `TestDarwinNoSecurityServer` (`tools/sandbox/profile_test.go:217-227`): build a Darwin
wall for `/bin/sh`, render the profile, assert NotContains `com.apple.SecurityServer` and Contains
`com.apple.trustd.agent`. This fixture states the same, plus the exact floor block and the variants.

`floor_only_global_names=yes` in `cases.tsv`: the profile's only `(global-name "...")` entries are the floor's
three. The egress case is `no` because v2's net-egress block adds its own resolver lookups (`dnssd.service`,
`SystemConfiguration.configd`), which are outside this row; it is still checked for the floor block and the
forbidden list.
