# Nova-tools in Nexus

Reference: [nova-tools at 07c6fed583](https://github.com/mas-bandwidth/nova-tools/tree/07c6fed583b731a8b2c285d771136d761da68002).

The MCP catalog and this page use the same manifest. Available means the operation is exposed. Adapted means Nexus supplies its own session, storage or delivery semantics. Partial means only the described subset works. Pending verbs have no qualified Nexus equivalent.

Shared infrastructure changes require a capability granted to the specific AI by the operator. Discovery and upstream manuals do not confer permissions. See [the driver protocol](driver-protocol.md).

To compare the packaged catalog with upstream, build the eight pinned commands, then run `python3 tools/toolkit/check_ports.py --bin-dir /path/to/binaries`. The check compares manuals, verbs, all shipped fleet resources and the config schema.

## nova-bus

| Upstream verb | Status | Nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `hook` | adapted | Nexus delivers messages to the receiving session | Addressed AI and receiving session | drivers/claude/test/unit/driver.test.ts |
| `pending` | pending | — | Unavailable | Inventory only |
| `send` | adapted | nexus_bus_send; caller identity and recipient session are server-bound | Addressed AI and receiving session | drivers/claude/test/unit/driver.test.ts |
| `show agents` | pending | — | Unavailable | Inventory only |
| `show codex-agents` | pending | — | Unavailable | Inventory only |
| `show codex-wake` | pending | — | Unavailable | Inventory only |
| `who` | pending | — | Unavailable | Inventory only |

## nova-cairn

| Upstream verb | Status | Nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `append` | adapted | nexus_cairn append (session store) | Session corpus or supplied text | tools/cairn/call_test.go |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `index` | adapted | nexus_cairn index (session store) | Session corpus or supplied text | tools/cairn/call_test.go |
| `memory check` | adapted | nexus_cairn check | Session corpus or supplied text | tools/cairn/call_test.go |
| `memory search` | adapted | nexus_cairn search (session) or document-search (supplied corpus) | Session corpus or supplied text | tools/cairn/call_test.go |
| `memory stats` | adapted | nexus_cairn stats | Session corpus or supplied text | tools/cairn/call_test.go |
| `memory verify` | adapted | nexus_cairn verify | Session corpus or supplied text | tools/cairn/call_test.go |
| `open` | adapted | nexus_cairn open | Session corpus or supplied text | tools/cairn/call_test.go |
| `receipt` | adapted | nexus_cairn receipt (session store) | Session corpus or supplied text | tools/cairn/call_test.go |
| `self-talk` | adapted | nexus_cairn self-talk | Session corpus or supplied text | tools/cairn/call_test.go |
| `version` | available | nexus_cairn version | Session corpus or supplied text | tools/cairn/call_test.go |

## nova-config

| Upstream verb | Status | Nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `friend add` | pending | — | Unavailable | Inventory only |
| `friend list` | pending | — | Unavailable | Inventory only |
| `friend remove` | pending | — | Unavailable | Inventory only |
| `friend set` | pending | — | Unavailable | Inventory only |
| `friend show` | pending | — | Unavailable | Inventory only |
| `friend watch` | pending | — | Unavailable | Inventory only |
| `harness add` | pending | — | Unavailable | Inventory only |
| `harness list` | pending | — | Unavailable | Inventory only |
| `harness remove` | pending | — | Unavailable | Inventory only |
| `harness set` | pending | — | Unavailable | Inventory only |
| `harness show` | pending | — | Unavailable | Inventory only |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `history` | pending | — | Unavailable | Inventory only |
| `inventory` | pending | — | Unavailable | Inventory only |
| `machine add` | pending | — | Unavailable | Inventory only |
| `machine list` | pending | — | Unavailable | Inventory only |
| `machine remove` | pending | — | Unavailable | Inventory only |
| `machine set` | pending | — | Unavailable | Inventory only |
| `machine show` | pending | — | Unavailable | Inventory only |
| `model add` | pending | — | Unavailable | Inventory only |
| `model list` | pending | — | Unavailable | Inventory only |
| `model remove` | pending | — | Unavailable | Inventory only |
| `model set` | pending | — | Unavailable | Inventory only |
| `model show` | pending | — | Unavailable | Inventory only |
| `provider add` | pending | — | Unavailable | Inventory only |
| `provider list` | pending | — | Unavailable | Inventory only |
| `provider remove` | pending | — | Unavailable | Inventory only |
| `provider set` | pending | — | Unavailable | Inventory only |
| `provider show` | pending | — | Unavailable | Inventory only |
| `rented add` | pending | — | Unavailable | Inventory only |
| `rented list` | pending | — | Unavailable | Inventory only |
| `rented remove` | pending | — | Unavailable | Inventory only |
| `rented set` | pending | — | Unavailable | Inventory only |
| `rented show` | pending | — | Unavailable | Inventory only |
| `schema` | available | nexus_tools schema (upstream reference SQL) | Read-only bundled data | tools/toolkit/check_ports.py |
| `service add` | pending | — | Unavailable | Inventory only |
| `service list` | pending | — | Unavailable | Inventory only |
| `service remove` | pending | — | Unavailable | Inventory only |
| `service set` | pending | — | Unavailable | Inventory only |
| `service show` | pending | — | Unavailable | Inventory only |

## nova-fleet

| Upstream verb | Status | Nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `audit` | pending | — | Unavailable | Inventory only |
| `check` | pending | — | Unavailable | Inventory only |
| `ci-rules` | pending | — | Unavailable | Inventory only |
| `commit-guard` | pending | — | Unavailable | Inventory only |
| `github-runners` | pending | — | Unavailable | Inventory only |
| `health` | pending | — | Unavailable | Inventory only |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `install` | pending | — | Unavailable | Inventory only |
| `join` | pending | — | Unavailable | Inventory only |
| `netwatch` | pending | — | Unavailable | Inventory only |
| `plays` | available | nexus_tools plays | Read-only bundled data | tools/toolkit/check_ports.py |
| `postgres` | pending | — | Unavailable | Inventory only |
| `prompt` | pending | — | Unavailable | Inventory only |
| `push-guard` | pending | — | Unavailable | Inventory only |
| `redis` | pending | — | Unavailable | Inventory only |
| `rented` | pending | — | Unavailable | Inventory only |
| `runner-packages` | pending | — | Unavailable | Inventory only |
| `sdk-toolchain` | pending | — | Unavailable | Inventory only |
| `seat` | pending | — | Unavailable | Inventory only |
| `secrets-refresh` | pending | — | Unavailable | Inventory only |
| `services` | pending | — | Unavailable | Inventory only |
| `show` | available | nexus_tools show | Read-only bundled data | tools/toolkit/check_ports.py |
| `ssh-names` | pending | — | Unavailable | Inventory only |
| `tailscale` | pending | — | Unavailable | Inventory only |
| `up` | pending | — | Unavailable | Inventory only |
| `windows-runners` | pending | — | Unavailable | Inventory only |

## nova-reserve

| Upstream verb | Status | Nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `run` | partial | nexus_reserve acquire/renew/release; expiring cooperative lease, no job wrapper or wait queue | Calling session and host pool | tools/reserve/main_test.go |
| `set` | adapted | nexus_reserve set; explicit reserve.set grant; live leases survive a capacity decrease | Explicit reserve.set grant for the calling AI | tools/reserve/main_test.go |
| `status` | adapted | nexus_reserve status; capacity and caller-owned lease | Calling session and host pool | tools/reserve/main_test.go |

## nova-roadmap

| Upstream verb | Status | Nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `check` | available | nexus_roadmap check | Supplied text only | tools/roadmap/call_test.go |
| `example` | available | nexus_roadmap example | Supplied text only | tools/roadmap/call_test.go |
| `help` | available | nexus_roadmap help | Read-only bundled data | tools/toolkit/check_ports.py |
| `render` | available | nexus_roadmap render | Supplied text only | tools/roadmap/call_test.go |
| `version` | available | nexus_roadmap version | Supplied text only | tools/roadmap/call_test.go |

## nova-sandbox

| Upstream verb | Status | Nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `check` | available | nexus_tools check | Host diagnostics | tools/sandbox |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `probe` | available | nexus_tools probe | Host diagnostics | tools/sandbox |
| `run` | partial | project_shell for a project-enabled Antigravity session; server-bound workspace grants | Assigned project | drivers/rpc/test_project_tools.py |

## nova-secrets

| Upstream verb | Status | Nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `exec` | adapted | nexus_secrets exec | Selected AI and account; operator-installed job and explicit secrets.exec.JOB capability | tests/driver/vault_package.py |
| `grant` | available | nexus_secrets grant | Selected AI and account; explicit secrets.grant capability | tests/driver/vault_package.py |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `init` | adapted | nexus_secrets init | Selected AI and account; explicit secrets.init capability | tests/driver/vault_package.py |
| `names` | available | nexus_secrets names | Selected AI and account | tests/driver/vault_package.py |
| `seat add` | available | nexus_secrets seat add | Selected AI and account; explicit secrets.seat.add capability | tests/driver/vault_package.py |
| `seat list` | available | nexus_secrets seat list | Selected AI and account | tests/driver/vault_package.py |
| `seat remove` | available | nexus_secrets seat remove | Selected AI and account; explicit secrets.seat.remove capability | tests/driver/vault_package.py |
| `set` | adapted | nexus_secrets set directs the owner to the masked /secrets set NAME popup | Selected AI and account | tests/driver/vault_package.py |
