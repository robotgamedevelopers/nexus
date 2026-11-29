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
| `pending` | adapted | nexus_bus_status pending | Current conversation | tests/store/durable_test.cpp |
| `send` | adapted | nexus_bus_send; caller identity and recipient session are server-bound | Addressed AI and receiving session | drivers/claude/test/unit/driver.test.ts |
| `show agents` | adapted | nexus_bus_status show agents | Current conversation | tests/store/durable_test.cpp |
| `show codex-agents` | adapted | nexus_bus_status show codex-agents | Current conversation | tests/store/durable_test.cpp |
| `show codex-wake` | adapted | nexus_bus_status show codex-wake | Current conversation | tests/store/durable_test.cpp |
| `who` | adapted | nexus_bus_status who | Configured Nexus AI roster | tests/store/durable_test.cpp |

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
| `friend add` | available | nexus_config friend add | Nexus fleet records; explicit config.friend.add capability | tests/driver/config_package.py |
| `friend list` | available | nexus_config friend list | Nexus fleet records | tests/driver/config_package.py |
| `friend remove` | available | nexus_config friend remove | Nexus fleet records; explicit config.friend.remove capability | tests/driver/config_package.py |
| `friend set` | available | nexus_config friend set | Nexus fleet records; explicit config.friend.set capability | tests/driver/config_package.py |
| `friend show` | available | nexus_config friend show | Nexus fleet records | tests/driver/config_package.py |
| `friend watch` | adapted | nexus_config friend watch with a resumable revision cursor | Nexus fleet records | tests/driver/config_package.py |
| `harness add` | available | nexus_config harness add | Nexus fleet records; explicit config.harness.add capability | tests/driver/config_package.py |
| `harness list` | available | nexus_config harness list | Nexus fleet records | tests/driver/config_package.py |
| `harness remove` | available | nexus_config harness remove | Nexus fleet records; explicit config.harness.remove capability | tests/driver/config_package.py |
| `harness set` | available | nexus_config harness set | Nexus fleet records; explicit config.harness.set capability | tests/driver/config_package.py |
| `harness show` | available | nexus_config harness show | Nexus fleet records | tests/driver/config_package.py |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `history` | available | nexus_config history | Nexus fleet records | tests/driver/config_package.py |
| `inventory` | available | nexus_config inventory | Nexus fleet records | tests/driver/config_package.py |
| `machine add` | available | nexus_config machine add | Nexus fleet records; explicit config.machine.add capability | tests/driver/config_package.py |
| `machine list` | available | nexus_config machine list | Nexus fleet records | tests/driver/config_package.py |
| `machine remove` | available | nexus_config machine remove | Nexus fleet records; explicit config.machine.remove capability | tests/driver/config_package.py |
| `machine set` | available | nexus_config machine set | Nexus fleet records; explicit config.machine.set capability | tests/driver/config_package.py |
| `machine show` | available | nexus_config machine show | Nexus fleet records | tests/driver/config_package.py |
| `model add` | available | nexus_config model add | Nexus fleet records; explicit config.model.add capability | tests/driver/config_package.py |
| `model list` | available | nexus_config model list | Nexus fleet records | tests/driver/config_package.py |
| `model remove` | available | nexus_config model remove | Nexus fleet records; explicit config.model.remove capability | tests/driver/config_package.py |
| `model set` | available | nexus_config model set | Nexus fleet records; explicit config.model.set capability | tests/driver/config_package.py |
| `model show` | available | nexus_config model show | Nexus fleet records | tests/driver/config_package.py |
| `provider add` | available | nexus_config provider add | Nexus fleet records; explicit config.provider.add capability | tests/driver/config_package.py |
| `provider list` | available | nexus_config provider list | Nexus fleet records | tests/driver/config_package.py |
| `provider remove` | available | nexus_config provider remove | Nexus fleet records; explicit config.provider.remove capability | tests/driver/config_package.py |
| `provider set` | available | nexus_config provider set | Nexus fleet records; explicit config.provider.set capability | tests/driver/config_package.py |
| `provider show` | available | nexus_config provider show | Nexus fleet records | tests/driver/config_package.py |
| `rented add` | available | nexus_config rented add | Nexus fleet records; explicit config.rented.add capability | tests/driver/config_package.py |
| `rented list` | available | nexus_config rented list | Nexus fleet records | tests/driver/config_package.py |
| `rented remove` | available | nexus_config rented remove | Nexus fleet records; explicit config.rented.remove capability | tests/driver/config_package.py |
| `rented set` | available | nexus_config rented set | Nexus fleet records; explicit config.rented.set capability | tests/driver/config_package.py |
| `rented show` | available | nexus_config rented show | Nexus fleet records | tests/driver/config_package.py |
| `schema` | available | nexus_tools schema (upstream reference SQL) | Read-only bundled data | tools/toolkit/check_ports.py |
| `service add` | available | nexus_config service add | Nexus fleet records; explicit config.service.add capability | tests/driver/config_package.py |
| `service list` | available | nexus_config service list | Nexus fleet records | tests/driver/config_package.py |
| `service remove` | available | nexus_config service remove | Nexus fleet records; explicit config.service.remove capability | tests/driver/config_package.py |
| `service set` | available | nexus_config service set | Nexus fleet records; explicit config.service.set capability | tests/driver/config_package.py |
| `service show` | available | nexus_config service show | Nexus fleet records | tests/driver/config_package.py |

## nova-fleet

| Upstream verb | Status | Nexus operation | Scope | Evidence |
| --- | --- | --- | --- | --- |
| `audit` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `check` | adapted | nexus_tools check fleet | Checks the packaged controller; no connection to hosts | tests/driver/fleet_package.py |
| `ci-rules` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `commit-guard` | adapted | nexus_config fleet commit-guard | Current project, one commit or explicit range, operator rules | tests/driver/config_package.py |
| `github-runners` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `health` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `help` | available | nexus_tools help | Read-only bundled data | tools/toolkit/check_ports.py |
| `install` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `join` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `netwatch` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `plays` | available | nexus_tools plays | Read-only bundled data | tools/toolkit/check_ports.py |
| `postgres` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `prompt` | adapted | nexus_tools plan; nexus_config fleet apply (fixed profile) | Explicit fleet.prompt.PROFILE grant; disposable-login apply verified | tests/driver/fleet_package.py |
| `push-guard` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `redis` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `rented` | available | nexus_config fleet rented | Read-only shared rental records | tests/driver/config_package.py |
| `runner-packages` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `sdk-toolchain` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `seat` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `secrets-refresh` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `services` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `show` | available | nexus_tools show | Read-only bundled data | tools/toolkit/check_ports.py |
| `ssh-names` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `tailscale` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |
| `up` | partial | nexus_config fleet apply (ordered up profile) | Explicit up and step grants; provider bootstrap not ported | tests/driver/fleet_package.py |
| `windows-runners` | partial | nexus_tools plan; nexus_config fleet apply (fixed profile) | Scoped profile execution; task plan tested on synthetic inventory | tests/driver/fleet_package.py |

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
