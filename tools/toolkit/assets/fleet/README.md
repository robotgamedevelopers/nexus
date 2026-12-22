# nova-fleet

nova-fleet puts the same software on every machine you own. It is the fleet's Ansible plays in one binary: the
plays, roles, templates and defaults are embedded, a run extracts them to a private temporary directory, points
`ansible-playbook` at your inventory (`nova-config inventory` unless you name another) and exits 0 when it passed,
1 when it failed (ansible-playbook's own status named on stderr) or matched no host, 2 when it could not run.

Use the release selected in the [installation guide](../../docs/README.md#install-one-tool)
as `NOVA_TOOLS_VERSION`; replace `<machine>` with a name from your inventory.

```sh
nova-fleet plays                                  # what is in the binary
nova-fleet show install                           # read a play before you run it
nova-fleet install --check --diff -- -e nova_tools_version="$NOVA_TOOLS_VERSION" -l <machine>
nova-fleet install -- -e nova_tools_version="$NOVA_TOOLS_VERSION" -l <machine>
```

`--check` and `--diff` may come before `--`; everything after `--` goes to `ansible-playbook` as written (`-e`, `-l`,
`-v`, `--tags`). `nova-fleet help` and `nova-fleet <play> -h` print the rest.

## Install

[Install one tool](../../docs/README.md#install-one-tool), choosing `tool=fleet`.
The [shared guide](../../docs/README.md) covers choosing tools and trying them together.
This installs the command on your control node; the `install` play deploys tools to the inventory machines.
On Windows, run it under WSL2: ansible-core has no native Windows controller.

The control machine needs ansible-core 2.16 or later on PATH (the plays turn off `ansible.builtin.command`'s expansion of environment variables in argv, `expand_argument_vars`, new in 2.16). On macOS `brew install ansible`; on Linux a venv (Debian and Ubuntu ship python3 without it, so there the
line starts `sudo apt-get update -qq && sudo apt-get install -y python3-venv && `; `nova-fleet check` prints the line for this machine, and says so when
python3 has no venv module):

```
python3 -m venv ~/.local/ansible && ~/.local/ansible/bin/pip install ansible-core
export PATH="$HOME/.local/ansible/bin:$PATH"
nova-fleet show requirements > requirements.yml && ansible-galaxy collection install -r requirements.yml
```

## Fleet with Tailscale, go!

The whole path, in order. Each step's output says what to do next.

1. `nova-fleet check` on the control node: one line per prerequisite, `CHECK OK sops 3.13.3` or `CHECK MISSING
   age-keygen: sudo apt-get update -qq && sudo apt-get install -y age` (the fix for this OS, a command pasteable as it
   stands with any reason after `#`, in paste order: `git` and `go` before the `nova-*` build lines), then the tailnet (a `CHECK NOTE` when this node is not on it: `up` joins it; on it, one `CHECK traffic <peer> tx=<GB> rx=<GB>` per peer this node has exchanged bytes with, from `tailscale status`, and `CHECK WARN traffic` for a peer over 100 GB either way: something fetches or mirrors on a clock), the secrets store, key, seat and pins,
   `TAILSCALE_API_KEY` (`--runners URL` adds `gh` and its login, `gh auth login`), and `NOVA_PG_DSN` once a fleet
   exists. Run each fix line, then `nova-fleet check` again until it ends `CHECK OK missing=0` (exit 0; 1 while
   anything is missing; the collections of `requirements.yml` count, `ansible.posix` for the push of the store). A
   green check ends `CHECK OK missing=0` and the line `next: nova-fleet up --check ...`. Every play verb runs the part of this check
   it needs (ansible-playbook, the collection, nova-config) before anything else, and refuses with the same lines.
   Tailscale, PostgreSQL, Redis and Ansible are not optional: `check` requires Tailscale and
   Ansible on this node, `up` puts PostgreSQL and Redis on the first machine and requires them after, and no variable
   of nova-fleet skips one.
   The sops it installs is the one the plays pin: one line, `nova_sops_version` in `group_vars/all.yml` (with its
   digests in `nova_sops_sha256`), sets the version for `check`'s install line and for `join` alike.
2. The one thing a human gives, once: a Tailscale API access token (admin console > Settings > Keys > Generate API
   access token), stored as `TAILSCALE_API_KEY` with the line `check` prints. Everything else in Tailscale `up` does
   with it ("tailscale" below).
3. `nova-fleet up --check ...` with your machines, then `nova-fleet up ...` ("up" below).

```
nova-fleet check
nova-fleet up --check --tools "$NOVA_TOOLS_VERSION" store-1=203.0.113.7 web-1=203.0.113.8
nova-fleet up --tools "$NOVA_TOOLS_VERSION" store-1=203.0.113.7 web-1=203.0.113.8
```

The addresses here are placeholders (RFC 5737 documentation addresses, which answer nothing): put your own machines'
in their place.

## up

`nova-fleet up` takes a fleet from nothing to running in one fixed order. Its inputs are only what you have: the
machines' ssh addresses, the Tailscale API access token in your seat, and, for runners, the repository or organization.
`--grant NAME[,NAME]` names the values each machine's seat is granted (default `NOVA_BUS_PASSWORD`, the one its
services and nova-bus open). After `--`, `-e name=value` pairs reach every play (a variable `up` sets itself, or one
that would skip Tailscale, PostgreSQL, Redis or Ansible, is refused).

```
nova-fleet up --check --tools "$NOVA_TOOLS_VERSION" store-1=203.0.113.7 web-1=203.0.113.8 mac-1=mac-1.local/darwin/arm64
nova-fleet up --tools "$NOVA_TOOLS_VERSION" --runners https://github.com/OWNER/REPO store-1=203.0.113.7 web-1=203.0.113.8
nova-fleet up --tools "$NOVA_TOOLS_VERSION" store-1=203.0.113.7 -- -e nova_pg_version=17
```

(203.0.113.x are placeholder addresses; use your own.)

**What is yours, once, before the first run:**

1. The Tailscale account, and an API access token from it ("tailscale" below: what is yours, once).
2. The control node: ansible-core, `nova-config`, `nova-secrets`, `nova-bus`, `tailscale` (`up` joins it to the
   tailnet and tags it `tag:control`), `psql`, `git`, `gpg`, `sops`, `age`, `age-keygen`, `rsync` and `ssh` on PATH (`gh` too for runners, logged in with `gh auth login`;
   `nova-fleet check` lists what is missing with the line that installs it); a secrets store with this node's seat
   and its pins outside it ([cmd/nova-secrets/README.md](../nova-secrets/README.md)): `NOVA_SECRETS_STORE`, `NOVA_SECRETS_KEY`,
   `NOVA_SECRETS_SEAT` and `NOVA_SECRETS_PINS`, each defaulting as nova-secrets does (`~/.config/nova-secrets/store`,
   `~/.config/nova-secrets/<short hostname>.key`, `~/.config/nova-secrets/pins`, the short hostname). `check` and
   `up` use the same defaults and put them in the environment of what they run; a node laid out that way gets no
   store, key, seat or pins line, and a fresh node with none of them gets none either: the next step makes them.
3. The token in the seat: `nova-secrets set TAILSCALE_API_KEY` (it asks; paste the token, one line
   `tskey-api-...`, and press enter). On a fresh node it first makes the store, a recovery key, this node's key, the
   pins and the seat, and says to back up the recovery key. It expires (90 days by default): a run with an expired one stops at the tailnet step with
   `HTTP 401: TAILSCALE_API_KEY was refused; ...` and the line that makes a new one.
4. Each Linux machine reachable over ssh at its address as the first login its provider gives, and its host key
   already in this node's `known_hosts` (ssh to it once by hand; `up` prompts for nothing). The first login is
   `root` unless `--first-login <login>` names another for every machine, or `<name>=<login>@<address>` for one
   (`ubuntu`, `debian`, `ec2-user`, `admin`: a login other than root must sudo without a password, which `up` checks
   before any play). Its key is ssh's own (the control node's key, or the agent's) unless `--first-key <file>`
   names one. `join` makes the fleet's login (`--user`, default `nova`) through it, and from then on nothing uses
   the first login or its key. A Mac: its login and
   passwordless sudo set up at its console, and the Tailscale app's VPN approved once. Once a machine is on the
   tailnet, `up` reaches it as its login at its tailnet name, by the control node's key (`join` authorizes it) and
   with the host key the `tailscale` play pinned for that name in `known_hosts` (a machine that still serves
   Tailscale SSH publishes its keys in `tailscale status`, and `up` pins those too: `UP HOSTKEY <machine> OK
   pinned=<n>`); it never turns host key checking off.

**The order.** On a new fleet the first machine named holds the fleet's stores; on a fleet that exists, the store
machine is the one nova-config's rows say ("Adding a machine" below). Nothing here is a choice to make again:

| # | Step | What runs | Why here |
|---|---|---|---|
| 1 | control | `nova-fleet check`: every helper (with `--runners`, `gh` and its login), the store, key, seat and pins, `TAILSCALE_API_KEY` read from the seat, `NOVA_PG_DSN` when a fleet exists; anything missing stops the run with its fix line | a run never starts that a missing secret would stop later |
| 2 | tailnet | through the Tailscale API v2 with `TAILSCALE_API_KEY` as Bearer auth (`cmd/nova-fleet/tailnet.go`): `GET /tailnet/-/acl` (HuJSON, its ETag); when its meaning differs from the fleet's file (`nova-fleet show tailscale-acl`, comments and layout aside) the policy is REPLACED, whole, with the file (`POST` with `If-Match`; a 412 reads again and retries once; never a merge, so the console's default allow-all cannot survive); this node joined with a minted `tag:control` key when it is not on the tailnet (then approved, `POST /device/<id>/authorized`), else its tags set to exactly `tag:control`; each machine on the tailnet (the one peer whose MagicDNS label is its name; two such peers are refused) given exactly `tag:runner` (up makes workers only; any other tag, the retired `tag:nova` among them, is dropped); a machine that is this node itself (`tailscale status` Self, by the same label) gets neither; for each machine not on it, `POST /tailnet/-/keys` mints a single-use (not reusable), non-ephemeral, pre-authorized `tag:runner` key good for 10 minutes, held in memory and given only to that machine's play as `NOVA_FLEET_AUTHKEY` in its environment (a name of up's own: `nova-secrets exec` drops every inherited name its seat holds, and a seat may hold a `TAILSCALE_AUTHKEY`). Receipt `UP TAILNET OK policy=<replaced\|unchanged> control=<tagged\|already\|joined> keys=<n minted> retagged=<n>`; under `--check`, `UP TAILNET WOULD policy=would-replace ...` after GETs only | the tags exist before a device carries one, and the keys before any join |
| 3 | reach | one `ssh -o BatchMode=yes ... true` per machine: as its login at its tailnet name once it has a row (join closed the address given then), else as its first login at the address given (with `-i <file> -o IdentitiesOnly=yes` under `--first-key`), and a first login other than root must answer `sudo -n true`; `UP REACH <machine> OK <who>@<where>` | a run never starts a play on a machine it cannot reach, or one whose first login cannot make the fleet's login |
| 4 | first | on a new fleet's first machine, from a hand inventory: `tailscale` (no address recorded, firewall later), then `postgres` (nova-config's roles, grants and tables, loaded on the machine as `nova_admin`) and `redis`, their passwords sealed into your seat as `NOVA_PG_PASSWORD` and `NOVA_BUS_PASSWORD` | nova-config's rows live in this PostgreSQL, so it comes before any row |
| 5 | join | `join` for each machine (`services,bench` for the first; the others `bench`; `runner` with `--runners`): its row, its login with passwordless sudo, its tailnet name and host key, its firewall, its seat; with `--runners`, a row that lacks the `runner` role gets it (`UP ROLE <machine> OK runner`). This node itself, named as a machine, is skipped (`UP JOIN <machine> SKIPPED this control node ...`): join's peer check cannot see the node it runs on, so its row must exist already (else the run stops with the `nova-config machine add` line) | the store exists now |
| 6 | grant | `nova-secrets grant <--grant names> --to <machine> --pub <its seat key>` for each machine but this control node (its own seat holds the values; `UP GRANT <machine> SKIPPED`): the values written to that seat's grants file, encrypted to the seat's key (read from the machine over the tailnet with `age-keygen -y`, found in `nova_bin_dir` when `-- -e nova_bin_dir=...` sets it, then `~/.local/bin`; public half only, and pinned in `NOVA_SECRETS_PINS`) and the recovery key; your seat is never a recipient ([secrets guide](../nova-secrets/README.md)) | the seats exist now |
| 7 | store | `git push` of your secrets store to its upstream, if it has one (else a NOTE): a copy off this node; the machines never read it. When the upstream refuses the push (`[remote rejected]`: a protected branch that takes changes only through a pull request), the commits are pushed to the branch `nova-fleet-up/<short commit>` instead, `UP STORE PUSH REFUSED: <upstream> is protected (...); pushed branch <name>; open a PR from it` is printed, the run goes on, and it exits 1 (`UP STORE FAILED`) at the end; open and merge that PR. Any other push failure stops the run here | |
| 8 | refresh | `secrets-refresh` with `nova_seal_store` set to your clone: the encrypted store pushed over the tailnet with rsync to `~/.local/share/nova/secrets/` on each machine (no `.git`, stale files deleted, 0700/0600) | each seat opens what step 6 granted; a rerun of `up`, or `nova-fleet secrets-refresh -- -e nova_seal_store=S`, pushes again |
| 9 | health | `health` on every machine of the bench, runner and services groups (Linux; a Mac is skipped) | the guards are in place before anything long-running starts |
| 10 | tools | `install` on every machine of the bench, runner and services groups, from the release `--tools vX.Y.Z` or a local build `--tools DIR`; a machine with no role (a seat only) gets no software | the services run these binaries |
| 11 | services | `services` | each seat holds its granted values now |
| 12 | windows-runners | `windows-runners`: on each WSL machine, the keepalive, the `SYSTEM` self-heal watchdog, unattended Windows power/crash/Tailscale settings, out-of-band Windows OpenSSH (off by default), and any `windows_runners` on its record (other Linux and macOS machines skip the WSL steps) | `nova-secrets` and the seat's store are already in place for any `windows_admin_runners` |
| 13 | runners | `github-runners` on every machine named except this control node, `--runner-count` per machine (default `cores`: one per `github_runner_cores_per_runner`, 4, cores, at least 1) (only with `--runners`; with only this control node named, no runner is registered and the step fails); the play asks GitHub for its token with this node's `gh` login | |
| 14 | bus | `nova-bus who` over the store machine's Redis with the fleet's `NOVA_BUS_PASSWORD`; it names no inbox and sends nothing as a person (receipt `UP BUS OK <redis> present=<n>`) | the fleet is reached end to end |

Each play prints its own receipts; each step adds `UP <step> OK` (or `WOULD-...` under `--check`), and the run ends
with one line per machine, `UP MACHINE <name> OK address=<address> steps=<the steps it passed>`, and on a new fleet
`UP DONE` and the line `next: export NOVA_PG_DSN=...`, which the next `up` and nova-config read the fleet from. A failed step
prints `UP <step> FAILED exit=<n>` (n is ansible-playbook's status, or the failed command's) and `up` exits 1; every
step is idempotent, so the same command resumes. Exit 2 means it could not run (a refusal, a missing prerequisite).

**--check** runs every step under `ansible-playbook --check --diff` and reads the secrets all the same. On a new
fleet a check cannot put the first machine on the tailnet, so PostgreSQL, Redis and every step after them cannot be
checked against anything: they are named (`UP FIRST postgres, redis WOULD-RUN (check: the machine is not on the
tailnet yet)`, `UP JOIN WOULD-RUN ...`), never reported green. A machine that answers no ssh is `UP <machine>
UNREACHABLE <what was tried>`; the later steps are still named for the others, and the check ends `UP CHECK FAILED
unreachable=<n>`, exit 1. The grant step reads the `--grant` values from your seat and prints `UP GRANT <machine>
WOULD-GRANT <names>`; a value it cannot read stops it with the read's reason. Nothing is pushed, applied, granted or
sent under `--check`; the one thing it writes on this node is a host key pin.

A machine's seat holds no values until they are granted to it: join's bus check on a new machine is a `NOTE` until
step 6 has granted `NOVA_BUS_PASSWORD` and step 8 has pushed it.

**Adding a machine.** A fleet that exists is read from nova-config, never guessed from the command line: export
`NOVA_PG_DSN` (the line `up` printed, `postgres://nova_config@<store machine>:5432/nova`; `check` notes it once your
seat holds `NOVA_PG_PASSWORD`), then name the new machines, and the ones you want converged again if you like. A
first run that stopped after PostgreSQL resumes without it: the first machine named is the store `up` made, and its
rows are read from there.

```
export NOVA_PG_DSN=postgres://nova_config@store-1.<tailnet>.ts.net:5432/nova
nova-fleet up --check --tools "$NOVA_TOOLS_VERSION" web-2=203.0.113.9
nova-fleet up --tools "$NOVA_TOOLS_VERSION" web-2=203.0.113.9
```

The store machine is the row with the role `services`; no machine named becomes "first", and PostgreSQL and Redis are
not installed again. A machine with a row is reached as its row's user at its row's address, and `join` runs its
login play not at all (its login exists, and the policy lets no one in as root over the tailnet); a machine without one is
reached as its first login at the address given, as on the first run:

```
nova-fleet up --tools "$NOVA_TOOLS_VERSION" --first-login ubuntu --first-key ~/.ssh/provider_key web-2=203.0.113.9
nova-fleet up --tools "$NOVA_TOOLS_VERSION" web-2=ubuntu@203.0.113.9 web-3=203.0.113.10
```

A machine that answers nowhere stops the run before any play, naming what was tried and the fix:
`nova-fleet up: web-2 does not answer ssh: ... (tried root@203.0.113.9); run: ssh root@203.0.113.9 true  # a provider
whose first login is not root: --first-login <login> or web-2=<login>@203.0.113.9, and --first-key <file> for its key`.
A first login that answers and cannot sudo without a password stops it too, under `--check` as well:
`nova-fleet up: web-2 answers ssh as ubuntu at 203.0.113.9, and ubuntu cannot sudo without a password (...): join
makes the fleet's login through it; run: ssh -t ubuntu@203.0.113.9 sudo visudo -f /etc/sudoers.d/90-ubuntu  # the one
line: ubuntu ALL=(ALL) NOPASSWD:ALL`.

## Rented machines

A box rented by the hour is a `rented` row of the record (cmd/nova-config/README.md, "Rented boxes"), in a table no
play reads, so an `aws` box (ssh from the control node only) is never in an inventory: what it is for, who rented it and when, when it is to be returned, its id at the provider and its hourly price with
where the price came from. `rented` lists them from the record, so none bills unseen:

```sh
nova-secrets exec --only NOVA_PG_PASSWORD -- nova-fleet rented
```

```text
RENTED spill-1 provider=aws id=i-0abc market=spot age=1h30m rate=0.60 price_from=provider cost=0.90 return_by=2026-11-13T09:00:00Z purpose="load rows"
RENTED bench-x provider=latitude id=sv_1 market=- age=3h00m rate=4.06 price_from=recalled cost=12.18 return_by=2026-11-13T04:00:00Z PAST purpose="XDP pair"
RENTED virtualgo provider=hetzner id=12345678 market=- age=2h00m rate=0.016 price_from=recalled cost=0.03 return_by=- purpose="Virtual Go game backend"
RENTED TOTAL machines=3 rate=4.676 cost=13.11 unknown=0 past=1
```

`cost` is the hourly price times the hours since `rented_at` (a stopped box bills less: its disk only); `cost=unknown`
is a box with no price or no `rented_at`, left out of the total and counted in `unknown`; `price_from=recalled` is a price not read from the provider; `PAST`
marks a box kept beyond its `return_by`. A `hetzner` box (Hetzner Cloud, billed by the hour up to a monthly cap, its
`rate` still dollars an hour) kept standing has no `return_by` (`return_by=-`) and is never `PAST`, here or in the
`health` play's `RENTED-PAST` lines. A record with its `closed` line written is a returned box: no `rented` verb
lists, counts, checks, reaps or renews it. `--json` prints the same as one object, `{"machines": [...], "total":
{...}}`. A record that cannot be read is one line naming nova-config's own error; a nova-config on PATH older than the
rented rows has no `rented` verb, and its refusal is passed on, never read as a fleet with none rented.

### Return by the clock: check, reap, renew

A rented box is a lease: `reap` returns it at its `return_by` unless someone `renew`s it first, and `check` finds
what bills with no record. Both read the record and the machine rows through nova-config, and list the vendors whose
key is in the environment: `aws` (`AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY`; every region EC2 says is enabled:
instances, Elastic IPs attached or not, volumes, the account's snapshots and images, spot fleets and spot requests),
`hetzner` (`HETZNER_CLOUD_TOKEN`: Hetzner Cloud servers and primary IPs) and `latitude` (`LATITUDE_API_KEY`:
servers). `check` only reads; give it read-only keys where the vendor has them. `--aws-skip-region <r,r>` leaves out an
enabled region whose endpoint cannot be reached: each is a `RENTED SKIPPED` line on every run, nothing there is proven
clean, and a record naming a handle there is not matched.

```sh
nova-secrets exec --only NOVA_PG_PASSWORD,AWS_ACCESS_KEY_ID,AWS_SECRET_ACCESS_KEY,HETZNER_CLOUD_TOKEN -- nova-fleet rented check
nova-secrets exec --only NOVA_PG_PASSWORD,AWS_ACCESS_KEY_ID,AWS_SECRET_ACCESS_KEY,HETZNER_CLOUD_TOKEN -- nova-fleet rented reap --dry-run
nova-secrets exec --only NOVA_PG_PASSWORD -- nova-fleet rented renew bench-1 --until +12h --why 'the load test runs overnight'
```

```text
RENTED PAST bench-1 provider=aws id=i-0bench overdue=1h30m return_by=2026-11-13T09:00:00Z rate=0.5 usd/h cost=1.00 cost_past_due=0.75 purpose="bench"
RENTED DUE spill-h provider=hetzner id=101 in=3h00m return_by=2026-11-13T12:00:00Z rate=0.008 usd/h: it is returned then unless renewed: nova-fleet rented renew spill-h --until <time> --why <reason>
RENTED ORPHAN aws eip eipalloc-0orphan region=us-east-1 name=- state=unattached rate=0.005 usd/h (3.65 usd/mo) age=-: no record names it; name it in its record (nova-config rented set <name> --resources <ids>) or delete it at aws
RENTED GONE gone-1 aws i-0dead region=us-east-1: the record names it and aws lists none; once it is returned, clear it from the record: nova-config rented set gone-1 (--provider_id '' | --spot_request '' | --resources <the rest>)
RENTED STANDING bench-image aws image ami-0bench region=us-east-1 rate=0 usd/h (0.00 usd/mo) reason="the bench image, kept for the next bench"
RENTED CHECK findings=4 records=5 resources=14 standing=1 vendors=aws,hetzner at=2026-11-13T10:30:00Z
```

- **check** finds, on the record's clock: a box past its `return_by` (`PAST`: how far, its cost since), one due within
  12 hours and again within one (`DUE`, naming the renew command), and one with neither `return_by` nor `standing`
  (`NO-RETURN-BY`). At the vendors: whatever bills and no record accounts for (`ORPHAN`, with its rate an hour and a
  month and its age), a record's handle the vendor lists no more (`GONE`), a listing that failed (`UNLISTED`: nothing
  there is proven clean) and a record at a vendor whose key was not given (`UNVERIFIED`). A resource is accounted for
  when a record names it (`provider_id`, `spot_request`, `resources`), when it is a fleet machine (a server whose name
  or public address is a machine row's), or when it belongs to one that is: a volume on a named instance, an instance
  of a named spot fleet, a primary IP on a matched server, a snapshot of a named image. An Elastic IP is accounted for
  only by name: it bills alone once its instance goes. A resource kept on purpose is a record with `standing` (a
  bench image and its snapshot); its lines are `STANDING`, never findings. AWS's rates are its us-east-1 list prices
  (an instance's is the record's `price`); Hetzner's are its own, in euros.
- **reap** returns every record past its `return_by` that is not `standing`: exactly the handles the record names,
  each matched to one listed resource by id, by the record's `region` and by name (a server's name, an instance's
  `Name` tag, is the record's), never a fleet machine's or one another record names. An instance is terminated, an
  Elastic IP disassociated and released, a volume or snapshot deleted, an image deregistered, a spot fleet cancelled
  with its instances, a spot request cancelled, a Hetzner server or primary IP and a Latitude server deleted. A volume
  or primary IP still on the record's own box waits for it to let go: the run lists again every 30 seconds, ten
  times at most, and the next run goes on. Once nothing the record names is listed, its `closed` line (when, and the
  final cost) is written, its handles cleared and the record removed; the history keeps it. A handle it cannot match
  exactly is `UNMATCHED` and never touched; a refused return is `RETURN-FAILED`; both keep the record. `--dry-run`
  returns nothing and prints `WOULD-RETURN`.
- **renew** moves `return_by` later (`--until` an RFC 3339 time, or `+12h`) and writes `renewal`: who (`--by`, default
  `NOVA_ACTOR`, else the login), when, why, and the old and new times; a standing record, a time not after now and a
  record that does not exist are refused.

**Alerts.** `--mail-to a,b --mail-from <address> --smtp <host:port> --smtp-password-env <NAME> --state <file>` (all
or none) mails the findings through a submission server, STARTTLS required, logged in as `--mail-from`: each finding
when first seen and again every 6 hours while it lasts, then one `CLEARED` mail once it is gone; a reap's `RETURNED`
lines are mailed once. `--state` is where what was mailed is kept between runs. A mail that cannot be sent exits 2
and keeps the state, so the next run sends it.

**Scheduled.** A `service` row with `every 3600` on an always-on machine runs both each hour, its keys handed by its
seat (`services`): `nova-fleet rented reap <mail flags> --state <reap state>; nova-fleet rented check <mail flags>
--state <check state>`. Exit: 0 clean, 1 findings, 2 could not run.

## Commit guard

`commit-guard` refuses a commit an AI made under a person's identity: its author or committer address is one the
rules guard (or a `Co-authored-by` trailer names that address), and its message carries an AI marker. The person's own
commits, with no marker, pass, and so does every commit under any other identity. It lists the commits with
`git rev-list` and reads each raw object with `git cat-file --batch`, never `git log`'s formatting, which re-encodes a
commit from its `encoding` header (under IBM037 `%ae` comes back empty); a commit whose headers do not parse (a second
author or committer line, two mails in one, an encoding other than UTF-8) is refused. It runs wherever git does, with
no store:

```sh
nova-fleet commit-guard --rules ~/.config/nova-fleet/commit-guard origin/main..HEAD
```

The rules file holds one rule a line, `#` a comment, at least one of each kind, both compared without case:

```text
person alice@example.com
marker Co-Authored-By: Claude
marker Generated with [Claude Code]
```

A `marker` matches a message line that holds its text anywhere. Each refused commit is one line on stderr, then exit 1:

```text
nova-fleet commit-guard: commit <sha> (author <name> <address>, committer <name> <address>) carries the AI marker "<line>" under a guarded address; amend it as the seat's own identity (git config user.email <the seat's address>), run: git rebase --exec 'git commit --amend --no-edit --reset-author' <sha>~1
```

A root commit's rebase is `--root`. The rebase resets the author of every later commit too, which is right for a
seat's own branch; the commit at `HEAD` alone needs only `git commit --amend --no-edit
--reset-author`, run with the seat's own `user.email`. Otherwise it prints `COMMIT-GUARD OK commits=<n>`, exit 0. Exit 2
is rules missing or malformed, a bad argument or a failed `git log`, named on one line.

`--pre-push <remote> [<url>]` is the form a pre-push hook runs: it reads the hook's stdin lines and checks what the push
sends, each pushed commit less what the remote's old commit or any remote-tracking branch reaches (a deletion sends
nothing). It reads commits with `git --no-replace-objects`, so a local replacement cannot hide what is pushed. The `push-guard` play installs that hook for each seat login. For a repository on GitHub, the reusable
workflow `.github/workflows/commit-guard.yml` of nova-tools runs it over a pull request's commits (a merge group's, or a
push's), built from the nova-tools commit it is called at:

```yaml
on: [pull_request, merge_group]
jobs:
  commit-guard:
    uses: mas-bandwidth/nova-tools/.github/workflows/commit-guard.yml@<tag>
```

Its inputs are `rules` (the rules file's text; empty reads the caller's configuration variable
`NOVA_COMMIT_GUARD_RULES`, so an organization variable keeps one copy), `range` (empty is what the event brings) and
`runs-on` (JSON, default `"ubuntu-latest"`). With no rules the job fails.

## The plays

| Play | Purpose | Needs |
|---|---|---|
| `admin-login` | the record's login loses root: proven first that the machine's admin login (its row's `admin`) reaches root from the control node, then every sudoers rule and privileged group that lets the login act as root without a password is removed, each kept for the rollback (Linux machines whose row names an admin login; a runner still running as the login stops it, WSL with interop on is left) | `nova_admin_strip_logins` (default the row's user; `<login>:nopasswd`), `nova_admin_login_rollback`, `nova_admin_login_runners_ok` |
| `ai-logins` | one login per AI on every Linux machine: its own group, a 0700 home, its own public keys alone; `NOPASSWD` sudo only for the entries marked `sudo`, every other login in no privileged group and refused by sudo (all Linux machines but those of `nova_ai_logins_never`, default `virtualgo` and `uptime`, where any AI login present fails the run; on WSL only the sudo logins) | `nova_ai_logins` (`-e @<vars file>`), `nova_ai_logins_never` |
| `audit` | every Linux bench and runner checked against `runner-requirements.tsv`, as the login CI jobs run as; read-only, a machine with a gap fails naming it | nothing; `-l` the machines |
| `ci-rules` | the CI rules on every GitHub Actions runner a machine runs, whoever registered it (bench, runner and services groups) | nothing; `-l` the machines |
| `forgejo-runners` | Install one Forgejo Actions runner on a selected Linux runner host | One host, one instance alias, a pinned release and a private enrolled configuration on that host |
| `github-runners` | GitHub Actions runners on every machine of the runner group, as its record's runner_scopes name them | the machine records' `runner_scopes` (or `github_runner_url`, `github_runner_scope` for one url); `gh` on the control node logged in with admin on each repository or organization |
| `health` | guards that let a Linux machine get itself out of trouble, a disk report and clean, and a Mac's Go build cache trim (bench, runner and services groups); each machine's last housekeeping run, and the rented boxes past due and unattached volumes (the control node, read only) | nothing; `NOVA_PG_PASSWORD` and the AWS keys for the cost lines |
| `install` | install one nova-tools release, by tag, on the machines named (bench, runner and services groups) | `nova_tools_version` (a tag `vX.Y.Z`; no default) |
| `nexus-bwrap-apparmor` | an AppArmor profile for each runner's own nexus bubblewrap (`~ghrunner/.cache/nexus-ci/<runner>/sandbox-build/sandbox/bwrap/bwrap`), allowing user namespaces for that one path and nothing else, so the Claude driver's token wall runs on Ubuntu runners whose login has no sudo (runner group) | nothing; `-l` the machines |
| `netwatch` | a Linux machine that loses its network or the tailnet recovers by itself, and a hung one resets (bench, runner and services groups) | nothing; `-l` the machines |
| `join` | a new machine joins the fleet: its row, its login, the tailnet, the tools a seat needs, its seat | the machine as the argument; its row's fields; `NOVA_PG_DSN` and `NOVA_PG_PASSWORD` in the environment, and `NOVA_FLEET_AUTHKEY` (`up` mints it) or `TAILSCALE_AUTHKEY` for a machine not on the tailnet |
| `postgres` | the PostgreSQL nova-config keeps the fleet in, on each machine of the services group | `nova_seal_*` to seal its password |
| `prompt` | each login's shell prompt, the networknext relay prompt: `<machine> [<linux|mac|wsl2>]` in cyan, then the directory and `#`; a managed block in `~/.bashrc`, and `~/.zshrc` for a zsh login (all machines) | nothing |
| `push-guard` | each seat login's git pre-push hook, so a push sending a commit an AI made under a guarded person's address is refused (`commit-guard`); the repository's own hooks still run (bench, runner and services groups, but `nova_push_guard_skip`) | `nova_push_guard_people`, `nova_push_guard_markers` (`-e @<vars file>`); `nova-fleet` with `commit-guard` on each machine (`install`) |
| `redis` | the Redis nova-bus talks to, on each machine of the services group | `nova_seal_*` to seal its password |
| `runner-packages` | the packages a CI runner's tests need, from `nova_runner_packages` (a CI toolchain by default), on each machine of the bench and runner groups (a sprint card's gate needs what a CI job needs); packages only, nothing started. `join` runs it for a bench or runner | nothing; `-l` the machines |
| `sdk-toolchain` | the pinned language toolchains in each bench and runner login's `~/sdk` (Go, Node, Dart, Erlang/Elixir, Java, .NET 10 and 8, linters, fuzzers, provers), Rust through a pinned rustup; as the login, only what is missing. `join` runs it for a bench or runner | nothing; `-l` the machines |
| `trial-assets` | what schema's benchmark trial walls read on each bench: `~/schema-referee` (the private schema-referee repository at a commit, copied out from the control node, mode 0700) and, in the login's SDK, an offline Go module cache and a coursier cache (exactly its lock's artifacts, each by SHA-256) for schema (bench group) | `nova_schema_referee_ref` and `nova_schema_ref` (each a 40-hex commit; no default) unless `nova_trial_parts=coursier`; `gh` on the control node logged in with read access to both repositories; `sdk-toolchain` run first |
| `seat` | each machine's seat in the secrets store (all machines but plain Windows and managed ones) | `nova_seal_store` |
| `security-check` | an hourly read-only check on every Linux machine: post-quantum keys only in every authorized_keys file, the main sshd (and that it takes the post-quantum key type) and the recovery sshd, logins and sudoers files, public listeners and the firewall, against the expected values given; a status file, an optional push to Gatus, and a red machine fails by name (all machines; a Mac is skipped) | `nova_security_check_expect` (`-e @<vars file>`); for the push, `nova_security_check_push_url` and its key in the environment |
| `secrets-refresh` | the control node's encrypted store pushed to every machine (but plain Windows and managed ones) with `ansible.posix.synchronize` (`verify_host: true`, no `.git`, stale files deleted, 0700/0600); no machine runs a timer (pull mode is retired; one left is removed) | `nova_seal_store` (the control node's clone) to push |
| `services` | one supervised unit per service record, on the machine the record names (bench, runner and services groups) | the inventory's `nova_services` |
| `ssh-names` | `ssh <machine>` by its tailnet name: each login's ssh config and the fleet's host keys from the record, then every machine-to-machine login checked refused and the control node's checked open (all machines; one asleep or away is reported offline) | nothing |
| `openssh` | a Linux machine's sshd and ssh client moved to a verified OpenSSH build (`nova_openssh_version`, under `/opt/nova`) that takes post-quantum user keys, beside the distro's (kept as the rollback): proven on a second listener, then switched on its ssh port (`ansible_port`, default 22) under a dead-man's switch and proven again (all Linux machines, WSL host and guest distros included with `-e nova_openssh_wsl=true`, control node and Macs left) | Rowan's post-quantum identity in the control node's nova-secrets (`nova_openssh_proof_*`) |
| `sshd` | sshd's key exchange post-quantum only (ML-KEM and sntrup761 hybrids) and 256-bit ciphers, each machine checked on a fresh connection from the control node and rolled back if it fails (all machines but the control node unless named) | nothing |
| `windows-runners` | a WSL machine held running from boot with its `SYSTEM` self-heal watchdog, unattended Windows settings, out-of-band Windows OpenSSH, and any Windows-side GitHub Actions runners | the record's `windows_runners` and `windows_admin_runners`; `gh` on the control node logged in with admin on each repository or organization; each admin runner's password in the machine's seat |
| `trial-users` | one unprivileged trial user per nova-reserve slot on each Linux bench `trial_users_hosts` names (`trial1`..`trialN`, a scratch, input and output directory each, hard limits), root's `nova-sandbox` from the release, `nova-trial-reset` and the pinned opencode (`/opt/nova/trial/bin/opencode`, the trial's harness), and a sudoers rule that lets the login run that `nova-sandbox` as them, only with `--system-roots minimal --net-deny`, and `nova-trial-reset` as root (bench group; `-l` required) | `trial_users_hosts`, `nova_tools_version`, `nova_reserve_slots`, `trial_users_logins` |
| `ai-users-macos` | each AI its own hidden, password-less, non-admin user on every Mac (`stella`, `johnny`, `emma`, `alex`, `aurora`, uid = gid 451..455, a private group each, all in `nexus-ai` (gid 450) with the login), home `/Users/<name>` its own `0700`, the login's home no looser than `0750`; ssh as itself with its own key only, agent forwarding to fleet machines only and sshd forwarding an agent for the AIs only; the Nexus server's launch-as-user sudo rule (`/etc/sudoers.d/nexus-ai`, the person runs one fixed command as each AI, never as root) and its runtime root; on the control node each AI's seat keys copied into its own `~/.config/nova-secrets` (every machine whose row is darwin) | `nova_ai_logins` (ai-logins' vars file) |
| `mail-relay` | a send-only mail relay at `/usr/sbin/sendmail` (postfix null client: no listener, one sender forced on envelope and From, only the domains listed, one recipient per message, STARTTLS and SASL to one host) and a load watch that mails through it, on each machine `nova_mail_relay` names (Linux) | `nova_mail_relay` (group_vars/all.yml); the password's variable in the environment: `nova-secrets exec --only <its secret> -- nova-fleet mail-relay -- -l <machine>` |
| `tailscale` | each machine on the tailnet, its address the MagicDNS name, its firewall closed to all but the tailnet | `TAILSCALE_AUTHKEY` in the environment for a machine not on the tailnet (`up` mints it) |

```
nova-fleet install -- -e nova_tools_version="$NOVA_TOOLS_VERSION" -l bench
nova-fleet services --check --diff
nova-fleet github-runners -- -e github_runner_url=https://github.com/OWNER/REPO -e github_runner_scope=repo
```

`nova-fleet plays` is the list in the binary you hold; `nova-fleet show <play>` prints one, and `nova-fleet show
tailscale-acl` the whole tailnet policy `up` writes. Every play is idempotent and prints one receipt line per machine; under
`--check` the receipt ends `(check: nothing changed)`. A play whose machine groups match no host (no row has the
role, or `-l` names none in them) is refused before it runs, exit 1: `nova-fleet github-runners: no host is in runner
(no machine row has that role, or -l names none in it), so the play would do nothing; run: nova-config machine set
<machine> --roles <its roles>,runner --actor <you>, then nova-fleet github-runners again`. A secret is never a variable: it reaches a run as an
environment variable from `nova-secrets exec` on the control node, and a machine only on a command's stdin, so a
play that needs one runs as `nova-secrets exec --only NAME -- nova-fleet <play> ...` (`nova-fleet up` does this
itself).

## Inventory

By default the inventory is a script in the extracted directory that execs `nova-config inventory` (found on PATH),
and `ANSIBLE_INVENTORY_UNPARSED_FAILED=true` is set so a failing script fails the run rather than reading as an
empty fleet. nova-config (`cmd/nova-config/README.md`) keeps the machines and services as rows; `nova-config inventory`
prints each machine as a host in the groups its roles name (`bench`, `runner`, `services`, so `-l bench` runs on
every bench), with its service rows as the host variable `nova_services` (always present; empty means none).

A machine whose row has no roles but `git` or `infra`, no runners, no runner_scopes and no Windows runners (and is
not a plain Windows host) is in the group `managed` (and in `git` or `infra` when its roles say so): a tailnet box with a name to ssh to and nothing more (`mail`, `web`), never a CI
runner and never a sprint worker. The worker plays never reach it (they target `bench`, `runner` and `services`), and
neither do `seat` and `secrets-refresh` (they target `all:!windows:!managed`), so it holds no seat and no copy of
the secrets store. `tailscale`, `sshd`, `openssh`, `prompt` and `ssh-names` do reach it: that is what such a machine
needs. `join` skips its seat, grant and store, and `up` refuses it.
`NOVA_FLEET_DIR` names the private directory the plays were extracted to, which nova-fleet removes on every exit (it
passes an interrupt, SIGTERM or hangup on to ansible-playbook and removes it after); a play keeps the control node's
scratch there (trial-assets).

To use your own inventory instead, name a file or script:

```
nova-fleet services --inventory ./hosts.ini --check
nova-fleet install --inventory ./my-inventory.py -- -e nova_tools_version="$NOVA_TOOLS_VERSION"
```

Any inventory works if each host that runs `services` carries `nova_services`, a list of rows: `name`, `argv` (a
list), and optionally `keys` (secret names) with `seat`, `every` (seconds), `enabled`, `env` (an object) and `log`.

## The admin login

A machine row's `admin` (`nova-config machine set <machine> --admin root`) names the login the plays log in as for a
step that needs root, so the row's `user` (the fleet's login, which runs the sprint workers, the services and the
seat, and which an AI's work can reach) needs no sudo. `nova-config inventory` gives such a Linux machine
`nova_admin_login` and `ansible_connection: nova_ssh`: `connection_plugins/nova_ssh.py`, ansible's own ssh with one
change, made per task:

| the task | logs in as | then |
|---|---|---|
| no `become` | the row's user | runs as it, as before: its home, its `systemctl --user`, its facts |
| `become` to root | the admin login | runs as root (with no sudo when the admin login is root) |
| `become_user` another login (`ghrunner`, `postgres`, a trial user) | the admin login | `sudo -u` to it |
| `become_user` the row's user | the row's user | runs as it, without sudo |

A become method other than sudo, and a machine with no admin, are plain ssh. `meta: reset_connection` stops the shared
connection of both logins. The control node's key must be in the admin login's `authorized_keys`: for root, the `sshd`
play's identities (`nova_ssh_root_identities`).

**Release order.** The `admin` column first: release nova-config with it and apply its schema (`nova-config schema`)
before any row is given `--admin`; an older nova-config neither reads nor writes the column, so it would drop the
connection change from the inventory, and the plays would then reach for the login's sudo again. The plays, with
`connection_plugins/`, ship in the same release (and in nexus's staged controller once its pin names it). Then, per
machine, `--admin` and `admin-login`.

`admin-login` takes the login's root away, one machine at a time:

```
nova-config machine set amd-3 --admin root
nova-fleet admin-login --check --diff -- -l amd-3
nova-fleet admin-login -- -l amd-3
nova-fleet admin-login -- -l amd-3 -e nova_admin_login_rollback=true   # puts back what the last change removed
```

It proves the admin login first (a fresh ssh from the control node, no agent forwarding and no shared connection,
must answer uid 0, or `sudo -n true`) and changes nothing when it does not (`ADMIN-LOGIN STOP`). It also changes
nothing while a GitHub Actions runner still runs as a login it strips (`ADMIN-LOGIN RUNNERS`: move it with
`github-runners -e github_runner_user=ghrunner` first), on WSL with interop on, where `wsl.exe -u root` makes any login
root (`ADMIN-LOGIN <machine> LEFT wsl-interop=on`), or when `/etc/sudoers` itself names the login (`ADMIN-LOGIN
STOP`). The control node is refused.

Each entry of `nova_admin_strip_logins` (default the row's user) is `<login>` or `<login>:nopasswd`:

| entry | removed | kept |
|---|---|---|
| `<login>` | each `/etc/sudoers.d` line that lets it run anything (`<login> ALL=(...) [NOPASSWD:] ALL`); every group of `nova_admin_strip_groups` (`nova_ssh_privileged_groups` less `kvm` and `render`: root, sudo, admin, wheel, adm, docker, lxd, libvirt, disk, shadow) | a rule that runs one command (`trial-users`' nova-sandbox and reset) |
| `<login>:nopasswd` | only the `NOPASSWD` lines of those; the groups that are root without a password (the list less sudo, admin and wheel) | sudo with the login's own password, and its sudo, admin and wheel groups |

The second is for a person's login that an AI can reach (`glenn` on hulk and vision:
`-e '{"nova_admin_strip_logins": ["nova", "glenn:nopasswd"]}'`); no AI holds the password. Each file is read by
visudo before it lands, and a file left with no rule goes. Before any change, the files and groups as they are go to
`nova_admin_login_backup` (`/var/lib/nova-fleet/admin-login`, root 0700): `latest/`, which the rollback restores, and
a dated copy beside it (`<UTC time>/`), kept. Then, per login, `sudo -n true` must fail, `sudo -l` must list no rule
its mode removes, it must be in none of its groups, and the admin login must answer again on a fresh connection. One
line per machine: `ADMIN-LOGIN <machine> admin=<login> proof=<uid0|sudo> removed=<file:login,...> groups=<login:group,...>
sudo-n:<login>=<yes|no> <n> rule(s) or group(s) left`. A Mac keeps its login (`LEFT`); a machine without an admin is
`NONE`. `join` refuses a row that names an admin (its step 2 gives the new login passwordless sudo, which the steps
after it need): join first, then set the admin and run `admin-login`.

**Known gaps.** Steps that run as root still trust what the login can write:

| where | what |
|---|---|
| `roles/runner-packages` (MemorySanitizer libc++) | `cmake --install` as root of a build directory the login owns |
| `openssh.yml` | sshd is built as the login, then installed and run as root |
| plays that template `nova_home` (the login's `HOME` from its facts) into a file root reads | the disk report's unit now takes the home from the passwd database; the others are not yet audited |

Until each is moved to a root-owned build or path, a login that can write those directories between the steps can
reach root through the next play run. `docs/roadmap.sexp` carries each (`admin-login-*`).

## Overriding the defaults

`group_vars/all.yml` holds generic defaults: no value names a machine, a person or a site. Put your values beside
your inventory: a host variable from the inventory, a `group_vars/<group>.yml` or `host_vars/<machine>.yml` there,
or `-e name=value` overrides them. A `group_vars/all.yml` beside the inventory does not, because the play's own is
read after it: use a group name.

```
# group_vars/bench.yml
nova_secrets_store: /srv/nova/secrets
nova_secrets_key_dir: /srv/nova/keys
nova_service_path: "{{ nova_bin_dir }}:/usr/local/bin:/usr/bin:/bin"
```

| Variable | Default |
|---|---|
| `nova_home` | the login's home |
| `nova_bin_dir` | `~/.local/bin` |
| `nova_service_path` | `<nova_bin_dir>` then the usual system directories |
| `nova_secrets_store` | `~/.local/share/nova/secrets` |
| `nova_secrets_key_dir` | `~/.config/nova-secrets` |
| `nova_sops` | `/opt/homebrew/bin/sops` on macOS, else `<nova_bin_dir>/sops` |
| `nova_launchd_domain` | `auto` (`gui`, `system`) |
| `nova_systemd_scope` | `user` (`system`) |

## install

A release is a git tag `v*` on this repository: nine binaries (nova-bus, nova-cairn, nova-config, nova-sandbox,
nova-secrets, nova-reserve, nova-fleet, nova-roadmap, nova-release) for linux/amd64, linux/arm64 and darwin/arm64, each asset
`<tool>_<tag>_<os>_<arch>`, with one `SHA256SUMS`. The play reads `SHA256SUMS`, downloads each asset and checks
its digest before putting it in place. A binary that already holds the digest is left alone, so a second run changes
nothing and `--check --diff` is clean. There is no default version, and a platform the release does not ship is
refused before anything is written.

| Variable | Default | |
|---|---|---|
| `nova_tools_version` | none, required | the tag, `vX.Y.Z` |
| `nova_tools_names` | every tool but nova-release, which goes only where releases are made (name it) | which tools to install (and which `argv[0]` services prefixes) |
| `nova_bin_dir` | `~/.local/bin` | where they go; v2 binaries replace v1's of the same name there, so a v1 sprint still running from it stops working after `up` (accepted) |
| `nova_tools_repo` | `mas-bandwidth/nova-tools` | whose release (`--repo`); `--names` is `nova_tools_names`, empty for every binary listed |
| `nova_tools_release_url` | `nova_tools_repo`'s GitHub releases | `<base>/<tag>/<asset>` |

**Another repository's release.** A dependent tool whose release is laid out the same way (assets
`<name>_<tag>_<os>_<arch>` and one `SHA256SUMS`) installs with `--repo` and `--tag`, getting every binary its
`SHA256SUMS` lists for each machine's platform unless `--names` says which, checked the same way:

```
nova-fleet install --check --repo mas-bandwidth/nova-sprint --tag v2.0.0 --names nova-sprint,nova-sprint-dash bench
```

A release from before nova-roadmap shipped has no nova-roadmap asset; install one with
`-e '{"nova_tools_names":["nova-bus","nova-cairn","nova-config","nova-sandbox","nova-secrets","nova-reserve","nova-fleet"]}'`.
A release from before nova-fleet shipped also has no nova-fleet asset; leave `"nova-fleet"` out of that list too.

**A local build.** With no release yet, or to try a change, build the binaries on the control node laid out as a
release is and install from that directory (Linux and macOS hosts; each file is checked against its `SHA256SUMS` line
before it is copied):

```
v=local; mkdir -p dist
for t in bus cairn config fleet release reserve roadmap sandbox secrets; do
  for p in linux/amd64 linux/arm64 darwin/arm64; do
    GOOS=${p%/*} GOARCH=${p#*/} CGO_ENABLED=0 go build -trimpath -o dist/nova-${t}_${v}_${p%/*}_${p#*/} ./cmd/nova-$t
  done
done
(cd dist && sha256sum nova-* > SHA256SUMS)          # macOS: shasum -a 256 nova-* > SHA256SUMS
nova-fleet install -- -e nova_tools_version=local -e nova_tools_local_dir=$PWD/dist -l <machine>
```

`nova-fleet up --tools $PWD/dist` does the same for every machine.

**The v1 gh wrapper.** A `<nova_bin_dir>/gh` that names `GH_PUSH_TOKEN` is v1's push-credential wrapper, which runs gh
under a secrets store v2 does not have, ahead of the real gh on PATH; the play removes it, with each git credential
helper entry of the login that names it (such a helper can only fail; other entries stay). Only the helpers' names are
read, never their values. Any other `gh` there is left alone.

**opencode.** After the tools, the bench group gets the opencode nova-sprint's workers run (`roles/opencode`):
`nova_opencode_version` (1.18.20; 1.x, since 2.x starts a background service on a fixed port) from sst/opencode's
release archive for the platform, checked against `nova_opencode_sha256` (the digests GitHub publishes for each asset),
unpacked as `<nova_bin_dir>/opencode.bin`, with `<nova_bin_dir>/opencode` a wrapper that sets `nova_opencode_env` and
execs it. The archive is kept in `~/.cache/nova/opencode`, so a second run downloads and changes nothing. Every service
unit's PATH starts with `nova_bin_dir` (`nova_service_path`), so a worker finds this one ahead of Homebrew's or
`/usr/local/bin`'s, which are left alone, except the hand copies of this same opencode each bench had there before the
role (`nova_opencode_hand_dir`): a file identical to the role's `opencode.bin`, or a hand wrapper with an identical
`opencode.bin` beside it, is removed. One line per machine: `OPENCODE <host> version=<v> path=<wrapper>`; a Windows
machine is skipped.

## services

One supervised unit per service row, on the machine the row names: a LaunchAgent (or LaunchDaemon) on macOS, a
systemd user unit (or system unit) on Linux, with a `.timer` beside it for a row that runs every n seconds.

```
nova-fleet services --check --diff
nova-fleet services -- -e nova_service_restart=reader
```

- The unit runs the row's `argv` exactly; if `argv[0]` is one of `nova_tools_names` it is prefixed with
  `nova_bin_dir`. `{"argv":["nova-bus","hook","--as","reader"],"env":{"NOVA_BUS_REDIS":"redis-host:6379"}}` runs
  `<nova_bin_dir>/nova-bus hook --as reader` with that variable set. `PATH` includes `nova_bin_dir`; a row's `env`
  wins over `HOME` and `PATH`. Env values are strings: write the string you mean. Output appends to the row's `log`.
- On Linux a line break in an `argv` word or an env value (a multi-line `sh -c` script) is written as systemd's C
  escape `\n` inside the quoted word, which systemd unquotes, so the program gets the text as written.
- launchd does not search `PATH`, so on macOS a bare `argv[0]` is resolved with `command -v` against the unit's
  `PATH`; not found fails the play before anything is written.
- A Linux unit sets `LimitMEMLOCK=` `nova_service_memlock` (`1G`): the kernel charges io_uring's locked pages to the
  login across all its processes, and systemd's 8 MiB default refuses concurrent rings. A user unit is held to its user
  manager's limit, which the health play sets to the same size.
- A row with a `user` (a login other than the machine's) runs as that login: a system unit in `/etc/systemd/system`
  with `User=<user>`, its `HOME` and working directory that login's home, and its output in the journal, never a file
  (systemd opens a file as root); nothing is made in that login's home. The login must exist on the machine and not
  have uid 0, the row names no `keys`, and a macOS machine takes no such row: each is refused, naming the row, before anything is written. A row that changes its
  `user` has its old unit retired from the other place.
- A row with `keys` is wrapped in `nova-secrets exec --store <store> --as <seat> --key <key_dir>/<seat>.key --sops
  <sops> --only <keys> --`, so values reach the command and never the unit file.
- Rows without `every` are kept alive; `enabled` defaults to true; `enabled false` writes the unit and does not load it.
- Every unit carries a mark. A marked unit no row names, or one in the other place (user versus system), is retired;
  `--check` lists it as `WOULD-RETIRE`. A unit of another tool is left alone and named in a `NOTE`;
  `nova_retire_units` names any to retire.
- `nova_retire_foreign` hands a unit of any name over to a row: a JSON list of exact launchd labels or plist basenames
  (macOS; the job is booted out by the `Label` its file holds) or systemd unit names (Linux; `app` is `app.service`).
  Each is retired like a marked unit, under `nova_service_only` too, before any unit is loaded, and `--check` lists it
  as `WOULD-RETIRE`. A glob, a path, one of the play's own names, or a name no unit on the machine has is refused,
  naming it, before anything is written:
  `nova-fleet services -- -l <machine> -e nova_service_only=app -e '{"nova_retire_foreign":["com.example.app"]}'`.
- A host with no rows retires nothing by itself: a run that would retire every marked unit on it refuses, naming
  them, unless `-e nova_service_retire_all=true`.
- A unit whose file changed is restarted, and named in the receipt (`restarted=<names>`, `would-restart=<names>` under
  `--check`). `-e nova_service_only=a,b`
  renders and restarts only those rows and retires nothing but what `nova_retire_foreign` names; `-e nova_service_restart=a,b` restarts those rows even if
  unchanged. A name no row carries is refused before anything is written.
- Each host ends with one receipt line: `SERVICES host=<machine> place=<unit dir> records=<n> enabled=<n>
  written=<n> retired=<n>`, then ` restarted=<names>` (` would-restart=`), ` only=<names>` and ` (check: nothing
  changed)` where they apply.

## forgejo-runners

Install one Forgejo Actions runner per instance on a Linux x86-64 or ARM64
machine in the runner group. Select exactly one machine with `-l`. This
standalone play skips managed and Windows hosts and does not join new machines.

1. Have the instance administrator [register a distinct runner](https://forgejo.org/docs/latest/admin/actions/registration/)
   for the destination. Use a release supporting `server.connections`.
   On the destination, provision its complete configuration at
   `/etc/forgejo-runner/team.yml` in a root-owned directory, as a regular
   root-owned file with mode 0600 or 0400. The filename stem is the instance
   alias. Set the URL, [labels](https://forgejo.org/docs/latest/admin/actions/configuration/),
   capacity and job timeout there. Keep that file out of inventory and Git.
   Each machine needs its own registration, even for the same instance.
2. Verify the [upstream binary](https://forgejo.org/docs/latest/admin/actions/installation/binary/)
   for the destination architecture and record its SHA-256. Put the following
   public settings in a local `runner.yml`, replacing the placeholder digest.

```yaml
forgejo_runner_instance: team
forgejo_runner_version: "13.0.0"
forgejo_runner_sha256: "<64 lowercase hex digits>"
```

```sh
nova-fleet forgejo-runners --check --diff -- -l bench-1 -e @runner.yml
nova-fleet forgejo-runners -- -l bench-1 -e @runner.yml
```

By default, `nova-forgejo-team.service` uses systemd's dynamic user, a private
state directory and a read-only configuration supplied through LoadCredential.
The host needs systemd 247 or newer. The play grants no sudo or container
socket access. Use host execution only for trusted jobs, which share the
runner identity and can read its configuration. Install job tools separately.

For a runner that needs local tools or a custom build, the same settings
file accepts these optional fields.

```yaml
forgejo_runner_static_user: true
forgejo_runner_preinstalled: true
forgejo_runner_per_commit_seconds: 120
forgejo_runner_sdk_links:
  - tool-1.0
  - dl/tool-1.0.tar.gz
```

* For static mode, first provision the dedicated non-login account
  `nova-forgejo-team` with a non-root primary group and no extra privileges.
  Use this mode if archive extraction fails under a dynamic account.
  Keep the account name and instance alias aligned. Drain the runner before
  changing modes and verify that it can write its private state after restart.
* For a local build, provision the executable at `/usr/local/bin/nova-forgejo-team`
  as a regular root-owned file with mode 0755 or 0555. Supply its version
  (a suffix such as `+build.1` is allowed) and SHA-256. Both check and apply
  verify the file and skip the upstream download. Set a positive commit limit
  only for a build that implements `FORGEJO_RUNNER_PER_COMMIT_LIMIT`. This sets
  the environment value in seconds. Verify push and pull request enforcement
  separately from scheduled and manual jobs. The default is unset.
* List the SDK entries the jobs use, including any archives the jobs hash.
  At startup the service account links each missing entry from `/opt/nova/sdk`
  into its own `$HOME/sdk`. Use single names or `dl/filename`. Existing local
  builds survive restarts. A missing source for a new link or a dangling
  destination link stops startup. The play never writes into the shared SDK.

The runner's cache server (`actions/cache`, `setup-go`'s cache) listens on the
configuration's `cache.host`, and on every address when it names none. The
play owns that one setting: `forgejo_runner_cache_host` (default `127.0.0.1`,
a loopback address only: host-executor jobs reach it there) is set as
`cache.host` with `cache.enabled: true` in the enrolled file, or
`forgejo_runner_cache_enabled: false` sets `cache.enabled: false`. A file with
no `cache` section gets one appended and keeps the rest byte for byte; one
whose section differs is written again from its parsed form, its other keys
kept. The file is read and written without logging (it holds the token); the
line `FORGEJO-CACHE <machine> <unit> was ... now ...` shows the host and enabled
only. A changed setting restarts a running runner once its unit runs no job
(no process in its cgroup but the runner, three times 5 s apart, polled every
30 s `forgejo_runner_idle_retries` times; still busy fails the run and leaves
it running). Undo: remove the `cache` section and restart the drained runner.

Check mode plans the install. Only an apply verifies downloaded bytes.
An apply enables the unit and starts it if stopped. For an update, drain
jobs before restarting the service to pick up a new binary or configuration.
Before retiring the previous host, confirm the destination's name and labels
in Forgejo and run a real checkout and build there. Keep the previous runner
available until that job passes. To roll back a new installation, drain it,
run `systemctl disable --now nova-forgejo-team.service` on the destination
and have the administrator retire that registration. Other instances are
independent.

## github-runners

GitHub Actions runners on every machine of the `runner` group, each registered to one repository or organization and
run as a service that starts at boot.

**The record.** A run without `-e github_runner_url` makes each machine's runners exactly its record's `runner_scopes`
(`nova-config machine set <machine> --runner_scopes '<url>=<count>[:<label>+<label>],...'`; cmd/nova-config/README.md),
with the record's `runner_env`: each scope's `count` runners, labelled as below plus the scope's labels. A runner on the
machine that no scope wants (a directory under `<home>/actions-runner` or a `github-runner` unit or daemon named
`<slug>-<i>`: above a scope's count, or of a url the record does not name) is retired and removed from GitHub, its url
read from its `.runner`, and prints `RUNNER-STRAY <machine> <slug>-<i> url=<url>`. Then GitHub's list of every scope the
fleet's records name is read: an entry named `<machine>-<i>` that the record does not want is deleted from GitHub when
it is offline (its machine side is gone) and left when online, each printing `GITHUB-STRAY <machine> <name> <path>
<status>`. A scope with a set (`@<set>[/<group>]`) is a second set of runners on its url, named
`<machine>-<set>-<i>` in directories `<slug>-<set>-<i>` and registered into GitHub runner group `<group>` (else the
default group; a registered runner keeps its group); an offline GitHub entry of a set is not deleted by this check, only
with its directory. Each machine ends with `RUNNERS-RECORD <machine> scopes=<n> want=<n> retired=<names>`. A record with
`runners` above 0 and no `runner_scopes` is refused, not read as none. A Linux unit is the whole of its service: a
drop-in directory beside it (`<unit>.service.d`) is removed. A runner directory holding
`.service` (written by the runner's own `svc.sh install`; `config.sh remove` refuses while it is there) has that
service uninstalled first: a LaunchAgent of the login is booted out and its plist removed, and any other `.service` is
removed once the service it names is gone. A service still installed fails the run with a line naming the runner, the
service and the svc.sh uninstall to run; a failed removal ends that machine's retires, and says so.
Before a runner is stopped or restarted onto a changed
unit, the job it is running ends and no new one is handed to it (`tasks/wait-idle.yml`). A listener takes the next
job within a second of finishing one, so the host alone cannot say a runner is idle. The runner is found on GitHub by
the play's name for it under the record's scope (never by what its directory's `.runner` says: a job writes there), and
its custom labels are first taken off, so no job naming one is dispatched to it, and kept in root's
`<github_runner_state_dir>/labels-off/<name>` (`/var/lib/nova-fleet/runner`, on macOS `/var/db/nova-runner`; 0700).
A record stray's url, read from its `.runner`, is used only when it is exactly `https://github.com/<owner>[/<repo>]`
under an owner the record names, and its name only when it is one of this machine's runner names.
Then GitHub is asked until it shows the runner `busy=false`, and the host until no `Runner.Worker` from its `bin` runs,
each polled every `github_runner_idle_delay` (15) seconds `github_runner_idle_retries` (240) times. Still busy then, the
run fails and the runner keeps running. Once the runner runs again its labels are put back (`tasks/idle-restore.yml`);
a run that stopped in between leaves the file, and the next run puts them back. `-e '{"github_runner_hold": ["<dir>"]}'` holds runners by directory name (one running a
job nothing resumes, such as a multi-hour model check): their changed file is written, nothing waits on or restarts
them, and the run prints `RUNNER-HELD <machine> <dir>` for each, the restart owed to a later run. `-e github_runner_url` with `-e github_runner_scope` is a run for that one url instead, with
`runners` (or `runner_count`) as its count; the machine's other runners are left as they are.

**Labels:** a runner's labels are
`fleet` (`github_runner_base_labels`, which the Windows side carries too), its machine's inventory groups (the row's
roles: `bench`, `runner`, `services`; `ungrouped` and `all` are left out), the host's own os (`linux`, `darwin`) and
arch (`amd64`, `arm64`) as its facts report them (a machine row's `os` and `arch` fields say how it is reached, never
what it is labelled), plus `github_runner_labels`, plus the runner's own name (lower-cased), so a job can name one runner; so a bench
machine's first runner is labelled `amd-1-1,amd64,bench,fleet,linux,runner`, a job selects any of them with
`runs-on: [self-hosted, Linux, fleet]`, and that one alone with `runs-on: [self-hosted, amd-1-1]` (a workflow that
keeps a build directory per runner warms each this way).
A record scope written `:=<label>+...` (nova-config's runner_scopes) has its labels and its name alone, beside GitHub's
own: no `fleet`, roles, os or arch, so a runner kept for one job (space's quiet frame-budget runner) takes no job that
asks for `bench` or `fleet`. The play adds labels and never takes one off, so a registered runner narrowed this way is
retired (`-e github_runner_url=<url> -e github_runner_scope=repo -e github_runner_state=absent`) and the record run
registers it again.
Linux (amd64, arm64; WSL2 with systemd counts as Linux) and macOS. On macOS the runner is a LaunchDaemon dropped to the login, not a
LaunchAgent: a LaunchAgent runs only inside a logged-in GUI session, and a CI machine comes back from a reboot with
none. Only a run needs sudo for that file (`/Library/LaunchDaemons` is world-readable, so `--check` reads and diffs it
as the login and finishes without a password). The daemon's `ProcessType` is `Interactive`: launchd throttles the CPU and
I/O of a job with no `ProcessType` as background work, and a CI job inherits its runner's limits. Linux and macOS write the service files with sudo, so the login needs
passwordless sudo: `join.yml` sets it up on Linux (`/etc/sudoers.d/90-nova-<login>`); on macOS set it at the console. On Debian and Ubuntu the play installs `libpam-systemd` where `dpkg-query` says it is missing: without pam_systemd the login's user manager (`user@<uid>`) never starts, and no user unit can run.
No command here asks for a sudo password: an interactive prompt is a stall for an AI running the play.
A stop or restart ends the whole runner: on Linux the unit sets `RUNNER_MANUALLY_TRAP_SIG=1`, so the release's `run.sh`
passes the stop to its listener as SIGINT and waits for it (a running job is cancelled by the runner, not killed), and
`KillMode=mixed` kills whatever is left in the unit once `run.sh` exits, or after `TimeoutStopSec` (5 minutes). On macOS
launchd kills what is left of the job's process group.
A Linux unit sets `LimitMEMLOCK=infinity`: the kernel charges locked memory (io_uring rings) to the login across all its
runners, and systemd's 8 MiB default refuses that. On a host whose kernel isolates CPUs from the scheduler
(`isolcpus`, listed in `/sys/devices/system/cpu/isolated`) the unit sets `CPUAffinity=` to the online CPUs less the
isolated ones (`github_runner_cpus`), so neither the runner nor anything its jobs start lands on an isolated CPU, where
the scheduler never balances it and every thread placed there shares one core; systemd otherwise starts every unit on
all CPUs. A host that isolates none gets no affinity line. A macOS daemon gets no `TMPDIR` unless `github_runner_env`
names one, so its jobs use `/tmp`, which macOS cleans.

**The sandbox (Linux).** A Linux runner's jobs write only their own work dir (Glenn, 2026-12-03: "make it so they can
only write to their own... work dir"). The unit sets `ProtectSystem=strict` (the whole file system read-only) and `ProtectHome=read-only` (without it a
`ReadWritePaths=` entry under `/home` leaves all of `/home` writable: measured on intel and amd-2, a job wrote the login's home and a sibling
runner's directory), binds
over `/tmp` and `/var/tmp` a private directory of the runner's own each (`_work/_tmp`, `_work/_var-tmp`: a job's write to `/tmp` lands in its
own work dir and nowhere else, so a tool that hard-codes `/tmp`, such as `systemd-analyze verify`, works; nexus keeps its drivers' sockets in
`/var/tmp`, a different directory from `TMPDIR`), and
opens for writing only `ReadWritePaths=`: the runner's own directory (`_work`, `_diag`, hooks), on a runner login of its
own that runner's rustup and cargo homes, the cache and tool homes the record's `runner_env` names under the login's home
(`github_runner_write_env_keys`: `CCACHE_DIR`, `DOTNET_CLI_HOME`, `HEX_HOME`, `MIX_HOME`, the NuGet paths, `GOCACHE`,
`GOMODCACHE`), the login's Go build and module caches and a few tool homes (`github_runner_write_tools`), the case-folding
scratch, and `github_runner_write_extra`. Each is listed in the role's defaults and nowhere else. Those under the login's
home (`github_runner_write_caches`) the play makes as the login before any unit starts, and the unit names them without
`-`, so a missing cache is made or the unit refuses to start (hulk, 2026-12-04: `CCACHE_DIR` was missing, its `-` entry was
skipped, and every ccache step failed `mkdir: Read-only file system`); a leading `-` skips only a path outside the home, or
the fleet login's `~/.cargo` and `~/.rustup`, that the host lacks. Not the runner login's home, not another runner's directory. `TMPDIR` is the runner's own job temp,
`<runner dir>/_work/_temp` (`github_runner_tmpdir`, made by the play, self-bound with `_work/_tmp` and `_work/_var-tmp` as mount points so a job cannot unlink them while the unit runs, and recreated before namespace setup by the companion `nova-runner-dirs-<slug>-<i>.service` oneshot required via `Requires=` and `After=` without `BindPaths=`), which the runner
empties after every job, so a test's leftovers never reach `/tmp` (amd-2 and amd-3, 2026-12-03: a 16G tmpfs `/tmp` at
84% and the swap at 99%). A `TMPDIR` in the record's `runner_env` is one directory for every runner of the login, so the
play refuses it on Linux (`RUNNER-TMPDIR`); remove it from the record. A job that breaks on the sandbox because it
hard-codes `/tmp` is fixed, not the unit. `github_runner_sandbox: false` removes the lines for one run. Rootless containers (`tasks/containers.yml`): a
runner login of its own has no user manager: it never lingers (a lingering one is turned off), its `user@<uid>.service`
is masked, and a user unit under its `~/.config/systemd/user` fails the run (`RUNNER-LOGIN-USER-UNITS`), so no job
starts work through a systemd of the login's (`systemd-run --user`) outside its unit's sandbox or past a reboot. Its
per-boot run dir is `/run/nova-runner/<uid>` (`github_runner_run_dir`, 0700, made at every boot by systemd-tmpfiles,
`/etc/tmpfiles.d/nova-runner-run.conf`), and podman, with no user session, reads root's
`/etc/nova-runner-containers.conf` (cgroupfs manager, file events; `CONTAINERS_CONF_OVERRIDE`); the fleet login's (a WSL
distro with interop) is its `/run/user/<uid>` (it lingers). The unit sets `XDG_RUNTIME_DIR` to it and opens it and
`~/.local/share/containers` (made by the play, 0700) for writing, so podman's run root is per boot and its storage
writable. On WSL2 (`github_runner_deny_vsock`) the unit also sets `RestrictAddressFamilies=~AF_VSOCK` ("A WSL guest
distro"). Before this podman put its run root
on disk under the old `TMPDIR` and its database kept that path, so every podman call after a reboot failed "boot ID
differs" (amd-1 and hulk, 2026-12-04). A login whose podman database predates it is reset once by the play (`podman
system reset --force` as the login, `PODMAN-RESET`: its images and containers go), marked by
`~/.local/share/<github_runner_podman_marker>` (`nova-podman-runroot-reset-2` for a runner login of its own, whose run
root moved); a second run changes nothing. The order keeps a machine whole: the run dir and podman's settings first; the
units rewritten and restarted; then, only once every unit of the login (unit files) runs on the new run dir in its file
and its process (`tasks/user-manager-off.yml`; until then `USER-MANAGER <machine> <login> kept: <why>`, a later run
finishing it), podman's database reset as the login against the run root it names (`/run/user/<uid>`, which the
user manager still keeps; made as root when gone, and removed after), whenever it was never reset or names another
run root; podman, as the login in the units' environment, must name `<run dir>/containers` (else `PODMAN-RUNROOT`,
the manager kept); then the manager goes. A failure of that last step alone puts it back, unmasked, lingering and
started, and fails the run (`USER-MANAGER-RESTORED`, with each command's result); a user unit found afterwards fails
the run with the manager left masked (`RUNNER-LOGIN-USER-UNITS`). To undo by hand: `systemctl unmask
user@<uid>.service; loginctl enable-linger <login>; systemctl start user@<uid>.service`, then the previous release's
`github-runners`. The wall for a
Mac or Windows runner is not this one:

| Host type | What wraps a job | Where it can write |
|---|---|---|
| Linux runner (amd-1, amd-2, amd-3, hetzner1, hetzner2, hulk, intel, vision, and a WSL guest distro's runners) | the runner's systemd unit: `ProtectSystem=strict`, `BindPaths=` of private `_work/_tmp` and `_work/_var-tmp` over `/tmp` and `/var/tmp`, `ReadWritePaths=` | its own runner directory (with `_work/_temp` as `TMPDIR`), the caches and tool homes listed above; nothing else |
| mini-m5, macbook, studio (macOS) | none: a LaunchDaemon dropped to the runner login, `sandbox-exec` is not in its `ProgramArguments`; only a command run through `nova-sandbox` has a wall (Seatbelt, writes only the `--write` dirs) | the runner login's whole home and the system's temp (`/var/folders`, which macOS cleans; `/tmp` there is on disk, not memory); with a runner login of its own nothing outside them, which the play proves ("The runner login") |
| captain's Windows runners (WSL machine, Windows side) | none (Windows services run as `NETWORK SERVICE`; `windows-runners` play); their folders are closed to every other local account ("The folders are the runners' alone") | what `NETWORK SERVICE` may write: its runner folder, and `C:\` and `C:\ProgramData` as any account may |
| a command run through `nova-sandbox` (any host) | Landlock and seccomp on Linux, Seatbelt on macOS | only its `--write` dirs; `TMPDIR` is `.nova-sandbox-tmp` under the first, and `/tmp` is not granted |

A macOS daemon starts with `/opt/homebrew/bin` on its PATH, before the
system's, so a job finds Homebrew's formulae and its `python3`.

**The runner login.** The runners run as `github_runner_user`: on Linux and macOS `ghrunner`, a login of their own,
so a CI job has no root and no way to get it, a WSL guest distro's too ("A WSL guest distro"); on a WSL distro with
interop on the login the play connects as (WSL's interop gives any login root). `-e github_runner_user=<the fleet
login>` keeps a host's runners as the fleet login for a run (for every run, and every play that reads it, set `github_runner_user` in its `host_vars` file). On Linux the play makes the login (home
`/home/<login>`, `github_runner_home`, mode `0750`) with its password locked, in no group but its own and `kvm` (where
the host has one), refuses an account of that name that is not a runner login already (a uid below 1000, or any other
group; `-e github_runner_retire_stale_login=true` retires a hand-made one with a uid below 1000 that nothing uses: no
process, unit, sudoers or cron line, ssh key, login record or file outside its home, else `RUNNER-LOGIN-STALE-IN-USE`;
its home archived to `/var/backups/<login>-old-home-<date>-<machine>.tgz`, each entry counted, `userdel` without `-r`,
the home moved to `/var/backups/<login>-old-home-dir-<machine>`), writes `/etc/ssh/sshd_config.d/90-nova-runner-login.conf` (`DenyUsers <login>`, checked with `sshd -t`, then
with `sshd -T`), refuses the login's own connections to ssh on any tailnet address (Tailscale SSH reads no
`DenyUsers`: an nftables table, `/etc/nova-runner-login.nft`, loaded at boot by `nova-runner-login-net.service`), and
fails the run unless `sudo -l -U <login>` says it is not allowed to run sudo. It refuses a WSL distro whose interop is on (any login runs `wsl.exe -u root` through it, `RUNNER-LOGIN-WSL-INTEROP`; read in the distro as it runs, "A WSL guest distro"), closes the fleet login's home (`0750`), stops and disables each snap of `github_runner_snaps_off` (hwctl, whose world-writable `hwctl.varlink` fronts a root daemon; `snap start --enable hwctl` undoes it) and removes that socket file once nothing listens on it, and fails the run on any path the login can write or owns outside its home, the kernel's directories, each snap image's /dev (read-only and mounted nodev) and the shared scratch places, on every local filesystem, found by `find` run as the login (`RUNNER-LOGIN-WRITABLE`; nothing found is changed). Where cloud-init is installed, a tmpfiles rule (`/etc/tmpfiles.d/nova-cloud-init-tmp.conf`) makes its root temporary directory `/run/cloud-init/tmp` 0755 root:root at every boot, before cloud-init runs, and corrects it before the scan: cloud-init makes it 1777 only when it finds it missing. The runners'
directories, release cache and `TMPDIR` are then in its home, written as the login (root follows no link it could
plant there; root's only act there is deleting a runner directory by name), and the runners' default `PATH` starts
with `/opt/nova/bin` (`nova_shared_dir`): root's copies of the fleet login's tools and of join's sops, age and age-keygen, which it runs and cannot change (made here, refreshed by `install` on a runner whose runners are another login's). Its `~/sdk` names `/opt/nova/sdk`, the fleet login's shared SDK, once `sdk-toolchain` has put one there (`nova_sdk_shared`, on for a runner whose runners are another login's), so a workflow's `$HOME/sdk` works for it as for the fleet login. A runner whose unit runs it from another directory (the fleet
login's, before the switch) moves: `RUNNER-MOVE <runner> from=<dir> to=<dir> user=<login>`, then, once its job ends,
its unit stops, its registration comes with it (`.runner`, `.credentials`, `.credentials_rsaparams` and `.labels`, read by the old directory's owner and written by the login into its own directory, each checked against its source), so it keeps its name, id and labels in GitHub and no token is asked for (`RUNNER-PLAN ... move-registered=`); one whose old directory holds no registration registers in the new directory under the same name (`config.sh --replace`, with a fresh token); the
unit restarts it there and the old directory is deleted; a move that fails removes the copied registration, starts the runner where it ran and fails
the run with `RUNNER-MOVE-FAILED`. A held runner is not moved: the run fails with `RUNNER-HELD` naming it. The
record's `runner_env` must name nothing in the fleet login's home (the run fails naming the keys, before the machine
is changed). With `nova_runner_vm_kernel` (on) an x86_64 host gives it the VM tier: root's copies of the kernel
images in `/opt/nova/vm-kernels` (a kernel hook adds each new one), its `~/vm-kernels` naming them, and the run fails
with `VM-TIER-MISSING` while vng, qemu, a writable `/dev/kvm`, the running kernel's image or its modules are missing
for it; a host with no VM tier sets `nova_runner_vm_kernel: false` in its `host_vars` file. A host moves to the runner
login in four runs, each `--check --diff` first: `install` (the shared tools and the shared SDK's directory),
`sdk-toolchain` (the shared SDK, while `~/sdk` stays in use until it is whole), `runner-packages`, then `github-runners`
once the record's `runner_env` names the runner login's paths.

**The runner login on a Mac.** A hidden standard account (`roles/github-runner/files/macos-runner-login.sh`): a user
and a private group of the same name and id, `github_runner_macos_uid` (440: below 500, so off the login window and out
of System Settings as `IsHidden 1` keeps it; clear of the AI users' 450..455 and of the system's `_oahd`, 441), `Password
*` and no `AuthenticationAuthority` (no login at the window, by ssh password or by `su`; no secure token, no keychain),
home `/Users/<login>` its own at 0700, a member of `_developer` (`github_runner_macos_groups`, so Xcode's debugger and
test runner attach to its own processes without a prompt; `DevToolsSecurity` is turned on) and of
`com.apple.access_ssh` where Remote Login is limited to it, and of nothing else: a name or id another account or group
holds, or a group it is in beyond those, fails the run before anything is written (`RUNNER-LOGIN-CLASH`). Its runners
are the same LaunchDaemons, with `UserName` and `HOME` the runner login's, each runner's own `RUSTUP_HOME` and
`CARGO_HOME` (as on Linux), and the default `PATH` starting with `/opt/nova/bin`; the runner directories, release
cache and download are written as the login. sshd takes it only with a key of root's
(`/etc/ssh/sshd_config.d/90-nova-runner-login.conf`: a `Match User` whose `AuthorizedKeysFile` is
`/etc/ssh/nova-runner-login/%u.keys`, publickey only, no forwarding of any kind), and that file holds only the loopback
key ("ssh localhost"), so a job that writes `~/.ssh/authorized_keys` opens nothing; `sshd -T` for the runner login and
for the fleet login is read back (`RUNNER-LOGIN-SSHD`). pf refuses its ssh to every tailnet address (rules in
`/etc/pf.anchors/nova-runner-login`, loaded into the anchor `github_runner_macos_pf_anchor`, under `com.apple/`, which
macOS's own `/etc/pf.conf` evaluates, so that file is not edited; `RUNNER-LOGIN-PF` when the main rules lack the
anchor), and tailscaled's socket, which dials for any process that opens it, is made root's and `admin`'s, 0660, so
the fleet login keeps its CLI. One LaunchDaemon, `com.nova.runner-login-guard` (root's
`/opt/nova/libexec/nova-runner-login-guard.sh`), does both at boot and at each start of tailscaled (it watches the
socket's path), and every `github_runner_macos_guard_interval` (60) seconds: pf enabled (`pfctl -E`) with the rules
loaded, the socket closed. tailscaled accepts on its new socket as soon as it makes it, so a connection opened in the
moments before the guard closes it stays open. A daemon's output goes to the runner login's
`/Library/Logs/nova-runner/<label>.log`, in root's directory (`github_runner_macos_log_dir`), never into the runner's
directory, where a job could leave a link launchd would open. The run
then proves, as the login: its ssh to this machine's tailnet address is refused while root's connects, and it cannot
open tailscaled's socket (`RUNNER-LOGIN-NET`); `sudo -l -U <login>` says it is not allowed to run sudo; and
`macos-runner-login-proof.sh` (as root, every check made as the login with `sudo -u`, nothing changed) finds it can
read or enter none of the fleet login's home, `~/.ssh`, `~/.config`, `~/.config/nova-secrets` and `~/.nexus`, no other
home under `/Users` (each tried as the login), and no data volume under `/Volumes` but those named in
`github_runner_macos_volumes_open` (read from the mount point's owner, group and mode, so the login never opens an
external volume) (`OPEN`); no writable volume is mounted with ownership ignored (`NOOWNERS`); its home is its own at 0700 (`HOMEMODE`);
and it owns or may write nothing on the data volume outside its home and `github_runner_macos_scratch` (`WRITABLE`,
by owner, others' write bit or a group it is in, and by `access(2)` as the login for any path with an ACL), and
likewise on every writable volume under `/Volumes`; a volume root is judged by its ACL too, and each volume named in
`github_runner_macos_volumes_open` has its tree scanned for a key, token or credential file the login can read
(`SECRET`). Every TCP listener on the machine of another login is named (`LISTEN <login> <command> <address>`): a job
can connect to anything on loopback, a wildcard or an address of the machine, so each must be proven to authenticate
its clients and then named in `github_runner_macos_listen_ok` (`"<login> <command> <port>"`, globs, `_` for a space in a
command; by default only sshd, `root launchd 22`), or closed. Any finding fails the run naming it
(`RUNNER-LOGIN-REACHES`), as does a scan that did not finish (`RUNNER-LOGIN-SCAN`). On a Mac whose runners carry the
`simulator` label (`github_runner_macos_simulator_label`), `macos-simulator-probe.sh` runs as the login from a
system-domain launchd job, as its runners run: in a device set of its own it makes an iPhone device on the newest iOS
runtime, boots it, runs a process in it, shuts it down and deletes it (`RUNNER-LOGIN-SIMULATOR <machine> <login>:
SIM-RUNTIME ...; SIM-DEVICE ...; SIM-BOOTED; SIM-SPAWN ok; SIM-DONE`), and a failure fails the run before any runner
moves (`RUNNER-LOGIN-SIMULATOR-FAILED`). Every check comes before any runner is made or moved. A runner moves as on
Linux: its daemon file names the directory it runs from (`RUNNER-MOVE`), its job ends, its daemon is booted out, its
registration comes with it (read by the old directory's owner, written by the login, each checked), the daemon file is
written for the new directory and loaded, and only then is the old directory deleted; a failed move loads the old daemon
file again (`RUNNER-MOVE-FAILED`). `install` makes `/opt/nova` (`bin` root's and wheel's, `sdk` the fleet login's) on
a Mac too, and `sdk-toolchain` shares the SDK there. A Mac moves to the runner login in the same four runs as a Linux
host, one machine at a time. One runner login serves every scope of a machine, on Linux and macOS alike: a job of one
repository can read and change what another's jobs leave in that login's home (its caches, its runners' directories).

**Case-folding scratch.** A test that needs a file system that takes `Probe` and `probe` for one name, as macOS and
Windows do, runs on a Linux runner in `/srv/casefold/scratch` (`github_runner_casefold_dir`, a directory at least two
levels below `/`; anything else fails the run with `CASEFOLD-DIR`). The play makes root's sparse ext4 image with the
casefold feature (`github_runner_casefold_image`, `/opt/nova/casefold.img`, at most `github_runner_casefold_size`,
1G), loop-mounts it at that directory from `/etc/fstab` (`nosuid,nodev,noexec,nofail,x-systemd.mount-timeout=10s`,
so a missing image never stops a boot), and makes `scratch` in it root's, 1777 like `/tmp`, with the casefold
attribute (`chattr +F`), which every directory made in it inherits. The scan of what the runner login can write
leaves out `<dir>/scratch`, and only while `<dir>` is the image's own loop mount. A kernel without ext4 casefold
(`/sys/fs/ext4/features/casefold`, read under `--check` too) fails the run with `CASEFOLD-KERNEL`, an image without
the feature fails it, and the run fails with `CASEFOLD-MISSING` unless a directory the runner login makes there folds
`Probe` and `probe` to one entry. A host with no case-folding scratch sets `github_runner_casefold_dir: ''` in its
`host_vars` file.

**ssh localhost.** On a Mac a job can reach its own machine over `ssh
localhost` (nexus's link tests do). `github_runner_ssh_localhost` (default `true`) gives the runner login a key of its own,
`~/.ssh/nova-localhost` (`mldsa44-ed25519`, made on the machine, never leaving it; an older classical key and its `authorized_keys` line are replaced), authorized in `~/.ssh/authorized_keys` from
loopback only (`from="127.0.0.1,::1"`), so no other machine can use it and the fleet's refusal of machine-to-machine logins
(ssh-names) holds (a runner login of its own: in root's `/etc/ssh/nova-runner-login/<login>.keys`, the only file sshd
reads for it, and its home written as itself); a `Host localhost 127.0.0.1 ::1` block first in `~/.ssh/config` (closed by `Match all`) offers that
key alone and checks the machine's own ed25519 host key from `~/.ssh/nova-localhost.known_hosts`. A run ends with a real
`ssh localhost true` as the login (`SSH-LOCALHOST <machine> <login> ok`) and fails without it. `--tags ssh-localhost`
runs it alone. Not on Linux, where a runner login of its own is refused by the machine's sshd.

**Package upgrades (Linux).** needrestart's apt hook runs after every upgrade, the unattended ones included, and restarted
every runner under a running job after a library upgrade (hetzner1, 2026-12-04 06:00:48Z, a second after openssl). Where
needrestart is installed, the role writes `/etc/needrestart/conf.d/90-nova-github-runner.conf`
(`github_runner_needrestart_conf`), which deselects every `github-runner-*.service` from its restarts; the runners restart
between jobs, and the play restarts them once idle. Upgrades themselves are untouched. The run then reads needrestart's
configuration as needrestart does and fails with `NEEDRESTART-RESTARTS-RUNNER <machine>: <units>` if it would still
restart a runner unit, else prints `NEEDRESTART <machine>: restarts none of its <n> runner units`. `--tags needrestart`
runs it alone, leaving the runners as they are.

**Deploy keys.** A job that fetches a private repository with the runner's own git (a submodule a workflow names
by its https URL) needs the runner login to hold a way in, and no job token or workflow secret carries it.
`github_runner_deploy_keys` lists read-only deploy keys, each `{url: https://<host>/<owner>/<repo>.git, secret: <NAME>}`:
the repository's deploy key (read-only, one repository per key), its private half base64 on one line under `NAME` in the
machine's seat (`nova-secrets set` on the control node, then `nova-secrets grant NAME --to <machine>`, the store pushed,
and `secrets-refresh`). For each, written as the runner login: the key in `<home>/.ssh/deploy-key-<owner>-<repo>` (0600,
replaced only when it differs, and only by a value `ssh-keygen -y` reads as a private key), a `Host
deploy-key-<owner>-<repo>` block first in `~/.ssh/config`, closed by `Match all` so the lines after it stay global,
that offers that key alone (`IdentitiesOnly`, `BatchMode`), pins post-quantum key exchange only (`KexAlgorithms` from `github_runner_deploy_kex`, narrowed to the hybrids every client of `github_runner_deploy_ssh_clients` lists in `ssh -Q kex`), and checks the host against `github_runner_deploy_known_hosts` (GitHub's published host keys) in
`~/.ssh/deploy-keys.known_hosts`, and in `~/.gitconfig` a `url.<alias>.insteadOf` of exactly that URL and of the same
repository in ssh form (`git@<host>:<owner>/<repo>.git`, `ssh://git@<host>/<owner>/<repo>.git`: a bench holds no
account key, so plain ssh to the host is refused), each with a `pushInsteadOf` that keeps a push to it where it was.
No credential helper is written, and no other repository's URL is rewritten. The value leaves the seat only through `nova-secrets exec` into a pipe, inside a `no_log` task; its receipt is
`DEPLOY-KEY-SET`, `DEPLOY-KEY-SAME` or `DEPLOY-KEY-BAD <alias>`. A name the seat lacks fails the run before anything
is written, naming the grant that fixes it. Each URL is then listed by `git ls-remote` as the runner login:
`DEPLOY-KEY <machine> <login> <url> ls-remote=ok`, or the run fails. Under `--check` each prints `DEPLOY-KEY-PLAN`. A
run writes both blocks whole from the list it is given, so the list lives in the machine record: `nova-config machine
set MACHINE --runner_deploy_keys 'https://github.com/OWNER/REPO.git=NAME,...' --actor <you>` (the inventory's
`nova_runner_deploy_keys`) is the default for the record's runner login, so every run, with `--tags deploy-keys` or
whole, writes every key the record names and none is dropped. For another login (`-e github_runner_user=...`) the
default is empty; `-e github_runner_deploy_keys` replaces the list for one run. An empty list installs and removes
nothing. Every job the login runs, on any of its runners, can read the key: it reads that one
repository. Where the runners run as the fleet login (macOS, WSL, `-e github_runner_user=<the fleet login>`), that
login's own fetches of the URL go through the key too. `--tags deploy-keys` runs this step alone, leaving the runners
as they are:

```
nova-config machine set MACHINE --runner_deploy_keys 'https://github.com/OWNER/REPO.git=NAME' --actor YOU
nova-fleet github-runners --check --diff -- -l MACHINE --tags deploy-keys
nova-fleet github-runners -- -l MACHINE --tags deploy-keys
```

**Public repositories.** A self-hosted runner runs the code of any workflow that reaches it, and on a public repository
that includes pull requests from forks. Use these runners on private repositories, or restrict which workflows and
events may use them.

| Variable | |
|---|---|
| `github_runner_url` | no default. `https://github.com/<owner>/<repo>`, or `https://github.com/<org>` |
| `github_runner_scope` | no default. `repo` or `org`; refused if the url is the other shape |
| `github_runner_labels` | extra labels, a list (default none), added to the machine's labels |
| `runner_count` | one url: overrides the row's `runners` for one run; 0 retires every runner; `cores` is one runner per `github_runner_cores_per_runner` (4) of the row's `cores`, else the host's own, at least 1. A host with neither is refused |
| `github_runner_state` | one url: `present` (default) or `absent`, which retires every runner of that url |
| `github_runner_deregister` | true: retiring removes the runner from GitHub (needs a removal token) |
| `github_runner_env` | the service's environment, `{NAME: value}`, inherited by every job; default the machine record's `runner_env` (the inventory's `nova_runner_env`; `nova-config machine set <machine> --runner_env '<json-object>'`, cmd/nova-config/README.md), so every run for any url writes it. A `PATH` replaces the default (`nova_bin_dir` first, then the system's); a `TMPDIR` replaces `github_runner_tmpdir`. `-e github_runner_env` replaces the record's for one run; there a path under the login's home may be written `{{ ansible_facts['user_dir'] }}/...`, rendered per machine (the record holds literal values). [docs/examples/github-runners-env.yml](../../docs/examples/github-runners-env.yml) is a vars file with the url, scope, labels and an environment for Ubuntu runners, for `-e @github-runners-env.yml` (read from the directory you run in) |
| `github_runner_tmpdir` | a Linux runner's `TMPDIR`, its own job temp: `<runner dir>/_work/_temp` (a record's `TMPDIR` is refused) |
| `github_runner_sandbox` | Linux: the unit's write wall (default true); `github_runner_write_env_keys`, `github_runner_write_tools`, `github_runner_write_extra` name what it opens beyond the runner's own directory |
| `github_runner_user` | the login the runners run as: `ghrunner` on Linux and macOS, a login of its own ("The runner login"); the play's login on WSL; the play's login keeps the old way |
| `github_runner_home` | that login's home: the play's login's, or `/home/<login>` (Linux), `/Users/<login>` (macOS) |
| `github_runner_macos_uid` | 440: a Mac's runner login's uid and its group's gid, 401..499 |
| `github_runner_macos_groups` | `[_developer]`: the groups a Mac's runner login is in beyond its own |
| `github_runner_macos_scratch` | the shared scratch places the scan of what a Mac's runner login can write leaves out: `/private/tmp`, `/private/var/tmp`, `/private/var/folders`, `/Users/Shared` |
| `github_runner_macos_volumes_open` | `[]`: volumes under `/Volumes` a Mac's runner login may read (a `host_vars` list, each judged by hand) |
| `github_runner_macos_tailscaled_socket`, `github_runner_macos_tailscaled_group` | `/var/run/tailscaled.socket`, `admin`: the socket made 0660 root's and that group's |
| `github_runner_macos_pf_anchor` | `com.apple/900.nova-runner-login`: the pf anchor of the runner login's rules |
| `github_runner_macos_simulator_label` | `simulator`: a Mac whose runners carry it runs the simulator probe as the runner login |
| `github_runner_base_labels` | `[fleet]`: the labels every runner gets, Linux, macOS and the Windows side |
| `github_runner_version`, `github_runner_sha256` | the pinned actions/runner release and its digests |
| `github_runner_ci_limit_seconds` | 120: the per-commit job limit every runner enforces ("CI rules") |
| `github_runner_ci_push_branches` | `[main, v2, sprint/*]`: the branches a push may run CI on, as globs where `*` and `?` stop at a `/` (tags always may); any other branch gets CI through its pull request |
| `github_runner_deploy_keys` | the record's `nova_runner_deploy_keys` for the record's runner login, else `[]`: the runner login's read-only deploy keys, each `{url, secret}` ("Deploy keys") |
| `github_runner_deploy_known_hosts` | the host keys a deploy key's connection accepts, in known_hosts form: GitHub's |
| `github_runner_deploy_kex` | `nova_sshd_kex` (`[mlkem768x25519-sha256, sntrup761x25519-sha512, sntrup761x25519-sha512@openssh.com]`): the post-quantum key exchange algorithms a deploy key's alias allows, intersected across `github_runner_deploy_ssh_clients` |
| `github_runner_deploy_ssh_clients` | `nova_ssh_names_clients` (`[ssh, /usr/bin/ssh]`): the ssh client binaries on the machine that must list the deploy key's `KexAlgorithms` in `ssh -Q kex` |

**The token.** The play asks GitHub for it on the control node with that node's own `gh` login, `gh api -X POST
<repos|orgs>/<path>/actions/runners/registration-token -q .token` (`remove-token` to retire), never a pasted token,
and hands it to the runner on its standard input: never an argument, the inventory or a file. On the machine it exists
in one place, the environment of `config.sh` until that exits (the runner reads `ACTIONS_RUNNER_INPUT_TOKEN`); the task
that carries it is pipelined (`ansible_pipelining: true`), so the module runs from the ssh pipe and is never written
to the machine's disk. A registration that fails prints `RUNNER REGISTER <name> rc=<n> <the cause, token redacted>`,
never `censored` alone. The token is asked for when a runner needs registering or removing, under `--check` too, so a
green check is never followed by a run that fails on the login; a refusal prints `GITHUB RUNNER TOKEN <machine>: gh
api on the control node failed, rc=<n>: <gh's stderr>` and `gh auth login`. `-e github_runner_gh=<path>` names
another gh.

```
nova-fleet github-runners --check --diff -- -l MACHINE
nova-fleet github-runners -- -l MACHINE
nova-fleet github-runners --check --diff -- -e github_runner_url=https://github.com/OWNER/REPO -e github_runner_scope=repo
nova-fleet github-runners -- -e github_runner_url=https://github.com/OWNER/REPO -e github_runner_scope=repo
```

**The check.** After the run, GitHub's own list of runners is read with `gh api <repos|orgs>/<path>/actions/runners`
on the control node (a `gh` login with admin on the repository or organization), giving a new runner a minute to come
online, and each machine prints one line: `RUNNERS <machine> want=<n> online=<n> listed=<names>`. A wanted runner that
is not online fails the run; `verified=no reason=...` says why the list could not be read. `-e
github_runner_verify=false` skips it.

**What it does.** Per runner: the pinned release, checked against GitHub's digest, unpacked in
`<home>/actions-runner/<owner>-<repo>-<i>`; registered as `<machine>-<i>` unless
`.runner` is there; one service per runner, enabled at boot. The labels a runner was registered with are recorded in
its `.labels`. A registered runner that lacks a wanted label (or has no `.labels`) gets it from the control node's gh,
`gh api -X POST <repos|orgs>/<path>/actions/runners/<id>/labels` with the body on stdin, never by registering again,
so it keeps its session and the jobs queued for it; `.labels` is then rewritten from what GitHub holds, and the run
prints `LABEL-ADD <runner> added=<labels> labels=<labels>`. A runner GitHub does not list fails the run, its labels
untouched. A label it holds beyond the wanted is reported as `LABEL-EXTRA` and kept: pass it in `github_runner_labels`,
or retire the runner (`-e github_runner_state=absent`) and converge again to drop it. A changed unit restarts its
runner once the job it is running has ended. A
machine whose count drops has its highest-numbered runners retired and removed from GitHub, with a removal
token (`.../actions/runners/remove-token`, asked for the same way). A second run changes nothing.

**Plan.** Under `--check` each machine prints `RUNNER-PLAN <machine> want=<n> register=<names> retire=<names>
labels=<labels>`, the runners named `<machine>-<i>` as GitHub will list them, and each registered runner that lacks a
label prints `LABEL-PLAN <runner>: lacks <labels>` (`no record of its labels` without `.labels`); nothing is asked of
GitHub.

**CI rules.** Every runner the play sets up enforces the CI rules ("CI rules" below); its receipt is the
`CI-RULES` lines.

**Rollback.** Retiring asks gh for a **removal** token the same way; run with `-e github_runner_state=absent`:

```
nova-fleet github-runners --check -- -e github_runner_url=https://github.com/OWNER/REPO -e github_runner_scope=repo -e github_runner_state=absent
nova-fleet github-runners -- -e github_runner_url=https://github.com/OWNER/REPO -e github_runner_scope=repo -e github_runner_state=absent
```

That stops and removes the services, removes the runners from GitHub and deletes their directories. With `-e
github_runner_deregister=false` no token is read and the GitHub entries stay for you to delete. A removal token also
expires in an hour.

## Windows runners of a WSL machine

A WSL machine's Windows side runs its own runners (a repository's or organization's Windows CI). They are
a field of the machine's record and a play, like everything else on the fleet:

```
nova-config machine set bench-1 --windows_runners 'https://github.com/<owner>/<repo>=3:<label>,https://github.com/<org>=2:<label>' --actor alice
nova-fleet windows-runners --check -- -l bench-1
nova-fleet windows-runners -- -l bench-1
```

`windows_runners` is `<url>=<count>[:<label>+<label>]`, comma-separated (cmd/nova-config/README.md); the inventory hands it to
the play as `nova_windows_runners`. A machine without it gets no runners (only the keepalive below); one with it that is not WSL with interop is
refused. **The channel** is the one `ci-rules` already uses: from the WSL login, `powershell.exe` by its full path
runs the role's `files/runner-windows.ps1`, staged to `C:\nova-stage` (below, "The stage directory"). It acts as the Windows account
that started WSL, elevated; no Windows login, password or key is involved, and no port is opened. **Each runner** is
`<machine>-win-<slug>-<i>` in `C:\actions-runner\<slug>-<i>` (`<slug>` is `<owner>-<repo>`, or `org-<org>` so an
organization never shares a slug with a repository), the pinned release checked against its digest (a directory left
by an interrupted unpack is moved aside and unpacked again), a Windows service run as `NETWORK SERVICE` (`config.cmd --runasservice`) that starts
at boot. **Labels** are `fleet` and the machine's name plus the record's extras (`github_runner_wsl_labels`); GitHub adds
`self-hosted`, `X64` and `Windows`. Unlike the Linux runners they carry no roles, os or arch, so a job that selects
`[self-hosted, bench]` never lands on Windows. Each runner's `.env` gets the job `PATH` (`github_runner_windows_path`),
its own `GOCACHE` and `DOTNET_INSTALL_DIR`, and then the CI rules. **The token** comes from `tasks/token.yml` as for the
other runners (one per repository or organization) and reaches `config.cmd` on stdin, as `ACTIONS_RUNNER_INPUT_TOKEN`:
never an argument, a file or a log line. A runner is whole when its directory holds `.runner`, its Windows service
exists and GitHub lists its name; a whole runner is left alone, so a second run registers nothing. A half registration
(`.runner` but no service or no GitHub entry) is repaired: its `.runner` and credentials move into the runner
directory's own `retired-<yyyymmdd>\`, its service is removed, and it registers again with `--replace`. A run that
cannot read GitHub's list for a target refuses, rather than take a whole runner for a half one. Each machine prints `GITHUB-RUNNERS host=<machine> windows=<n> registered=<n> online=<n>`
from its directories and GitHub's own list; a run where any is short fails. `--check` reads both, asks for the tokens it
would need, and prints `RUNNER-PLAN <machine> windows=<n> register=<names> repair=<names> admin=<name>@<account>,... unsealed=<names> labels=<labels>`.

**The folders are the runners' alone.** A runner's service runs as `NETWORK SERVICE`, which holds `SeImpersonate`, so a
local user who could change what it runs (its `bin`, `externals`, `.env` or `run-helper.cmd`) would run as it and from
there as SYSTEM; and under `C:\` a folder inherits Modify for every signed-in account. So `runner-windows.ps1 seal`
closes `C:\actions-runner` (`github_runner_wsl_base_dir`) to SYSTEM and `Administrators`, `.cache` likewise and
`retired-<date>` (an unpack moved aside) to them and `NETWORK SERVICE`, and each runner folder to them and that
runner's own service account (`Modify`; and the `GITHUB_ActionsRunner_*` group `config.cmd` grants while that account
is its only member): owned by `Administrators`, nothing inherited, no allow entry for anyone else (a deny entry is
kept). The base holds nothing else: any other file or folder (a `Directory.Build.targets`, a folder no runner service
runs from and the play does not want) is `RUNNER-DIR-STRAY`, never changed. It runs before register, whose `config.cmd`
starts a new runner's service, and again before `ensure` starts the rest; `--check` prints `SEAL-PLAN`.

The first run, where `C:\actions-runner\.nova-sealed` is missing or is not a file of SYSTEM's or `Administrators'`
inheriting nothing (one an opener made while the base was open counts as a stray), first proves nothing was planted
while it was open: each runner folder but `_work` (the jobs' own) holds nothing owned by, or granted of its own to,
anyone but its accounts (`PLANTED`, nothing changed). It then seals the runner folders, then `.cache` and `retired-*`,
then the base (so no running job loses its folder in between), and writes the marker sealed. A later run seals a
runner folder made since (only what it inherits from the sealed base, `Administrators`' own, which only an
administrator can make there). Every run proves the whole: the base, and each runner folder but `_work`, owner and
every allow entry within its accounts, the folder itself inheriting nothing (`bin` and `externals` inherit from it, as
install and the runner's own update leave them); else `RUNNER-DIR-DRIFT <path> <why>`, nothing changed (the fleet
admin looks, then deletes the marker to seal anew). Line: `SEAL <base> set|ok runners=<n> sealed=<n>`. All the
ordinary runners run as the one `NETWORK SERVICE`, so a job on one runner can still change another runner's folder;
that is not drift this can see, and admin runners, which need more, have their own sealed root (below). The decisions
(`[NovaTree]::Walk`, `Trusted`) run in CI on fake ACLs (`TestFunctionalWindowsSecurityDecisions`); the PowerShell
around them runs only on a Windows machine, and no Windows runner takes this repository's CI.

### Windows runners run as a local administrator

A job that must change the machine (Application Verifier writes `HKLM\...\Image File Execution Options`) cannot run
as `NETWORK SERVICE`, and giving `NETWORK SERVICE` that right would let every CI job on the machine reach SYSTEM. Such
a job gets its own runner instead, in a second field of the record:

```
nova-config machine set bench-1 --windows_admin_runners 'https://github.com/<owner>/<repo>=ci-admin:<label>@<workflow>.yml' --actor alice
nova-fleet windows-runners --check -- -l bench-1
nova-fleet windows-runners -- -l bench-1
```

`windows_admin_runners` is `<url>=<account>:<label>[+<label>]@<workflow>`, comma-separated, one runner per entry;
`<workflow>` is the file name in the repository's `.github/workflows` of the one workflow the runner runs, and is
required. The inventory hands it to the play as `nova_windows_admin_runners`, each entry with `secret`, the nova-secrets
name of the account's password (`NOVA_WINRUNNER_<ACCOUNT>_PASSWORD`, the account upper-cased with `-` as `_`), and
`workflow`, `<owner>/<repo>/.github/workflows/<workflow>@refs/heads/main`. **The url is a repository**, never an
organization: every repository of an organization could send an organization's runner jobs. **The runner** is
`<machine>-win-<slug>-<account>` in `C:\nova-admin-runners\<slug>-<account>` (`github_runner_wsl_admin_dir`; nova-config
refuses two entries whose `<slug>-<account>`, compared without case, would be the same directory), with its own work
folder and the CI rules of the other Windows runners, and the same registration, repair and counts: it is one more
runner in the `windows=` of the receipt. Its job `PATH` is the other runners' without the ccache directory, and its
`.env` holds only the role's lines, `CCACHE_DISABLE=1` among them (every runner writes its ccache, so a job here would
link what any of them put there), `CCACHE_CONFIGPATH` and `CCACHE_CONFIGPATH2` pointing into its sealed directory (a
disabled ccache still reads its configuration, whose `compiler=` picks what runs, and its system file is
`%ALLUSERSPROFILE%\ccache\ccache.conf`, which any job may make) and the CI rules' hooks; any other line is dropped. **Its
labels** are only the entry's (GitHub adds `self-hosted`, `Windows` and `X64`), and must be its own: nova-config refuses
on the write, and the inventory refuses when the store holds one, a label (compared without case) that a job of the same
repository could select on another runner: any label of the machine's own `windows_runners` or `runner_scopes`, its
name, and with `runner_scopes` its roles, os and arch; on any machine with a runner of the repository or its owner, that
runner's labels and the machine's name; any other admin runner's label of the repository, on any machine; and one GitHub
gives runners (`self-hosted`, `windows`, `x64`, `linux`, `macos`). A write to the other runner is refused the same way.
The run also fails, before anything changes, on one of the role's Windows labels (`fleet`, the machine's name). So no
job meant for another runner lands on it. **The account** is
the local user `<account>`, made by the play with a fixed description (`$AccountMarker` in the script): in
`Administrators` (by its SID, `S-1-5-32-544`), allowed to log on as a service, denied interactive and
remote-interactive logon, its password never expiring and not changeable by the user. A user of that name without the
description (a person's, or a built-in one) is never changed: the run fails with `ACCOUNT-NOT-OURS`; nova-config
refuses Windows' built-in names and the machine's user. A service runs with its account's full administrator token
(services are not filtered by UAC).

**The directory** is the admin's alone, and it is never opened, not even for a moment. Every other runner's job runs
as `NETWORK SERVICE`, which may add files to any folder under `C:\ProgramData`, and under `C:\` a folder inherits write
access for every signed-in account: a file such a job put in the admin runner's directory, or a binary it changed
there, would run as an administrator, and so would a `Directory.Build.targets` or `NuGet.Config` it put in any folder
above it (MSBuild and NuGet read them from every folder above a checkout). So the admin root is directly under `C:\`,
where on a default Windows those accounts may make a folder but not a file, and the install and logon steps prove that
first (`[NovaTree]::Above`): no folder above the admin root may let `NETWORK SERVICE`, SERVICE, LOCAL, Authenticated
Users, Users or Everyone (the openers) make, change or delete a file in it, hold a folder one of them owns (made by one
of them) or whose owner cannot be read, or hold a file one of them may change; else `ABOVE-OPEN <path> ...` fails the
run. Before that proof the install step brings the drive root back to Windows' default where an allow entry on the root
itself gives an opener more than making a folder (`ROOT-ACL <drive> ok|set`: a machine whose `C:\` gave Authenticated
Users Modify on the drive itself, so any job could put a `Directory.Build.props` there, is narrowed to that). A folder
an opener has made in `C:\` (made before, or one still there such as an empty `C:\tmp`) is `ABOVE-OPEN`, and the
fleet admin deletes it. The folders a build tool reads in every folder above its own and that an opener could make at
the root while an admin job runs, `.cargo` (cargo's `config.toml`), `.git` (a repository, its hooks and config, for any
git run where none is below) and `node_modules`, are made at the drive root sealed to SYSTEM and `Administrators` and
empty (`Seal-DriveRootFolders`; one found otherwise is `PLANTED`), so no opener can make one; and the job-started hook
refuses every admin job unless each is there in exactly that state (owner, list, nothing inherited, empty), absent too.
MSBuild and NuGet read files there, which the root does not let those accounts make. Then the install step makes `C:\nova-admin-runners` and the runner's directory sealed in
the call that creates them: owned by `Administrators`, nothing inherited, full control for SYSTEM and `Administrators`,
and on the runner's directory its account. One that was already there and is not sealed so was made by someone else
and is never used or changed: `PLANTED <path> ...` fails the run and names the command that deletes it. Nothing in
the directory is ever reset or repaired. The runner zip is copied from the cache into the directory, that copy is
hashed against the pin, and the runner is extracted from that same copy. Registration passes `--disableupdate` and not
`--runasservice` (which would grant `NETWORK SERVICE` the directory and start the listener as `NETWORK SERVICE`); the
logon step makes the service. On every run, before the service is given the account, the whole tree is proved: the two
directories hold only those entries, and everything under the runner's directory is owned by SYSTEM, `Administrators`
or the account, inherits, and has no entry of its own; else `ACL-OPEN <path> ...` fails the run. Every file the copied
zip lists must still be that file, with nothing else in `bin` or `externals`, else `TAMPERED <path> missing|changed|extra`.
A new pin replaces `bin` and `externals` from a new copy while the runner is idle (`UPGRADE-OWED <dir> busy` while a
job runs). Every entry of its job `PATH` (the machine's `PATH` when `github_runner_windows_path` is empty), and the
folders of the tools a build may run from outside it (`github_runner_win_admin_tools`: the ccache folder and its
`msvc`, whose `cl.exe` MSBuild runs when a build sets `CLToolPath` there), must be owned and writable by none of the
openers, and so must every file in it, and no folder above it may be owned by one or let one delete in it or change
its permissions (where an entry is missing, the folder above it, where it could be made): else `PATH-WRITABLE <entry>
sid=<sid>|owner=<sid> at=<folder>` or `PATH-WRITABLE <entry> file=<file> ...` fails the run. The runner-packages play
seals the ccache folder for this (owned by `Administrators`, nothing inherited, read and run for Authenticated Users and
Users), before it copies the binaries in and again after, and unpacks the release on the WSL side, which no Windows job
reaches. The checks themselves (`NovaTree` in `runner-windows.ps1`) are tested on fake ACLs by
`TestFunctionalWindowsSecurityDecisions` (`testdata/winsec`).

**The password** is a value in the machine's own seat, never typed and never shown. The play reads the seat's names
first (`nova-secrets names`, no value read); a seat without it stops the run before anything changes, naming the
commands to run on the control node: a generated value piped into `set` (the `Nw1-` prefix meets Windows' complexity
rule), a `grant` to the machine's seat, the store's push, and the refresh:

```
{ printf 'Nw1-'; openssl rand -hex 24; } | nova-secrets set NOVA_WINRUNNER_CI_ADMIN_PASSWORD --store S --key K --pins P --as control
nova-secrets grant NOVA_WINRUNNER_CI_ADMIN_PASSWORD --to bench-1 --pins P --store S --key K --as control
git -C S push
nova-fleet secrets-refresh -- -e nova_seal_store=S
```

On the machine the value reaches `powershell.exe` only in its environment: `nova-secrets exec --only <secret> -- env
WSLENV=<secret> powershell.exe ...`, where `WSLENV` hands that one variable through interop. The script removes it from
its environment as it reads it and hands it only to method calls inside its own process (a `SecureString` built a
character at a time, `LogonUser`, `CreateService`, `ChangeServiceConfig`), never to a cmdlet parameter, which module
logging would record; the tasks are `no_log`. `config.cmd --windowslogonpassword` is never used, since it would put the
password in an argument. Two lines per admin runner: `ACCOUNT <machine> <account> account=created|updated|ok
rights=ok|+<right>,... admin=added|ok` (an existing account whose stored password does not log it on as a service gets
the stored one: `updated`), then `LOGON <machine> <dir> ok|set|created account=.\<account> restart=no|done|busy
acl=protected service=<name>` (`created`: the service was made, with the name `config.cmd` gives one). The service's
logon (account and password) is set on every run, so a run cut off between the two
steps never leaves the service on an old password. It is restarted only while no job runs, and only when the account
step said `updated` or `created` (an account made anew, its service left from the old one), the service had logged on
as another account, or its listener runs as another user;
`restart=busy` leaves that to the next run. `--check` reads the names and prints the plan; it changes no account.

**Removing an entry** from `windows_admin_runners` does not retire its runner or its account: the play no longer
looks at them. Retire one by hand. Take a removal token with the control node's gh (`gh api -X POST
repos/<owner>/<repo>/actions/runners/remove-token -q .token`) and hand it to `config.cmd remove` in the runner
directory on its stdin, as `ACTIONS_RUNNER_INPUT_TOKEN` (never an argument). Then, in an elevated PowerShell on the
machine, delete the service (`sc.exe delete <service>`; `Get-CimInstance Win32_Service` finds it by the directory in
its path), the directory (`Remove-Item -Recurse -Force C:\nova-admin-runners\<slug>-<account>`) and the
account (`Remove-LocalUser -Name <account>`).

**Which jobs run on it** is decided on the machine, in the runner's sealed directory, never by the workflows it
guards. The install step writes the entry's workflow to `.nova-ci-rules\admin-workflow`, and the job-started hook
(`nova-ci-rules.ps1 started`, on a runner holding that file or whose hook runs as an administrator) refuses, before
anything else runs, every job but a `push`, `schedule` or `workflow_dispatch` job of `refs/heads/main` whose
`GITHUB_WORKFLOW_REF` is that workflow at `refs/heads/main` (owner and repository compared without case, the rest
exactly); with no `admin-workflow` it refuses every job. It also refuses every job while a folder above the runner
is owned by an opener (or its owner cannot be read, a hidden system folder aside), or cannot be listed, and unless the drive root's
`.cargo`, `.git` and `node_modules` are sealed and empty as the install step made them. A refusal is
`::error::CI rule: <why>`, and the hook then ends the job's `Runner.Worker`: the runner adds the hook as a pre-job step,
and a failed one fails the job but still lets its `if: always()` and `if: failure()` steps run (actions/runner,
`JobExtension.cs`), so ending the worker is what keeps every step of a refused job from running. So a pull request, a branch, a tag or another workflow never runs as an
administrator, whatever label it names. GitHub still gives the runner `self-hosted`, `Windows` and `X64`, so in a
repository with an admin runner every ordinary Windows job should name a label of its own runners as well (such as
`fleet` or a `windows_runners` label): a job that lands on the admin runner by those labels is refused, not run.

### The stage directory

Every script the role runs elevated on the Windows side (`runner-windows.ps1`, and `nova-ci-rules.ps1` with its two
hooks) is staged in `C:\nova-stage` (`github_runner_wsl_stage_dir`), never under `C:\ProgramData`. There every user may
add files to a folder, so a job of an ordinary runner (`NETWORK SERVICE`) could make the stage folder first, or put
its own script in it, and the play would run that script as an administrator. The role's `tasks/wsl-stage.yml` makes the
directory sealed in the one call that creates it: owned by `Administrators`, nothing inherited, full control for SYSTEM
and `Administrators` only. It copies the scripts in through `/mnt/c`, and every elevated call is
`<stage check> && powershell.exe ... -File C:\nova-stage\<script>`. The stage check is `files/stage-check.ps1`, handed
to `powershell.exe` as `-EncodedCommand` so it is never a file anyone could change. It proves, the moment before each
call:

- every folder above `C:\nova-stage` is owned by SYSTEM, `Administrators` or TrustedInstaller, and no one else (not
  `NETWORK SERVICE`, SERVICE, LOCAL, Authenticated Users, Users, Everyone, This Organization or a service's own SID)
  may delete it, rename it, delete what is in it, or change its permissions or owner. Adding a file or a folder to
  `C:\` is not refused: it lands beside the stage directory, never in it (captain's `C:\` gives Authenticated Users
  Modify, which is that and no more);
- the directory is as the play makes it;
- everything in it is a file, not a link, owned by SYSTEM, `Administrators` or the account running the play, with
  only the entries it inherits from the directory (SYSTEM and `Administrators`);
- each script has the sha256 of the role's own file on the control node.

A refusal fails the task and nothing is run; nothing found is ever changed or repaired:

- `STAGE-OPEN <folder> sid=<sid>|owner=<sid>|unreadable=<why>`: someone else could take the stage directory's path;
- `STAGE-PLANTED <path> owner=<sid>|inherited=yes|ace=<sid>|folder=no|file=no|unreadable=<why>`: the directory, or
  something in it, was not made by the play. Because `C:\` lets any account make a folder, a job of an ordinary runner
  can make `C:\nova-stage` before the play does; the play then refuses until an administrator deletes it. Delete it
  in an elevated cmd with `rmdir /s /q C:\nova-stage`, which removes a link inside it without following it (Windows
  PowerShell's `Remove-Item -Recurse` follows one and deletes what it points at), and run again;
- `STAGE-CHANGED <path> missing|sha256=<hex>`: a staged script is not the role's.

`C:\ProgramData\nova-runner-stage` and `C:\ProgramData\nova-ci-rules-stage` are never read, run or trusted; the play
leaves them where they are on a machine that has them, and an administrator may delete them by hand (`rmdir /s /q`).
The decisions in `stage-check.ps1` are tested on fake ACLs by `TestFunctionalStageCheck` (`testdata/stagecheck`); the
part that reads the real disk (`StageDisk`) runs only on Windows, when the play runs.

### A plain Windows host

A machine with no WSL (its record's `os` is `windows`, its `user` an administrator, its `address` where its OpenSSH
answers with PowerShell as the shell) gets the same runners the same way. nova-config's inventory gives it
`ansible_shell_type: powershell` and puts it in the group `windows` only, never `bench`, `runner` or `services`
whatever its roles; `secrets-refresh`, `ssh-names`, `seat` and `tailscale` skip it, so no play written for Linux or
macOS reaches it (its CI rules are kept by this play, not by `ci-rules`). The play stages the same scripts into the
same sealed directory with `tasks/windows-stage.yml` (the same `stage-check.ps1`, run with
`ansible.windows.win_command`; `win_copy` stages) and runs the same `powershell.exe` command lines with `win_command`.
`win_command` cannot join two programs with `&&`, so each elevated call is the task straight after a task that runs
the stage check; the directory it proved is one only SYSTEM and Administrators can change. The token is on stdin only
(pipelined, `no_log`). It gets no keepalive and no page file step. The `ansible.windows` collection is in
`requirements.yml`.

### The Windows page file at a fixed size

`nova-fleet windows-runners -- -l <machine> -e nova_windows_pagefile_mb=<n>` turns off Windows' page file management
and fixes `C:\pagefile.sys` at `<n>` MB (initial = maximum). Without it the page file is left as it is.

Why: a system-managed page file shrinks when it is idle, and the commit limit shrinks with it. The WSL VM and every
Windows job draw on that limit, so jobs fail for memory while RAM is free. On captain on 2026-11-12 the limit fell
from 123.6 GB to 72.5 GB.

It prints `PAGEFILE <machine> ok|set size_mb=<n> active_mb=<allocated now> restart=owed|no`, then `COMMIT <machine>
limit_gb= free_gb=`. `restart=owed` means Windows has not applied the size yet. Nothing here restarts the machine:
a person picks the moment. `--check` prints `PAGEFILE-PLAN`.

### Application Verifier image settings

Application Verifier keeps its settings per image name in HKLM Image File Execution Options, which only an
administrator may write; the Windows runners run as NETWORK SERVICE. So
`nova-fleet windows-runners -- -l <machine> -e '{"nova_windows_appverif_images":["<stem>_appverif.exe",...]}'`, on a
WSL machine, enables exactly `github_runner_win_appverif_layers` (Basics: Handles, Heaps, Leak, Locks, Memory,
Threadpool, TLS) for those image names (each must end `_appverif.exe`) and turns the machine-wide LogToFile on. Without
it the settings are left as they are; nothing here removes one. The verified CI legs copy their binaries to those
names and run them as the ordinary runner; the binaries under their own names stay unverified. The repository's own
docs give its names (rocketnet: `tools/windows/appverif_run.py`, rocketnet_{functional,test,test_iocp,test_lifecycle}_appverif.exe). A stop ends the process with STATUS_VERIFIER_STOP and is logged to `%USERPROFILE%\AppVerifierLogs` of the
process, which `appverif -export log` reads without elevation. It also removes the empty keys appverif left for the
old per-run copies (`<stem>_appverif_<pid>.exe`).

It prints `APPVERIF <machine> <image> ok|set layers=...` per image and `LOGTOFILE <machine> ok|set stale_removed=<n>`;
`--check` prints `APPVERIF-PLAN`.

### Visual Studio components

A CI matrix that builds with more than one MSVC toolset needs each toolset's component in the machine's Visual Studio.
`nova-fleet windows-runners -- -l <machine> -e '{"nova_windows_vs_components":["<installer component id>",...]}'`, on a
WSL machine, adds each id that vswhere does not find on the machine's one Visual Studio instance, with the installer's
`modify` (the installed version, no product update; nothing installed is removed or changed). The installer changes
files a build may be reading, so the verb refuses while any `Runner.Worker.exe` runs on the machine
(`VSCOMPONENT-BUSY`, nothing changed): drain the runners first (take the label their jobs ask for off each one, let
running jobs finish), run, then put the labels back. Without the variable Visual Studio is left as it is. nova-config
has no field for components, so the run command with its list is the machine's record of them, kept in its change log.

It prints `VSCOMPONENT <machine> <id> ok|added version=<instance version> restart=no|owed` per id; `--check` prints
`VSCOMPONENT-PLAN`. `restart=owed` is the installer asking for a restart; nothing here restarts the machine.

### WSL held running from boot

WSL starts a distro only when something on Windows asks for one, and stops it when the last `wsl.exe` holding it ends
(a WSL update from Windows Update does this). So the same play gives every WSL machine with interop, whether or not
its record names `windows_runners`, one scheduled task on the Windows side: `WSL2 keepalive (<distro>)`, which runs
`wsl.exe -d <distro> -u <login> --exec /bin/sleep infinity` (under `conhost.exe --headless`, preferring the machine-wide
`C:\Program Files\WSL\wsl.exe` over the `System32` alias) as the Windows account that started WSL, logon type S4U with
`RunLevel` `HighestAvailable`, after granting that account `SeBatchLogonRight` through the LSA so Task Scheduler starts
the task elevated at cold boot with nobody signed in and no password stored. Its boot trigger repeats every minute with `IgnoreNew`, so WSL is up at boot and is
started again within a minute after a WSL update, a `wsl --shutdown` or a reboot inside the distro; inside it systemd
starts the services as at any boot (a login's units need lingering, which `join` sets). The distro is the running one
whose `/etc/machine-id` is this machine's (`github_runner_wsl_machine_id_file`), read through `\\wsl.localhost`; none is
`NO-DISTRO` and fails the run. Each of its guest distros (below) gets a task of its own the same way, found by its
name (`-Distro`), and the run waits up to 2 minutes for each guest's `sshd` to answer on its port. One line per
distro: `KEEPALIVE <machine> <distro> ok|set|started|batch-right task=<name>`.
`--check` reads nothing on the Windows side and prints `KEEPALIVE-PLAN <machine> machine-id=<id> user=<login>`.

### WSL self-heal watchdog and Windows OpenSSH

A wedged `WslService` or Hyper-V utility VM leaves `wsl.exe` alive while guest execution and WSL `sshd` stop answering,
so `IgnoreNew` on the keepalive task alone does not recover it, and SSH to port 22 reaches only WSL. Alongside the
keepalive, `windows-runners` (`tasks/wsl-watchdog.yml`, `files/wsl-watchdog.ps1`) sets three standard guards on every WSL
machine with interop:

1. **The `SYSTEM` watchdog ladder** (`WSL2 watchdog (<distro>)`, modeled in `cmd/nova-fleet/tla/WslWatch.tla` and
   trace-bound by `WslWatchTrace.tla`). Runs as `NT AUTHORITY\SYSTEM` (`S-1-5-18`) every minute from boot and on a
   repeating 1-minute timer with a hard `ExecutionTimeLimit` of `PT5M` (never `PT0S`, so a hung OS call cannot wedge the
   task under `IgnoreNew`) and millisecond process and socket timeouts on every `wsl.exe`, `schtasks.exe`, `sc.exe` and
   `tailscale.exe` call. Each tick starts any stopped automatic `actions.runner.*` or `sshd` service, probes WSL2
   (for this distro and each of its guest distros: its keepalive task `Running`, `wsl.exe -d <distro> -u <login> --exec
   /bin/true` within 10 s under the WSL owner's elevated token—or an LSA `MSV1_0_S4U_LOGON` token with `LoadUserProfileW`
   when nobody is signed in—plus a 5 s TCP banner check on its `sshd`'s port; WSL2 is up when every one of them answers,
   `WslUp` in the model) and Windows Tailscale (classifying local faults versus remote coordination, relay or ISP outages
   as `netwatch` does). Tailnet reach is judged by the data plane: `tailscaled` running and a peer answering
   `tailscale ping` (DERP allowed) is healthy whatever `Self.Online` says; `Self.Online` is the coordination server's
   view of the node and reads `False` through a routine control reconnect while peers still answer (on one machine that
   began ten needless reboots in 2026-12; `WslWatch.tla`'s `Blip`, reversed witness `SelfGate`). After
   `github_runner_wsl_watchdog_threshold` (2) consecutive misses, or that plus `github_runner_wsl_watchdog_tail_grace` (3)
   when WSL2 is up and only the tailnet missed (a grace for transient tailnet faults):
   - **Rung 1**: stops every distro's keepalive task, runs `wsl.exe --shutdown` (all of them run in one VM), terminates
     lingering `wsl`/`wslhost`/`wslrelay` processes, restarts `WslService` and starts every `WSL2 keepalive (<distro>)` again (when WSL2 itself is healthy and only
     Windows Tailscale missed, Rung 1 restarts only the Windows `Tailscale` service). Tailscale is restarted properly:
     `sc stop`, then `sc query` until `STOPPED` (30 s; then `taskkill /F /IM tailscaled.exe` and 10 s more), and only
     then `sc start` and `sc query` until `RUNNING` (30 s). A service that never reached `STOPPED` is never started (a
     start sent while the stop is pending is refused and leaves `tailscaled` down, which Rung 2 would then reboot for;
     reversed witness `RacyRestart`, property `NoSelfInflictedReboot`). Logged as `TAILSCALE-RESTART stop=STOPPED(<ms>)
     stop_rc=<rc> start_rc=<rc> state=RUNNING(<ms>) ok=True` (or the step that failed) and kept in
     `C:\nova-watchdog\tailrestart`, which Rung 2's log line quotes (`after restart: ...`).
   - **Rung 2** (after `github_runner_wsl_watchdog_backoff` ticks when WSL2 or local Windows Tailscale still fails, that
     is Tailscale confirmed down after that restart):
     reboots Windows (`shutdown.exe /r /t 5 /f`), bounded by `github_runner_wsl_watchdog_max_reboots` (2) reboots in
     `github_runner_wsl_watchdog_window` (21600 s) and the same count in a single outage. Once spent, the watchdog
     writes `C:\nova-watchdog\ALERT` and halts until a healthy tick or until an administrator deletes `ALERT`. An
     operator hold file in `C:\nova-watchdog\hold.d` always defers the reboot; a `Runner.Worker` defers it while WSL2 is
     healthy, and does not block recovery when WSL2 is dead (where a Windows worker may be wedged on WSL interop).
     State and capped logs (`watchdog.log`, 256 KiB) live in `C:\nova-watchdog`, created sealed to `SYSTEM` and
     `Administrators`.
   - **A forced dry tick** acts on nothing and shows the ladder's decisions: copy `config.json` to a scratch directory
     and run `wsl-watchdog.ps1 -Action tick -WatchdogDir <scratch> -Dry -DryObs <backend>,<self>,<peers>,<control>`
     (for example `running,False,True,answers`, a control reconnect: no miss) as an administrator; `-DryObs` is refused
     without `-Dry`.
2. **Unattended Windows host settings**: AC standby and hibernate timeouts set to `0` (`powercfg`), kernel bugcheck
   `AutoReboot = 1` (`HKLM\SYSTEM\CurrentControlSet\Control\CrashControl`), Windows Error Reporting `DontShowUI = 1`,
   and `tailscale.exe set --unattended` (`ForceDaemon = true`) when Windows Tailscale is installed.
3. **Out-of-band Windows OpenSSH (`sshd`): off by default**. Win32-OpenSSH (9.5p2) offers only curve25519 and nistp
   key exchange, with no ML-KEM, so Windows is reached through WSL2 `sshd` (`mlkem768x25519-sha256`) and interop
   (`ssh <machine> /mnt/c/Windows/System32/cmd.exe /c ver`, or `powershell.exe`). With `github_runner_win_sshd_port` at
   `0` (the default) the play stops the Windows `sshd` service and sets it `Disabled`, removes the Windows Firewall
   rule `nova-fleet-winssh-tailscale`, keeps the stock `OpenSSH-Server-In-TCP` disabled, purges any
   `C:\ProgramData\ssh\administrators_authorized_keys` left from an earlier port, and deletes any DSA host key
   (`ssh_host_dsa_key`); `tailscale-acl.hujson` grants no `tcp:2222` but to the forge on git-robot. With `-e github_runner_win_sshd_port=<port>` it is
   on: Windows OpenSSH `sshd` installed, `Automatic` (with
   `DelayedAutostart` cleared) and `Running` on that port (separate from WSL2 `sshd` on 22),
   `PasswordAuthentication no`, host private keys (`ssh_host_*_key`) and `C:\ProgramData\ssh\administrators_authorized_keys`
   populated from `nova_control_ssh_pubkey` (else the machine login's `~/.ssh/authorized_keys`) and sealed strictly to
   `SYSTEM` and `Administrators`, config verified with `sshd.exe -t -f` before write, stock `OpenSSH-Server-In-TCP`
   disabled, and Windows Firewall rule `nova-fleet-winssh-tailscale` allowing that TCP port strictly from `100.64.0.0/10`
   and `fd7a:115c:a1e0::/48` (add a `tag:control` grant for that port to `tailscale-acl.hujson`).
   Reach Windows `sshd` as the Windows Administrator account (`ssh -p <port> <win-admin>@<machine>`; `ssh-names` sets the
   WSL Linux login on port 22).

Receipts: `WATCHDOG <machine> <distro> ok|set task=WSL2 watchdog (<distro>) limit=PT5M dir=C:\nova-watchdog guests=<distro>,...|-`,
`UNATTENDED <machine> ok|set sleep=off crash_autoreboot=1 wer_noui=1 tailscale_unattended=yes|absent`, and
`WINSSH <machine> ok|set off service=disabled firewall=closed dsa=absent|deleted keys=absent|deleted` (or, on,
`WINSSH <machine> ok|set port=<port> auth=key-only keys=<n> firewall=tailscale service=running admin=<win-admin>`). Under `--check`, nothing
on Windows is touched and the play prints `WATCHDOG-PLAN` and `WINSSH-PLAN`.

### A WSL guest distro

WSL's interop lets any login of a distro run Windows programs as the Windows account that started WSL, `wsl.exe -u root`
among them, so in a distro with interop on a runner login of its own is no barrier: a CI job there has root and
Windows. The distro the fleet manages Windows through keeps interop (the keepalive, the watchdog and the Windows
runners are set through it, since Win32-OpenSSH has no post-quantum key exchange). CI runs in a second distro of the
same Windows with interop off, a guest, recorded as a machine of its own:

```
nova-config machine add <machine>-ci --user <login> --admin root --address <the host's address> --os linux --arch amd64 \
  --roles '' --wsl_host <machine>:2022 --runner_scopes '<url>=<count>[:<label>+...],...' --runner_env '<json-object>'
```

`wsl_host` is `<host>:<port>` (cmd/nova-config/README.md): the machine whose distro has interop on, and the port the
guest's `sshd` listens on. WSL2 distros share one VM, one kernel and one network (mirrored networking shares the
Windows host's), so the guest has its host's address and a port of its own; the inventory gives it `ansible_port`, and
the tailnet policy's own tests (`tailscale-acl.hujson`) hold `tcp:2022`, the port a guest takes, open from `tag:control`
and shut from `tag:runner`. The guest's name is its distro's name on Windows.

**Made from its host.** `windows-runners` on the host (`tasks/wsl-guest.yml`), before the keepalive:
1. where no distro of the guest's name is registered, `runner-windows.ps1 -Action guest` downloads Ubuntu's WSL root
   file system (`github_runner_wsl_guest_rootfs_url`, checked against `github_runner_wsl_guest_rootfs_sha256`) and
   imports it (`wsl.exe --import`) into `github_runner_wsl_guest_dir\<name>` (`C:\nova-wsl\<name>`), that folder and
   its parent made sealed to `SYSTEM` and `Administrators` first, so no Windows runner's job (`NETWORK SERVICE`) can
   change the disk the guest boots from; a registered distro is left as it is;
2. as root inside it (`wsl.exe -d <name> -u root`, `files/wsl-guest-setup.sh`): `/etc/wsl.conf` written whole, systemd
   on, the login the default, its hostname its name, `[interop] enabled=false`, `appendWindowsPath=false`,
   `[automount] enabled=false`; the login with a locked password and no sudo, and it and root (the guest's admin login,
   its row's `--admin root`: "The admin login") authorizing the control node's key alone (the `controlkey` role); the
   guests' runner uid (`github_runner_wsl_guest_uid`) free in the host distro, else `WSL-GUEST` stops the run; `openssh-server` listening on the port (`/etc/ssh/sshd_config.d/10-nova-wsl-guest.conf`,
   `ssh.service` rather than `ssh.socket`; once `openssh` has switched the guest to nova-sshd, the distro's units are
   left as that switch set them);
   its ed25519 host key, read inside it the same way (as a provider's console shows a new machine's), is pinned in the
   control node's `~/.ssh/known_hosts` at `[<address>]:<port>`, so the first play over its own `sshd` checks a key that
   proves which machine it is;
3. stopped (`wsl.exe --terminate`) when either changed, so it starts again on them.

A guest is not `join`ed (join gives the login sudo, and a guest's row names its admin from the start): the plays a join
runs after its login (`install`, `seat`, `secrets-refresh`, `runner-packages`, `sdk-toolchain`) are run on it by name.

Lines: `GUEST <host> <name> ok|imported dir=<dir>` and `GUEST-SETUP <host> <name> wslconf=ok|set user=ok|made keys=<n>
upgraded=<n> autoupgrade=ok|set sshd=ok|set restart=owed|no` (`GUEST-OPEN`, exit 11, when an ordinary Windows account may
write, own or move aside the guest's folder or one above it, checked on every run); `--check` prints `GUEST-PLAN <host> <name> user=<login> sshd_port=<port> ...`. Then the
keepalive and the watchdog hold it as they hold the host (above), and its Windows side is audited on the host. Every
play that reaches the guest itself does so over its own `sshd`; on it `windows-runners`, `audit`'s Windows check,
`tailscale` and the firewall do nothing (its node and its firewall are the host's Windows, and a rule set in it would
bind the host distro), `openssh` leaves WSL unless `-e nova_openssh_wsl=true` and then switches the guest on its own
`ansible_port` (keeping `ssh.socket` off so port 22 stays the host distro's), and `ssh-names`
writes its block as `Host <name>` with `Port <port>` and its keys at `[<address>]:<port>`.

**Its runners.** The guest's record names them like any Linux machine's, and `github-runners` sets them on the guest
itself as `ghrunner` (`github_runner_record_login`; "The runner login"), with uid `github_runner_wsl_guest_uid` (2101),
one no login of the host distro may hold: the nftables table that refuses the runner login's ssh to the tailnet
matches by uid in the network the two share. Before anything is changed, on the guest or on any WSL distro whose
runners are a login of their own, it proves interop off in the distro as it runs (`tasks/wsl-guest-check.yml`):
`/etc/wsl.conf` says `[interop] enabled=false`, `appendWindowsPath=false` and `[automount] enabled=false`; no
`/run/WSL/*_interop` socket (WSL makes none when interop is off); no `WSL_INTEROP`; no Windows drive (`drvfs`) mounted.
Any of them wrong fails the run, `RUNNER-LOGIN-WSL-INTEROP <machine>: <what>`, naming the play that sets it. The
kernel's `WSLInterop` binfmt entry is not read: a host distro with interop registers it for the one kernel every distro
shares, and it runs nothing without the distro's own socket.

**Vsock.** Interop off is not the whole wall: every distro of the one VM opens `AF_VSOCK` sockets to the Windows host
(CID 2), where WSL serves drvfs on fixed ports, `C:\` as the Windows account that started WSL, to any process that
speaks 9p, interop or not. So each runner unit on WSL2 shuts the three routes to such a socket with seccomp filters every
process of a job inherits and cannot drop: `RestrictAddressFamilies=~AF_VSOCK` (socket(2)),
`SystemCallArchitectures=native` (socketcall through the 32-bit entry, `int 0x80`, which the family filter does not
see) and `SystemCallFilter=~io_uring_setup io_uring_enter io_uring_register` (an io_uring's `IORING_OP_SOCKET`; with
`SystemCallErrorNumber=EPERM`, so a program falls back). No CI job these runners take uses io_uring or a 32-bit
program (`LimitMEMLOCK=infinity` is rocketnet's, whose Linux runners are not on a guest). A runner login of its own has
no other way to start a process: no user
manager (masked, never lingering), no ssh (`DenyUsers` and the nftables table), no password, no sudo, and a job's file
system read-only for cron and at. After the units are written, `github-runners` proves it (`tasks/wsl-vsock-check.yml`): each unit
of the login has the three properties, no daemon-reload owed, and its running process carries seccomp filters
(`/proc/<MainPID>/status` `Seccomp: 2`; a changed unit not yet restarted, such as a held runner, fails); and
`files/vsock-probe.py`, run as the login under the same properties, tries each route in a child of its own
(`socket(AF_VSOCK)`, a 32-bit `socketcall(SYS_SOCKET, AF_VSOCK)`, `io_uring_setup`), none of which may be open, with a
witness run without them showing what the probe sees. Anything open fails the run (`RUNNER-VSOCK-OPEN`). Line:
`RUNNER-VSOCK <machine> <login> units=<n> shut=af_vsock=refused,socketcall32=killed-sig31,io_uring=refused
witness=...`. By hand on the guest:

```
sudo systemd-run --quiet --wait --pipe --collect -p User=ghrunner -p RestrictAddressFamilies=~AF_VSOCK \
  python3 -I -c 'import socket; socket.socket(socket.AF_VSOCK, socket.SOCK_STREAM)'   # must fail: Address family not supported
```

**WSLg.** `/mnt/wslg` (its sockets and runtime dir) and `/mnt/wsl` are tmpfs mounts every distro of the VM shares, so the
lockdown scan reads them as well as the real file systems, and the host's `windows-runners` turns WSLg off in the
Windows account's `.wslconfig` (`[wsl2] guiApplications=false`; `WSLCONFIG <host> guiApplications=false
ok|set restart=owed`: it applies once WSL restarts, which the play never does).

**Its packages.** `wsl-guest-setup.sh` runs `apt-get full-upgrade` on every run and keeps `unattended-upgrades` on.

**What it reaches on its host.** One network: the host distro's listeners and, with mirrored networking, Windows' own,
loopback ones too. On a Windows 11 host with the fleet's host distro, read with `ss -ltnupx` and `Get-NetTCPConnection
-State Listen`: in the host distro sshd (22), Redis on loopback (6379, password), systemd-resolved (53) and its unix
sockets (those are not the guest's: unix sockets live in each distro's own `/run`; one abstract socket, systemd-udevd's,
is per distro too); on Windows RPC (135), SMB (139, 445), the RPC endpoint ports (49664-49747), Windows' own
loopback services (127.0.0.1: ZeroTier's API, vendor agents) and whatever the person installs. Each answers only
with its own authentication; none is opened by the guest's settings, and none is closed by them either.

**The host's runners.** The host distro keeps interop, so its own runners (`runner_scopes`) run as its login, which
is the Windows account's equal: give it only jobs that need Windows from Linux, on a label of their own that no other
job names, registered into a GitHub runner group restricted to that one workflow at `refs/heads/main` (`@<set>/<group>`
in the scope; the group's workflow list is GitHub's, set with `gh api`), and nothing else. `github-runners` reads
every group a scope names back from GitHub before any runner of it is set (`tasks/group-check.yml`): the group must
exist; runners that act as the Windows account must be in one restricted to workflows, each at `refs/heads/main`; and a
group named in `github_runner_group_workflows` must allow exactly its list. Runners that act as the Windows account also
carry only the scope's own labels (`:=<label>`). Once the scope's runners are set, every one of them must be in the group
on GitHub (`tasks/group-members.yml`: a registered runner keeps the group it was registered into), else
`RUNNER-GROUP-MEMBERS`. Else `RUNNER-GROUP-REFUSED`, nothing
changed; each group read prints `RUNNER-GROUP <machine> <group> restricted=<bool> workflows=<list>`.

**Removing a guest** from the record (`nova-config machine remove <name>`, or `--wsl_host ''`) does not retire it: the
next `windows-runners` on the host watches it no longer, and nothing else looks at it. Retire it by hand, after its
runners are retired (`github-runners` with its `runner_scopes` cleared first): in an elevated PowerShell on the host
Windows, `schtasks.exe /Delete /TN "WSL2 keepalive (<name>)" /F`, `wsl.exe --unregister <name>` (its disk goes with it)
and `Remove-Item -LiteralPath C:\nova-wsl\<name> -Recurse -Force`.

What the guest does not separate: it shares the host distro's kernel and network. A root exploit of that kernel in a
job reaches the host distro and through it Windows; a service the host distro listens with on loopback is the guest's
loopback too (mirrored networking adds Windows' own).

## CI rules

Every runner nova-fleet sets up enforces the fleet's CI rules itself, so a repository cannot opt out by forgetting a
line of YAML. The `github-runners` play applies them to each runner it sets up; the `ci-rules` play applies them to
every runner running on the machines named, whoever registered it (`nova-fleet ci-rules -- -l <machine>,...`).

| Event | Rule |
|---|---|
| `push` | runs only on a branch matching `github_runner_ci_push_branches` (default `main`, `v2` and `sprint/*`, one segment) or a tag; any other ref is refused before the first step: `::error::CI rule: push CI runs only on main, v2, sprint/* and tags, not <ref>; ...` (a card branch gets CI through its pull request) |
| `push`, `pull_request`, `merge_group` | the job finishes within `github_runner_ci_limit_seconds` (default 120) of job wall time, counted from the end of the job-started hook; past it every process under the job's `Runner.Worker` is stopped and killed, each second until the job ends, and the job fails at the job-completed hook: `::error::CI rule: per-commit jobs finish in 2m; move longer work to a nightly (schedule) workflow` |
| `schedule` | a caller named `nightly.yml`, `nightly-*.yml`, `*-nightly.yml` or `*-nightly-*.yml` (also `.yaml`) runs from 01:00 to 07:00 America/New_York. The `nightly-watch` report and other schedules have no time limit |
| `workflow_dispatch` | a dispatch marked with `inputs.nexus_nightly` runs in the window it names. Other manual runs have no time limit |
| any, on a Mac drawing from its battery | refused at the job-started hook, before the first step (`pmset -g batt` says `'Battery Power'`): a laptop on battery is about to be carried and may sleep with the job in flight; on AC, or without `pmset`, nothing changes. `::error::CI rule: <host> is on battery power ...; rerun it and another runner takes it` |

**Nightly window.** The runner checks the caller's `GITHUB_WORKFLOW_REF`, including for reusable workflows.
For a dispatch, the marker in `GITHUB_EVENT_PATH` is three fields separated by hyphens. They are the Unix
seconds at the window's opening, a decimal number and 16 lowercase hexadecimal characters. A missing or
malformed input leaves a dispatch manual. The Linux and macOS hooks use Python 3.9+ and the system time
zone database. Windows uses Eastern Standard Time with its daylight saving rules.

The start hook refuses a nightly outside its window, including a job queued past 07:00 or marked for
another night. Waiting for a build slot never extends the deadline. The watchdog uses that day's local
07:00, so the spring transition allows five hours and the autumn transition seven, starting with the first
01:00. The completed hook checks the deadline even if the job ended between watchdog checks.

**Measured, never enforced** (`.sh` hooks: Linux and macOS). At its end every job prints, into its own log and onto
the host's `~/.local/state/nova/ci-jobs.log`:
- On Linux, `MEMORY-PEAK host= runner= repo= workflow= job= run= secs= peak_mib= anon_mib=`: the largest memory.current
  and memory.stat `anon` of the runner's cgroup, sampled each second while the job ran.
- For a job over 100 s, `JOB-LOAD` with the same fields plus `load1= holders= why=`: the machine's load and its
  nova-reserve holders at the job's end.

Measuring runs in a subshell whose failure is dropped, so it never fails or delays a job. The sampler runs only under a
real `Runner.Worker` and ends with it.

**A sealed workspace is opened** (`.sh` hooks: Linux and macOS). A job that leaves a read-only directory (mode 555)
in its workspace stops the next job's `actions/checkout` from emptying it (exit 128 at checkout, on every later job).
The job-started hook gives the runner login `u+rwx` on every directory under `GITHUB_WORKSPACE` that lacks it, before
the checkout. It follows no symlink below the workspace, so nothing outside it changes. A failure is a `::warning::` line and
never fails the job. The `ci-rules` play does the same at once over every Linux runner's `_work` and prints
`UNSEALED <dir> dirs=<n>` for each one it fixed (`UNSEAL-LEFT <dir>` where a directory is another owner's).

**A stale git lock is removed** (`.sh` hooks: Linux and macOS). A git killed mid-write (a cancelled job, or the
watchdog at the limit) leaves its `*.lock` file in `.git`, and every later job of that repository on the runner exits
128 at `actions/checkout` ("Another git process seems to be running in this repository"). Before the checkout the
job-started hook looks in the `.git` directories of `GITHUB_WORKSPACE` (its own and those up to two levels down) for
regular `*.lock` files older than `NOVA_CI_LOCK_AGE_MIN` minutes (default 2; whole minutes only, anything else is a
`::warning::` and the default). It removes them only when the process
listing shows no git process (`git`, `git-*`) working in the workspace: by its working directory, a file it holds
open, or its `GIT_DIR`, `GIT_WORK_TREE`, `GIT_COMMON_DIR` or `GIT_INDEX_FILE` (`/proc` on Linux; `pgrep` and `lsof`
elsewhere, which see the working directory and open files only). A git process it cannot read whole, or no listing,
counts as a git working there. `find -P` removes each file itself (`-delete`), so no name is split at a newline and
no symlinked `.git` or `*.lock` is followed or removed; source lock files (`Cargo.lock`, `package-lock.json`) sit
outside `.git` and are never touched. Each file removed is printed as `CI rule: removed a lock left by a git that was
killed: <file>`, with control characters and `::` in the name made harmless so it cannot act as a workflow command. A
lock a git may hold, a listing that cannot say, or a `find` error is a `::warning::` line and the locks stay; none
fails the job.

**The job's directories are emptied at its end** (`.sh` hooks: Linux and macOS; `github_runner_ci_clean_workspace`,
from the machine record's `runner_env` key `NOVA_CI_CLEAN_WORKSPACE=on`; off when unset). A runner keeps each repository's workspace between jobs, so a machine with many
runners holds a checkout and its build trees per runner and repository (mini-m5 reached 98% on 2026-12-12). The
job-completed hook, after any chained hook, empties `GITHUB_WORKSPACE` and `RUNNER_TEMP`, keeping the directories
themselves. It empties only this runner's own: the workspace must be `<runner>/_work/<repo>/<path>` (two or more
levels down, its first part not one of the runner's `_` directories) and the temp directory `<runner>/_work/_temp`,
each reached with no symlink anywhere in its path. The removal runs inside the directory, entered once and checked to
be that physical path, and names entries relative to it. A read-only tree is opened first, as above. `rm -rf` removes a
symlink and never what it names. The runner's own `_runner_file_commands` in the temp directory stays. A runner
configured with a work folder other than `_work` (`config.sh --work`) is not supported: its jobs are left as they are,
with a warning. The hook prints `CI rule: emptied the job's workspace <dir> (<n> MiB)`. A workspace
it may not empty, or one it cannot empty, is a `::warning::` line; neither changes the job's result. What a workflow
keeps beside its workspace on purpose (an incremental build directory in `_work/<repo>/`) and the runner's `_actions`
and `_tool` are never touched. The next job's checkout fetches again.

**Build slots** (`.sh` hooks: Linux and macOS; `github_runner_ci_build_slots` and `github_runner_ci_build_repos`,
from the machine record's `runner_env` keys `NOVA_CI_BUILD_SLOTS` (0, unset, is no cap) and `NOVA_CI_BUILD_REPOS`
(owner/repo globs, blank separated), so they follow the machine whatever its runner login). A job of a repository that matches a glob takes one of
the machine's build slots at its job-started hook, after the chained hook and before the time limit is armed (so the
wait is not this rule's job time, though it counts toward a workflow's own `timeout-minutes`), and holds it until the job-completed hook or until its `Runner.Worker` is gone. At most that
many such jobs run at once, across every runner and login on the machine. The slots are nova-reserve's, in
`github_runner_ci_build_dir` (default `/var/lib/nova-ci-builds`; root's, mode 1777, made by the play, and a
`ReadWritePaths` entry of a sandboxed Linux unit; never under `/var/tmp`, which such a unit binds to each runner's own).
A process holds each slot (`nova-reserve ... -- nova-ci-rules.sh hold <worker>`), so the OS frees it when the holder
ends, however it ends. The completed hook ends nova-reserve, which passes the signal on and frees the lock. A job that waits prints `CI rule: waiting
for one of the <n> build slots on <host>`, then `CI rule: holds a build slot after <s>s: <slot>`. Another runner's
job (a Forgejo job, which has no hooks) shares the slots by running its build under `nova-reserve --dir
/var/lib/nova-ci-builds --slots <n> -- <build>`. No nova-reserve on PATH, no `Runner.Worker` above the hook, or a
refusal (a pool whose stored capacity differs: run `nova-reserve --dir /var/lib/nova-ci-builds set --slots <n>` while
no job holds a slot) is a `::warning::`, and the job runs without a slot. Nothing here fails a job.

Two limits of the listing. On macOS `lsof` shows a git's working directory and open files but not its environment, so
a git started elsewhere with `GIT_DIR` pointing into the workspace, holding no file open there, is not seen; only the
age guard stands between it and its lock. On a Linux machine where another login runs git (a shared bench), that
process's `/proc` entries cannot be read, so the listing fails and the rule only warns: no lock is removed there while
such a git runs.

Windows runners (`.ps1` hooks) do not remove stale locks. Every lock failure seen so far (amd-2, 2026-12-10) was on a
Linux runner. The `.ps1` hooks are a separate implementation with their own process model (no `/proc` or `lsof`;
open handles instead), and that guard would need its own tests on a Windows runner. A sealed workspace is likewise
`.sh` only. Port it when a Windows runner shows the failure.

The hooks enforce only these rows. That unit tests use no real time, sleep or network, and that unit and functional jobs
run in parallel, is the rule repositories follow; no hook checks it.

**How.** The runner's own job hooks (GitHub's "Running scripts before or after a job"): `ACTIONS_RUNNER_HOOK_JOB_STARTED`
and `ACTIONS_RUNNER_HOOK_JOB_COMPLETED` in the runner's `.env`, pointing at `job-started` and `job-completed` (`.sh`, or
`.ps1` on Windows) in `<runner dir>/.nova-ci-rules/`, beside `nova-ci-rules.sh` (`.ps1`), `limit` (the seconds), `push-branches` (the globs, blank separated), and, for the `.sh` hooks, `clean-workspace` (`on` or `off`), `build-slots`, `build-repos` and `build-dir`, which `apply` writes from `NOVA_CI_CLEAN_WORKSPACE`, `NOVA_CI_BUILD_SLOTS`, `NOVA_CI_BUILD_REPOS` and `NOVA_CI_BUILD_DIR` (the play sets them from the role's variables). A change to these files needs no runner restart: the hooks read them at each job. The
started hook arms a watchdog, a detached process that the completed hook stops; a job that ends in time leaves
nothing behind. A hook the `.env` held before is kept as `NOVA_CI_CHAIN_JOB_STARTED` / `_COMPLETED` and run from ours, in its
own process by its extension (after the push check, before the watchdog is armed, so waiting for a lock does
not consume a per-commit budget). Each started hook first stops any watchdog and verdict an earlier job left, so a runner that died mid-job
never fails the next one. A chained hook naming a file that is not there is
dropped from the `.env`, never chained (the unchain rule). The limit and the push branches are one value
each for the fleet (`group_vars` or `-e`), never per repository.

**Applying.** `nova-ci-rules apply` writes the hooks and the `.env`, and restarts a runner whose `.env` changed (the
runner reads `.env` only at start) by what supervises it: its systemd unit (system or user, found from the listener's
cgroup), its launchd job (found by `WorkingDirectory`), or its Windows service. Before the restart every process of a systemd unit gets SIGINT, so
the listener ends even where the unit is `KillMode=process`; a restart counts only once a new listener is seen. A
runner running a job is left alone and says `restart=busy`: run the play again. `github-runners` does that itself: it
applies again every `github_runner_idle_delay` seconds, up to `github_runner_idle_retries` times (as it waits for a job
before a restart), until no runner says `restart=busy`, and fails the run if one still does, so no runner it set up is
left taking jobs on a `.env` without the hooks. Linux applies as root, and then the
hooks and `limit` belong to root, so a job cannot rewrite them (only `state/`, the watchdog's, is the runner login's).
macOS applies as root from `github-runners` (its runners are LaunchDaemons) and as the login from `ci-rules`, so there a
runner of another login says `denied=` and a LaunchDaemon `restart=needs-root`. A WSL machine also applies `nova-ci-rules.ps1` to the Windows side's
`actions.runner.*` services. One line per runner: `CI-RULES <machine> <dir> hooks=<ok|set> restart=<no|done|busy|stopped|failed>`.

## join

A new machine, from nothing to a member: its nova-config row, its login, the tailnet, the tools a seat needs and its
seat, then a check that it is reachable. Name the machine as the argument, `nova-fleet join <machine>` (it
passes `-e nova_join_host=<machine>`), never `-l`: a machine with no row yet is in no inventory, so the first play adds
the row and reads the inventory again.

1. **The row** (control node). `nova-config machine add` where the row is missing. A row that exists is never edited;
   one whose user is not `nova_join_user` stops the join by name. The address's SSH host key is pinned into the
   control node's `known_hosts`: the key you give as `nova_join_host_key` (from the provider's console; this proves
   which machine it is), else what the address answers at this first connection (trust on first use: this proves only that it is the
   same machine from here on). A nova-config row write plus a join admits a machine to the fleet: the tailnet-peer
   check and `nova_join_host_key` are the mitigation, and push access to the config store is the trust boundary.
2. **The login** (Linux, connecting as `nova_join_root_user` over the address given: root, or the provider's first
   login, which the play becomes root through with sudo; skipped once the row's address is the tailnet
   name, since the login exists then and the policy lets no one in as root over the tailnet). The row's user: no
   password, in `nova_join_sudo_group` with
   passwordless sudo (`/etc/sudoers.d/90-nova-<login>`, checked by `visudo` before it lands), its `authorized_keys`
   exactly the first login's (or those of the control node's file `nova_join_authorized_keys` names) and the control
   node's public key, linger on, the hostname set to the machine name. Tailscale SSH is off (`tailscale` below), so
   that key is how the control node logs in from here on, and no other machine's login gets in. The key is
   `nova_control_ssh_pubkey`, else the key `ssh-add -L` lists on the control node when it lists exactly one; an
   agent holding several is refused rather than guessed from, so the variable names the key. It is read at the start
   of the join, and without one key the join stops there, before the row is written: `CONTROLKEY STOP <machine>: no
   one public key for the control node to log in with (<why>)`. A darwin machine has no root
   login: set its login and sudo up at its console.
3. **The tailnet**: `tailscale` (below). From here on the plays reach the machine over the tailnet.
4. **The tools a seat needs** (as the login): `nova_bin_dir` on the login PATH, and `NOVA_SECRETS_STORE`
   (`nova_secrets_store`, where the store is pushed) and `NOVA_SECRETS_SEAT` (`nova_seat`) exported in the login
   profile and, for `ssh <machine> '<cmd>'`, first in `~/.bashrc` (`~/.zshenv` for zsh), with the directory of
   `sops` on PATH (`/opt/homebrew/bin` on a Mac), so a bare
   `nova-secrets exec --only NAME -- <cmd>` there opens the machine's own seat in the pushed store (the private-clone
   recipe is in `nova-secrets help exec`)
   (the key defaults to `~/.config/nova-secrets/<seat>.key`; the short hostname need not be the seat); on Linux the pinned `age` and `sops`
   release binaries, checked against their published digests. A darwin machine takes them from Homebrew
   (`brew install age sops`).
5. **The tailnet check** (control node): the row's address is now the machine's MagicDNS name and the control node's
   `tailscale status` shows it as an online peer; anything else stops the join before a seat is made (skipped with
   `nova_tailnet=false`).
6. **The seat**: `seat` (below): the key made on the machine, its rule in the store, its public half pinned on the
   control node (`nova_seal_pins/<seat>.pub`, outside the store).
7. **The grant** (control node): with `nova_seal_seat` and `nova_seal_key`, the control seat and its key,
   `nova-secrets grant` writes the new seat's grants file with the names in `nova_join_grant` (`NOVA_BUS_PASSWORD`
   unless you list others), sealed to the pinned machine key and the pinned recovery key only: the control key
   cannot open it. The values pass from one sops to the other in memory, and a refused grant stops the join with its
   one-line reason. The control node's pins live in `nova_seal_pins`, outside the store: `recovery.pub` comes from
   `nova-secrets init --pins`, or once from `nova-secrets set ... --pins <dir> --recovery <the recovery public key>`;
   a grant without it is refused (`reason=no-pin`), and the join stops with that line. Then the store is pushed to
   the machine (`secrets-refresh`, push mode, when `nova_seal_store` is given) with a copy of the recovery pin
   (`nova_secrets_pins/recovery.pub`, exported as `NOVA_SECRETS_PINS` in its login profile) for its own `set`.
   Without `nova_seal_seat` and `nova_seal_key` nothing is granted, and the receipt says so; `up` grants and pushes
   again in its own steps, which then change nothing.
8. **The check**: the control node's `tailscale status` shows the machine as an online peer, and `nova-bus who` from
   the machine reaches the bus. Without `nova_bus_redis`, or before the seat holds `NOVA_BUS_PASSWORD`, the bus check
   is a `NOTE`, not a failure.
9. **The toolchain** (a bench or runner): `runner-packages`, `sdk-toolchain` (Linux and macOS), then `audit` against
   `runner-requirements.tsv`, which stops the join, `FLEET-AUDIT FAILED host=<machine> missing=<names>`, on anything
   still missing (`join --check` installs nothing, so there it prints `FLEET-AUDIT WOULD-FAIL` instead). A machine of
   neither group skips this step; one on a platform the SDK has no pins for (Windows, Linux arm64, an Intel Mac) skips
   `sdk-toolchain` by name.

A Windows machine gets 1 and 3 (and `runner-packages` with nothing to install, as a runner).

A managed machine (group `managed`, see "Inventory": a row with no roles and no runners) gets 1, 2, 3, 5 and 8 only:
no seat tools, no seat, no grant and no store, so it is on the tailnet with its name and its login, and never holds
the fleet's secrets. Join one with an empty `nova_join_roles`; `nova-fleet up` refuses a managed machine (it makes
fleet workers, each granted the fleet's secrets) and names this instead:

```
nova-secrets exec --only NOVA_PG_PASSWORD,TAILSCALE_AUTHKEY --store S --key K --as SEAT -- \
  env NOVA_PG_DSN=postgres://nova_config@<store>:5432/nova \
  nova-fleet join mail -- -e nova_join_roles= -e nova_join_user=nova -e nova_join_address=203.0.113.9 \
    -e nova_join_os=linux -e nova_join_arch=amd64
```

Then `sshd`, `openssh`, `prompt` and `ssh-names` reach it with the rest of the fleet. A machine that held a seat
before its row became managed keeps its key, its pin, its grants file and its copy of the store until they are
removed: on the machine by `nova-fleet secrets-refresh -l <machine>`, in the store by `nova-secrets seat remove`.

```
nova-secrets exec --only NOVA_PG_PASSWORD --store S --key K --as SEAT -- \
  env NOVA_PG_DSN=postgres://nova_config@<store>:5432/nova \
  nova-fleet join web-1 --check --diff -- -e nova_join_user=fleet -e nova_join_address=203.0.113.7 \
    -e nova_join_os=linux -e nova_join_arch=amd64 -e nova_seal_store=$HOME/secrets \
    -e nova_seal_seat=control -e nova_seal_key=$HOME/.config/nova-secrets/control.key
```

The same without `--check --diff` joins it. A join that stopped (a failure, a seat waiting for its push) is resumed by
running the same command again.

| Variable | Default | |
|---|---|---|
| `nova_join_host` | none, required | the machine's name (lowercase, digits, `-`): the argument of `nova-fleet join` |
| `nova_join_user`, `nova_join_address`, `nova_join_os`, `nova_join_arch` | none | the row's fields; required only when the row is missing |
| `nova_join_cores` | unset | the row's cores |
| `nova_join_roles` | `bench` | the row's roles (`bench`, `runner`, `services`); empty joins a managed machine (no seat, no store) |
| `nova_join_actor` | `$USER` | nova-config's `--actor` |
| `nova_join_root_user` | `root` | the login a fresh Linux machine is reached with: root, or a first login the play becomes root through with sudo (`up` passes the login it reached the machine as: `--first-login`, or `<name>=<login>@<address>`) |
| `nova_join_sudo_group` | `sudo` | the group the login joins (`wheel` on Red Hat) |
| `nova_join_authorized_keys` | the first login's on the machine | a file on the control node to install instead (the control node's key is added either way) |
| `nova_control_ssh_pubkey` | the one key `ssh-add -L` lists on the control node (several are refused) | the control node's public key line, authorized for the login |
| `nova_join_hostname` | `true` | set the hostname to the machine name |
| `nova_join_host_key` | unset | the machine's host key (`ssh-ed25519 AAAA...`) from the provider's console; without it the first connection's key is pinned |
| `nova_tailnet` | `true` | `false` skips the tailnet checks (a private network); the rest of the join is unchanged |
| `nova_seal_seat`, `nova_seal_key` | unset | the control seat and its key file on the control node; without them nothing is granted |
| `nova_seal_pins` | `~/.config/nova-secrets/pins` | the control node's pins: `recovery.pub` and one `<seat>.pub` per machine |
| `nova_join_grant` | `[NOVA_BUS_PASSWORD]` | the names granted into the new seat |
| `nova_bus_redis` | unset | `host:port` of the bus, for the check |
| `nova_age_version`, `nova_sops_version` and their `*_sha256` | the pinned releases | |
| `nova_control_config`, `nova_control_secrets`, `nova_control_sops` | `nova-config`, `nova-secrets`, `sops` | the control node's binaries |

**Check.** The receipts `JOIN ROW`, `HOSTKEY`, `TAILNET`, `FIREWALL`, `JOIN TOOLS`, `JOIN PEER`, `SEAT`,
`JOIN GRANT <seat> from=<control seat> to=<seat> names=<n> changed=<n> committed|unchanged`, `JOIN PIN`,
`SECRETS-REFRESH` and `JOIN CHECK <machine> peer=online bus=WHO OK present=<n>`; a second run's `--check --diff`
changes nothing. **Rollback.** `nova-config machine remove <name> --actor <you>`, the device removed in the Tailscale
admin console, the seat's rule and its grants file reverted in the store (`git revert`), on the control node
`rm <nova_seal_pins>/<seat>.pub <nova_seal_pins>/<seat>.ledger` and `ssh-keygen -R <address>` for the address given
and the MagicDNS name, and on the machine `userdel -r <login>` and `rm /etc/sudoers.d/90-nova-<login>`. A rejoin
under the same name is refused by the seat pin until it is removed.

## mail-relay

A machine whose programs send mail but must never hold a mail password (a game backend's alerts, the machine's own
overload mail) gets a send-only relay: `sendmail` works for every login, and the one password sits in a root-only
file. Its entry in `nova_mail_relay` (`group_vars/all.yml`, by machine name) says everything:

| Key | |
|---|---|
| `sender` | the one address every message leaves as: postfix's `sender_canonical_maps` rewrites the envelope sender and every sender header to it, and `smtp_header_checks` replaces the whole `From:` (a display name the caller gave, or the submitting login's name, goes) and drops `Sender:`; `-f` and `From:` are accepted and overridden, never trusted |
| `login` | the SASL login at the relay host (default `sender`) |
| `secret` | the name of the control node's environment variable that holds the password; the play runs under `nova-secrets exec --only <secret>` and writes `/etc/postfix/nova-relay-sasl` and its `.db`, `root:root 0600` (no_log, no diff), which postfix's smtp client opens as root before it drops privilege; no other login can read either |
| `relay_host`, `relay_port` | where every message goes, STARTTLS required and the certificate checked against `relay_host` (`smtp_tls_security_level = secure`, `nexthop`) |
| `domains` | the recipient domains: a regexp transport sends those to the relay host; every other recipient takes `default_transport`, an error (`5.7.1 this relay sends only to ...`) |
| `alert_to` | the load watch's recipients (within `domains`); none: no load watch |

Nothing listens: `inet_interfaces = loopback-only` and the `smtp`, `submission`, `smtps` and `submissions` lines of
`master.cf` are commented out, so mail enters only through `sendmail`'s local `postdrop`. Local delivery is off.
`smtp_destination_recipient_limit = 1`: one recipient per submission, because Mox holds each recipient about 15 s for
a sender without reputation and a three-recipient submission passes the client's 30 s timeout, so the message is
retried and arrives twice. The run ends with postfix's own check, `ss` (no socket of `master`), and the map's owner
and mode: `MAIL-RELAY <machine> sender=<sender> via=<host>:<port> domains=<...> check=ok listeners=0
sasl=root:root:600 sasl=root:root:600 per-message=1`.

The load watch (`roles/load-watch`, `/usr/local/sbin/nova-load-watch`) runs every minute from `nova-load-watch.timer`
as its own system login `nova-load-watch` (no shell, no home, no group but its own; not `DynamicUser`, which turns setgid
off and so leaves `sendmail`'s setgid `postdrop` unable to queue), and reads `/etc/nova/load-watch.conf` (`nova_load_watch`, and a machine's own in
`nova_load_watch_overrides[<machine>]`):

| Condition | Over when (defaults) |
|---|---|
| cpu | `/proc/pressure/cpu` some avg60 at or over `LW_CPU_PSI` (80 %); with no PSI, load1 per core |
| memory | `/proc/pressure/memory` full avg60 at or over `LW_MEM_PSI` (10 %), or MemAvailable under `LW_MEM_AVAIL_PCT` (10 %) |
| swap | swap in use at or over `LW_SWAP_MB` (512 MiB) |
| disk | `/` at or over `LW_DISK_PCT` (90 %) used |
| network | the busier direction of the default route's interface (or `LW_IFACE`) at or over `LW_NET_MBPS` (800 Mbit/s) over the last minute |

A condition held `LW_SUSTAIN_MIN` (5) minutes mails `[<machine>] ALERT <condition>: <what was read>` to `alert_to`; while
it holds, `STILL` at most every `LW_REMAIL_MIN` (60) minutes; when it clears after a mail, one `RECOVERED`. Each run
writes one journal line per condition (`journalctl -u nova-load-watch`). `nova-load-watch --dry-run` reads every
condition and logs the mail it would send for each, sending nothing and keeping no state.

```
nova-secrets exec --only MOX_ALERTS_PASSWORD -- nova-fleet mail-relay --check --diff -- -l virtualgo
nova-secrets exec --only MOX_ALERTS_PASSWORD -- nova-fleet mail-relay -- -l virtualgo
nova-secrets exec --only MOX_ALERTS_PASSWORD -- nova-fleet mail-relay -- -l virtualgo \
  -e '{"nova_load_watch_overrides": {"virtualgo": {"LW_DISK_PCT": 1, "LW_SUSTAIN_MIN": 1}}}'   # prove a mail; run again without it
```

**Check.** As an unprivileged login: `printf 'Subject: t\n\nx\n' | sendmail -i <a recipient>` arrives with `From:` and
the envelope sender exactly `sender`, DKIM signed by its domain where the relay host signs; `-f someone@else` arrives
the same; a recipient outside `domains` is bounced at once; `cat /etc/postfix/nova-relay-sasl` is refused.
**Rollback.** `systemctl disable --now nova-load-watch.timer postfix`, `apt-get purge postfix`, and remove
`/etc/postfix/nova-relay-*`, `/usr/local/sbin/nova-load-watch`, `/etc/nova/load-watch.conf` and the two units.

## tailscale

Each machine on the tailnet, its address in nova-config its MagicDNS name, and its firewall closed to everything but
the tailnet. `join` runs it; run it alone for machines that already have a row.

**What is yours, once, in the Tailscale admin console:** the account, with MagicDNS on (the default), and one API
access token: Settings > Keys > Generate API access token, stored once with `nova-secrets set TAILSCALE_API_KEY` (paste
it at the prompt, one line `tskey-api-...`). It acts with its maker's rights (an admin's), so the
replace needs no other grant. It expires (90 days by default); a run with an expired one stops with the line that makes a new
one. On a Mac machine, open the Tailscale app once at its console and approve its VPN configuration.

**What `up` does with it** (its `tailnet` step, before anything reaches a machine):

1. The policy: `GET /api/v2/tailnet/-/acl` as HuJSON with its ETag. The fleet's file
   (`cmd/nova-fleet/tailscale-acl.hujson`, `nova-fleet show tailscale-acl`) is the whole policy: when the live one's
   meaning differs (comments and layout aside), it is REPLACED by the file (`POST` with `If-Match`, HuJSON; a 412 reads
   it again and retries once; under `--check`, `policy=would-replace`; a second run writes nothing). It is never merged:
   a merge kept the admin console's default allow-all grant, its member-to-self root ssh rule and its funnel
   nodeAttrs, so every machine reached every port on every other (fleet audit 2026-12-11). A rule someone adds in the
   console is gone after the next `up`: put it in the file.

   The file names trust, one tag per device: `tag:control` (the control node), `tag:runner` (anything that runs code
   we did not write: CI runners, benches, sprint workers), `tag:git` (the git hosts), `tag:infra` (managed hosts that
   never run work), `tag:robot` (a robotgamedevelopers-only worker: git-robot, never git-mas; the role never sets
   it), and the legacy `tag:nova` (the owner's laptop alone, kept as it is: `nova_tailscale_keep`). A device may add
   service tags that name what it serves (`tag:git-robot`, `tag:git-mas`, `tag:monitor`, `tag:inky`,
   `tag:web-publish`, `tag:cofounders`, `tag:uptime`, `tag:ci-runner`: `nova_tailscale_service_tags`), so the policy
   holds no addresses. `tag:ci-runner` marks the robothub CI runners (amd-1/2/3 here; the spot runners get it from their
   minted key), the only machines that reach the shared compiler cache on git-robot, and the only writers nginx lets
   PUT there; a bench or sprint worker never carries it. A person
   other than the owner is named once, in `groups` (`group:cofounders`: Patrick, who reaches git-robot, hetzner1 and
   hetzner2 on every port and nothing else), and only a group appears in a rule. `up` and the `tailscale` role read
   both lists from `roles/tailscale/defaults/main.yml`. The control node is found as the node the run comes from (its
   own `tailscale status` Self.ID), never by its current tag. A replace prints one `UP TAILNET REMOVED <section>
   <rule>` line for each rule of the live policy the file does not hold (`WOULD-REMOVE` under `--check`). A read with
   no ETag is refused: the write is always conditional. Your own devices (`autogroup:admin`) and the control node reach everything;
   a runner reaches the bus and the store on the control node (`tcp:6379`, `tcp:5432`), git-gate and Forgejo on the git
   hosts (`tcp:22`, `tcp:443`), the shared compiler cache on git-robot (`tcp:8099`, `tag:ci-runner` only; never on git-mas), the inky
   servers, and the monitoring host's Loki; nothing on another runner, nothing on
   the managed hosts, and no sshd but the git hosts'. The uptime monitor (`tag:uptime`: Gatus and ntfy) reaches only what it
   checks: the git hosts' `tcp:22` and `tcp:443`, the monitoring host's `tcp:443`, the managed hosts' `tcp:80` and `tcp:443`, the
   control node's `tcp:6379` and `tcp:5432` (a connect check), and ICMP echo to the control node, runners, git and managed hosts; runners, git and managed hosts reach it on `tcp:8080` alone, to push their `security-check` result to Gatus. Each grant names the flow it serves. Its `tests` run on every
   save, so a policy that lets a runner move sideways is refused by the API itself. No `nodeAttrs`: Funnel is granted
   to no one. Tailscale SSH rules are non-root only, `check` for people.

   **Machine to machine is refused, by design.** The rule is "CI jobs should not have root or sudo, nor any way to
   get it" (the fleet's owner, 2026-11-10). A CI job runs as a machine's login, and that login sudoes with no
   password, so a machine that can log in to another gives a job root there. No machine's login can: no grant opens a
   machine's sshd to another machine (the git hosts' sshd serves git-gate only), Tailscale SSH is off
   (`nova_tailscale_ssh`), no ssh rule has a machine's tag as its source but the control node's, and a login's
   `authorized_keys` holds its provider's first keys and the control node's key, never another machine's. The control
   node is the one way in, and a transfer between machines goes through it. `ssh-names` checks both every run.

   **Device approval is on** (tailnet setting): a new device waits for approval. `up` and the `tailscale` play mint
   single-use, pre-authorized keys (the admin token's approval of one device, for ten minutes) and then approve the
   device through the API (`POST /api/v2/device/<id>/authorized`). Never mint a reusable key: one lets whoever holds
   it add nodes with no human step.
2. This node tagged exactly `tag:control` (`POST /api/v2/device/<Self.ID>/tags`); a node not on the tailnet is
   first joined with a minted `tag:control` key, then approved, (`tailscale up --reset --auth-key=file:/dev/stdin`, the key on stdin;
   `sudo` on Linux). A device of yours tagged this way is owned by the tag from then on, not by your account.
3. Each machine named that is on the tailnet (the one peer whose MagicDNS label, the DNS name before its first dot,
   is the machine's name; two such peers stop the run, naming both, and nothing is tagged) given exactly `tag:runner` and its service tags the
   same way (up makes workers only; a machine in `nova_tailscale_keep` is left as it is); for each that is not, a key from `POST /api/v2/tailnet/-/keys`: single use, not
   reusable, pre-authorized, `tag:runner`, ten minutes. It is
   held in memory and reaches only that machine's play, as `NOVA_FLEET_AUTHKEY` in its environment.

**What the play does, per machine:**

1. Installs Tailscale: Tailscale's apt repository on Debian and Ubuntu (the same key and source line its own install
   script writes), Homebrew's cask on macOS. A Mac whose running daemon is the open-source `tailscaled` (Homebrew's
   formula, run as root) gets no cask: the play drives it as it drives Linux, with the `tailscale` beside the daemon
   and sudo. Then Tailscale is upgraded to the newest release its source has (`nova_tailscale_upgrade`, true by
   default; false keeps what is installed): Tailscale 1.106.3 is the first whose WireGuard handshake carries
   ML-KEM-768 (Noise IKhfs), and only between two nodes that both have it, so one old node leaves each of its tunnels
   classical. The upgrade restarts `tailscaled`, which carries the run's own connection, so it runs as a detached root
   job (apt `--only-upgrade`, or on the open-source `tailscaled` `brew upgrade tailscale` then `launchctl kickstart -k
   system/sh.brew.tailscale`); the play reconnects, reads the daemon's version, and fails if it did not move. On apt Tailscale's own
   auto-update is turned on (`tailscale set --auto-update`); the macOS app updates itself. One line per machine:
   `TAILNET VERSION <machine> <before> -> <after> auto-update=<on|homebrew|app>`. A WSL machine whose tailnet node is
   Windows's Tailscale (mirrored networking, `nova_tailscale_wsl_windows`) keeps the package but runs no `tailscaled` of
   its own, which could only sit logged out on random udp ports on every address: it is stopped and disabled, and the
   drop-in `nova_tailscale_wsl_daemon_dropin` (`ConditionVirtualization=!wsl`) holds it off through a package upgrade's
   restart (`nova_tailscale_wsl_daemon` true leaves it running). The version read is the package's, there is no
   auto-update (`auto-update=off (no daemon here; each run upgrades)`), Windows's Tailscale is brought to that release,
   and nothing else of the join applies: `TAILNET WINDOWS <machine> <release> current node=windows (...) distro-tailscaled=off`.
2. `tailscale up --reset --auth-key=file:/dev/stdin --hostname=<machine> --advertise-tags=tag:nova[,tag:runner]`, so
   Tailscale SSH is off (`--ssh` is added only with `nova_tailscale_ssh` true, on Linux and on the open-source
   `tailscaled`; the macOS app does not serve Tailscale SSH). `tag:runner` is added for a machine in
   the `runner` group. The key comes from `NOVA_FLEET_AUTHKEY` in the control node's environment (`up` puts the one it minted there), else `TAILSCALE_AUTHKEY` (run
   alone, give one) and reaches the
   machine on the command's stdin only. A machine already Running with the same tags is not joined again; a hostname or
   Tailscale SSH setting that differs is set in place with `tailscale set`, with no key (Tailscale SSH is only ever
   turned on there). On a machine that serves Tailscale SSH, turning it off moves the way in to sshd, so before
   anything changes the play checks, on the machine, that OpenSSH's sshd answers on its tailnet IPv4 address, port 22,
   by its banner (from the control node that address would reach Tailscale SSH, which answers port 22 over the
   tailnet while it is on; the firewall lets the tailnet in, see 4), and that `sshd -T -C
   user=<login>,host=<control node's name>,addr=<its tailnet address>` lets this login in by key
   (PubkeyAuthentication yes, AllowUsers and DenyUsers); else `TAILNET STOP <machine>: Tailscale SSH is on, and
   turning it off would leave the control node no way in: <why>`, nothing changed. Then it adds the control node's
   public key to the login's `authorized_keys` (as `join` does; without one key, `CONTROLKEY STOP`). The switch
   itself is the play's last step, run detached because this run's own connection may be a Tailscale SSH session it
   ends: a root job turns Tailscale SSH off and, `nova_tailscale_ssh_deadline` seconds later, tries to create the
   decision file `nova_tailscale_ssh_keep`; if it creates it, it turns Tailscale SSH back on. The play drops its
   connection, reconnects through sshd, checks `RunSSH` is false, logs in from the control node by key on a fresh
   connection (`ssh -o ControlPath=none`), then tries to create the same file. The create is exclusive, so exactly
   one side decides: the play reports `TAILNET SSH-OFF <machine> runssh=false key-login=ok kept` only when it created
   the file and `RunSSH` still reads off. A login that fails, or lands after the deadline, stops the run with
   `TAILNET STOP`, and the machine turns Tailscale SSH back on by itself. The job holds `nova_tailscale_ssh_pending`
   (in `/var/run`, which a reboot clears) while it runs, and a later run waits for it to go before it reads Tailscale
   SSH's state, so a rerun inside the deadline does not read a switch that is about to be undone. Where `netwatch`
   is installed the job also holds `nova_tailscale_ssh_hold` in its hold directory, so netwatch does not reboot the
   machine inside the window. A reboot or a kill of the job there by anything else ends the job before its revert:
   Tailscale SSH stays off, and sshd, checked above, is the way in.
   On Debian and Ubuntu where systemd-resolved runs, `/etc/resolv.conf` is resolved's stub
   (`nova_resolved_stub`, `/run/systemd/resolve/stub-resolv.conf`): when it is a plain file or leads elsewhere, the play
   links the stub and restarts `tailscaled` so it hands the tailnet's DNS to resolved (a plain file naming only the
   MagicDNS resolver leaves every name outside the tailnet unresolved). A machine already on the stub changes nothing.
3. Records `Self.DNSName` (`<machine>.<tailnet>.ts.net`) as the machine's address: `nova-config machine set <name>
   --address <dns name>`, then reads the inventory again, so the firewall play, every run after it, the bus and the
   services reach the machine by that name.
4. The firewall. Linux: ufw denies incoming on every interface but `tailscale0`, allows outgoing and UDP 41641
   (Tailscale's direct connections), and each rule `nova_firewall_allow_in` lists (`ufw allow <rule>`, added when
   `ufw --dry-run` does not say it exists). The list comes from `-e`, so a run that should keep a machine's rule
   names that machine with it: `nova-fleet up ... web-2=203.0.113.9 -- -e '{"nova_firewall_allow_in": ["in on eno2
   proto udp from 10.0.0.0/24"]}'`. A rule already added stays until it is named in `nova_firewall_remove_in` (the words after `ufw allow`, as `ufw show
   added` lists it without its comment), which deletes it where it is there. A rule from the tailnet's range on no
   interface (`nova_firewall_tailnet_cidrs`: `100.64.0.0/10`, `fd7a:115c:a1e0::/48`) is always deleted: the
   `tailscale0` rule already admits the tailnet, and on every interface the rule admits a packet that only claims a
   tailnet source; `nova_firewall_allow_in` may not add one (`FIREWALL STOP`). It is turned on only when the run itself comes in on the tailnet (or is local),
   so it cannot cut its own connection; otherwise it stops with `FIREWALL HELD` and says why. macOS: the application
   firewall on (sudo: the login needs passwordless sudo, set at the console), and first the programs the Mac serves the
   tailnet with let through it: `nova_firewall_mac_apps` (absolute paths, or names on `nova_service_path`) and the
   program of each enabled service record of the machine, written to `/usr/local/etc/nova-firewall-apps`.
   `/usr/local/sbin/nova-firewall-apps` follows each to the build it names (a Homebrew `opt/` symlink moves with every
   upgrade, and an ad-hoc signed build is a new program to the firewall) and runs `socketfilterfw --add` and
   `--unblockapp`; the LaunchDaemon `com.nova.firewall-apps` runs it again at boot and every
   `nova_firewall_mac_apps_interval` seconds (3600), so an upgrade is let in again without a run. An entry that
   resolves to nothing stops the run before the firewall goes on (`FIREWALL STOP <machine>: FIREWALL-APP missing <entry>`). Before the firewall, on every Linux
   machine (a WSL one, and one with `nova_firewall` false, too), the IPv6 fragment guard
   (`roles/tailscale/tasks/frag-guard.yml`): the nftables table `ip6 nova_frag_guard` drops every IPv6 packet with a
   fragment header at prerouting priority -450, before conntrack's defrag (-400) reassembles it (CVE-2026-139281;
   ufw's policy hooks in after defrag and cannot stand in for it), but on `nova_ipv6_frag_guard_exempt` (`lo`,
   `tailscale0`). The file (`/etc/nova/ipv6-frag-guard.nft`, checked by `nft -c` before it is installed) is loaded at
   boot before the network by `nova-ipv6-frag-guard.service`, and the kernel's table is read back:
   `FRAG-GUARD <machine> set|as declared|WOULD-SET exempt=lo,tailscale0`, or `FRAG-GUARD FAIL` with the restart to run.
   A WSL machine whose node is Windows's (mirrored networking, which puts the distro on every Windows interface, the
   LAN ones too) is closed in two places (`roles/tailscale/tasks/firewall-wsl.yml`). Windows, through interop's
   PowerShell: the Hyper-V firewall of WSL's VM creator (`nova_wsl_vmcreator`) blocks inbound by default, the Hyper-V
   rule `nova-wsl-tailnet` admits `nova_firewall_tailnet_cidrs`, and the Windows rule named `nova_wsl_sshd_rule`
   (`WSL sshd`) is scoped to them. The distro: the nftables table `inet nova_wsl_input`
   (`/etc/nova/wsl-input.nft`, loaded at boot by `nova-wsl-input.service`), input policy drop, admitting loopback (`lo`,
   and `loopback0`, where mirrored networking delivers Windows's connections to 127.0.0.1), replies, the tailnet's
   ranges and ICMPv6. `--check` reads Windows's settings and shows the chain's diff
   (`FIREWALL <machine> WSL WOULD-SET: hyperv-default-block hyperv-tailnet-rule sshd-rule-tailnet distro-input-drop`).
   A run writes the settings as they were to a revert script and arms a detached dead-man's switch
   (`nova_wsl_firewall_deadman`, 180 s) before it changes anything; then the control node must log in again on a new
   connection (over the tailnet, as every later run does), Windows must read WSL's sshd banner on 127.0.0.1 as the
   WSL watchdog's probe does (else the watchdog would restart WSL, then Windows), and the play must claim the decision
   first, or the switch puts everything back, a tailnet rule that was there with its own ranges
   (`FIREWALL ROLLED-BACK <machine>: ...`).

`redis` and `postgres` listen on the machine's tailnet address only, read from `tailscale ip -4`.

```
nova-secrets exec --only NOVA_PG_PASSWORD --store S --key K --as SEAT -- \
  env NOVA_PG_DSN=postgres://nova_config@<store>:5432/nova \
  nova-fleet tailscale --check --diff -- -l web-1
```

| Variable | Default | |
|---|---|---|
| `nova_tailscale_tags` | by role: `tag:git` for `nova_tailscale_git_hosts` (the record's machines with the role `git`), `tag:infra` for any other managed machine, else `tag:runner`, plus the machine's `nova_tailscale_service_tags`; the control node (`tag:control`) and `nova_tailscale_keep` keep the tags they have | the tags the key must be allowed |
| `nova_tailscale_ssh` | `false` | Tailscale SSH (Linux, and a Mac on the open-source `tailscaled`); off, because it lets in a source node, not a key, so a CI job on one machine could log in to another and sudo there |
| `nova_control_ssh_pubkey` | the one key `ssh-add -L` lists on the control node (several are refused) | the public key `join` authorizes for the login, and this play before it turns Tailscale SSH off |
| `nova_tailscale_ssh_deadline` | `120` | seconds after the switch at which the detached job claims the decision file and turns Tailscale SSH back on, unless the play claimed it first |
| `nova_tailscale_ssh_keep` | `/var/tmp/nova-tailscale-ssh-off.keep` | the decision file: whoever creates it first, the play or the job, decides |
| `nova_tailscale_ssh_pending` | `/var/run/nova-tailscale-ssh-off.pending` | held by the job while it runs; a later run waits for it to go |
| `nova_tailscale_ssh_hold` | `/run/nova-netwatch/hold.d/tailscale-ssh-off` | netwatch's hold, held by the job while it runs when that directory exists |
| `nova_sshd` | `/usr/sbin/sshd` | the sshd whose `-T` settings are checked |
| `nova_tailscale_record_address` | `true` | write the MagicDNS name into nova-config |
| `nova_firewall` | `true` | ufw on Linux, the application firewall on macOS |
| `nova_firewall_allow_udp` | `[41641]` | UDP ports open on every interface |
| `nova_firewall_mac_apps` | on a `services` machine, Homebrew's `postgresql@<nova_pg_version>` `postgres` and `redis-server` (under `/opt/homebrew/opt`); else `[]` | a Mac's programs let through the application firewall, besides its enabled services' |
| `nova_firewall_tailnet_cidrs` | `[100.64.0.0/10, fd7a:115c:a1e0::/48]` | the tailnet's ranges: a ufw rule from one on no interface is deleted |
| `nova_ipv6_frag_guard` | `true` | the IPv6 fragment guard on every Linux machine; `false` leaves it as it is |
| `nova_ipv6_frag_guard_exempt` | `[lo, tailscale0]` | interfaces whose fragments the guard lets through |
| `nova_firewall_allow_in` | `[]` | more ufw allow rules (the words after `ufw allow`); anything but letters, digits, spaces and `. / : _ -` stops the play with `FIREWALL STOP` |
| `nova_firewall_remove_in` | `[]` | ufw allow rules to delete where present, checked as `nova_firewall_allow_in` and never in it |
| `nova_tailscale_apt_url` | `https://pkgs.tailscale.com/stable` | |

**Check.** `TAILNET <machine> dns=<name> ip=<100.x> tags=tag:nova address=kept` and `FIREWALL <machine> ufw as
declared`; `tailscale status` on the control node lists the machine. **Rollback.** On the machine `tailscale logout`
and `ufw disable` (macOS: `socketfilterfw --setglobalstate off`); `nova-config machine set <name> --address <old
address>`.

## openssh

Ubuntu 26.04's OpenSSH (10.2p1) knows no post-quantum signature key type. This play builds OpenSSH portable
`nova_openssh_version` (10.6p2) from the official release and moves a Linux machine's sshd and client to it, leaving
the distro's package installed and intact as the rollback. 10.6 made the post-quantum signature standard as
`ssh-mldsa44-ed25519`; 10.5's experimental `ssh-mldsa44-ed25519@openssh.com` is gone from it, and its keys must be made
again (the 10.6 release notes). macOS 27.3, the control node's, ships 10.6p1 and knows only the new name, so the fleet
moved from 10.5p1 (2026-12-03) to 10.6p2 on 2026-12-11, and every post-quantum key it issues is 10.6's.

The build, once per OS and architecture (on `nova_openssh_build_host`, default the machine being changed, when the
control node's `nova_openssh_cache` holds none): the tarball from `cdn.openbsd.org` with the SHA256 of the release
notes (`nova_openssh_sha256`), its signature checked by `gpg --status-fd` for a `VALIDSIG` by the pinned release key
(`nova_openssh_release_key_fpr`), configured with the distro's `dpkg-buildflags`, PAM (service `sshd`), systemd
notify, privilege separation user `sshd` in `/run/sshd`, `/etc/ssh` as its config directory, and installed under
`/opt/nova/openssh-<version>`. The tarball goes to the control node and on to each machine with its checksum checked; the control node keeps one per distribution release and architecture (`openssh-<version>-<distribution>-<release>-<arch>.tar.gz`), so a machine on another release gets a build of its own (on itself unless `nova_openssh_build_host` names another of that release), compiled at the lowest CPU priority. The tree is root's alone: unpacked as root with no owner from the tarball, then on every run set root:root with no group or other write, and checked; the play stops before the new sshd runs if any path under it, or the directory above it, is writable by a user other than root (`OPENSSH <machine> TREE-WRITABLE`), since sshd runs as root from it.

Per machine, one at a time:

0. On the control node, before anything on the machine changes: the proof identity (`nova_openssh_proof_secret` from
   `nova_openssh_proof_store`, default the git store `~/.config/nova-secrets/store`) is loaded into a throwaway agent
   by the control node's own `ssh-add`, and must load as a type of `nova_sshd_pubkey_add`; else `OPENSSH STOP` (a 10.5
   key does not load in 10.6). Then the machine's state is read as root (nova-sshd's binary from `/proc/<pid>/exe`,
   which only root can read; an active nova-sshd whose binary is not read stops the run).
1. The post-quantum host key, made by the new build; one it cannot read (made by 10.5 under the old name) is moved to
   `<key>.unreadable` and made again. `/etc/ssh/nova-sshd.conf`: `PubkeyAcceptedAlgorithms +ssh-mldsa44-ed25519`, then `Include
   /etc/ssh/sshd_config` (so the distro config and its `sshd_config.d`, the `sshd` play's drop-in included). The
   distro's config never names a type its own sshd lacks (the `sshd` play asks `/usr/bin/ssh -Q key` on Linux).
   Checked with the new sshd (`-t`; `-T` must list the type and only the post-quantum kex).
2. A second listener of the new sshd on the machine's tailnet address only (`tailscale ip -4`, else its one interface
   address in 100.64.0.0/10, as under WSL's mirrored networking), port `nova_openssh_probe_port`; from the
   control node, a new connection logs in with the record's login and key, and one as root with only the post-quantum
   identity (`nova_openssh_proof_secret` from nova-secrets, into a throwaway agent, `-F none`, `IdentitiesOnly`); both
   must negotiate a post-quantum kex. The listener stops.
3. `/usr/local/sbin/nova-sshd-revert` (written with the distro units' state as it is), and a dead-man's switch that runs
   it in `nova_openssh_deadman` seconds (`systemd-run --on-active`). Then `ssh.socket` and `ssh.service` are stopped
   and disabled (`KillMode=process`: open sessions stay), `/etc/ssh/sshd_not_to_be_run` is written (the distro units'
   own `ConditionPathExists`, so a package upgrade cannot start them), and `nova-sshd.service` is enabled and started.
4. From the control node, new connections on `ansible_port` (default 22, or a WSL guest distro's port such as 2022) with both keys; the banner must be the new version. Then the
   dead-man's switch is cancelled and the client (`ssh`, `scp`, `sftp`, `ssh-add`, `ssh-agent`, `ssh-keygen`,
   `ssh-keyscan`) is linked into `/usr/local/bin`, ahead of `/usr/bin` on every PATH.

A failure at any step runs the revert at once (`OPENSSH ROLLED-BACK <machine>`); a machine that stops answering is
put back by the dead-man's switch. It survives a reboot (the unit is enabled; the distro's are disabled and held by
their condition file) and a distro `openssh-server` upgrade (nothing of the package is touched; its postinst start is
refused by the same condition). A machine already on nova-sshd from the pinned build gets its files refreshed, a reload,
and the port 22 proofs. A machine on nova-sshd from another build (an upgrade: its running sshd's binary is not
`nova_openssh_prefix`'s) goes through steps 2 to 4 like a fresh one, except that the new config and unit are written
beside the running ones (`/etc/ssh/nova-sshd.conf.next`, read only by the second listener, and
`nova-sshd.service.next`, which systemd does not load) and are moved into place, with `nova-sshd` restarted
(`KillMode=process`), only at step 3 under the armed dead-man's switch; the revert keeps the distro units' state the
first switch recorded (both units' state, or the run stops: the live state is the switch's own, disabled), so a failed
upgrade lands on the distro's sshd, where the login's classical key gets in; a host key the run set aside is put back
(the new one kept as `.unproven`). The proofs need `nova_openssh_proof_secret` to be a key of the new build's type, authorised for root on the machine
first (`sshd` identities). Left: the control node, Macs, and WSL (host and guest distros) unless `-e nova_openssh_wsl=true`. One line per machine:
`OPENSSH <machine> <version> probe=<kex> pq-probe=<kex> port22=<kex> pq-port22=<kex> hostkey=<alg> <switched|upgraded from <build>|as declared>`.

A git host (git-mas, git-robot: git-gate over their sshd, and the benches' git cache fetching from them) is moved
outside CI fetch peaks, and after its run git-gate is proven by hand before the next machine: from the control node
`ssh -T git@<host>` and `git ls-remote git@<host>:<a repository it serves>`, and the same `ls-remote` from a bench
through its cache. The play's own proofs log in as the record's login and as root only; git-gate is not among them.

The client's rollback is separate from sshd's: the revert puts back the distro's sshd and leaves the `/usr/local/bin`
links to any fleet build. `ssh-names` writes the post-quantum types into the login's ssh config only when every client of
`nova_ssh_names_clients` (default `ssh` on PATH and the distro's `/usr/bin/ssh`) knows them, because an older client
refuses any config that names them, even in a block that does not apply or in an `Include` (measured: 10.2p1 and
9.6p1, `Bad key types`; amd-1 2026-12-04, `/usr/bin/ssh` "30 bad configuration options" under nexus's link_e2e tests).
So on a switched Linux machine, whose distro client stays as the rollback, the fleet config carries no post-quantum
types and both clients read it. To roll the client back, remove the links and run `ssh-names` again.

The reversed witness, on a machine one can walk up to: `-e nova_openssh_witness_deadman=true` (with a short
`-e nova_openssh_deadman=60`) does the whole switch and its proofs, then leaves the dead-man's switch armed: the run
waits for it to fire and checks the distro's sshd is back (nova-sshd inactive and disabled, ssh.socket active, no timer,
no condition file, the revert's own line in the journal) and that a new login on port 22 works with the distro's
banner: `OPENSSH WITNESS <machine> ...`. A plain run afterwards switches it forward again.

```
nova-fleet openssh -- -l <one machine>     # a canary first
nova-fleet openssh
sudo /usr/local/sbin/nova-sshd-revert      # undo, on a machine
```

### openssh: a second listener

A machine on an older fleet build whose clients hold keys of both spellings (10.5's `@openssh.com` keys, which the
pinned build no longer loads, and 10.6's, which the older build does not know) can keep its sshd on port 22 as it is
and serve the new spelling beside it: `-e nova_openssh_second_listener=true`, on machines named with `-l` (the play
stops without one). The pinned build is built (on `nova_openssh_build_host` when the control node holds none, as
above) and unpacked under `nova_openssh_prefix`, then run as a standing second sshd:

- its own post-quantum host key, `/etc/ssh/nova-sshd-<port>_host_mldsa44_ed25519_key`, made on the machine;
- its own whole config, `/etc/ssh/nova-sshd-<port>.conf` (no `Include`): the tailnet addresses only, port
  `nova_openssh_second_port` (2206), the post-quantum host key, key exchanges and user key type only, `AllowUsers`
  `nova_openssh_second_users` (`git`), the same `AuthorizedKeysFile`, publickey only, no root, no forwarding or tty;
  checked with `sshd -t` before it is written and `sshd -T` after;
- its own unit, `nova-sshd-<port>.service`, enabled, restarting until the tailnet address is up after a boot. It makes
  the privilege-separation directory `/run/sshd` and does not own it, so stopping it never removes it from under the
  running sshd.

The running sshd's config, unit, post-quantum host key and revert, `sshd_config`, the first login's
`authorized_keys`, and nova-sshd's pid and binary are hashed before and after: a run that changed any of them
stops (`OPENSSH STOP`). The control node's `ssh-keyscan` must get the pinned version's banner and the host key made
there. In check mode nothing is built, unpacked, started or scanned: the run previews the packages the build would add,
the host key, config and unit. A later plain run still moves port 22 as above. The receipt:
`OPENSSH-SECOND <machine> <version> listen=<addresses>:<port> users=<logins> hostkey=<type> untouched=nova-sshd pid=<pid> exe=<binary>`.

```
nova-fleet openssh --check --diff -- -l <machine> -e nova_openssh_second_listener=true
nova-fleet openssh -- -l <machine> -e nova_openssh_second_listener=true
sudo systemctl disable --now nova-sshd-2206.service    # undo, on a machine; then remove its unit and config
```

## recovery-sshd

A second way into every Linux machine as root, for when nova-sshd is broken: its tree under `/opt/nova` removed
(space, 2026-12-15: the running daemon lived on, every new login was reset, and the machine needed its provider's
console), its config refused, or its unit stopped. It shares nothing with nova-sshd but the kernel, PAM and tailscaled.
No distro sshd on the fleet takes a post-quantum user key (Ubuntu 26.04's 10.2p1, 24.04's 9.6p1), so it is the pinned
build openssh.yml makes (the same task block, the same verified release and the same control-node cache), copied:

- under `nova_recovery_root` (`/usr/local/lib/nova-recovery-ssh/openssh-<version>`, never `/opt/nova`: the play
  refuses a prefix there), unpacked beside and moved into place whole, owned by root and written by no one else;
  its config names its own `sshd-session`, `sshd-auth` and `sftp-server` (`SshdSessionPath`, `SshdAuthPath`,
  `Subsystem`), so nothing under the build's compiled-in prefix is run, and the proof checks the session's binary;
- `/etc/ssh/recovery/` (0700) with its own post-quantum host key, made on the machine;
- `/etc/ssh/recovery_authorized_keys` (root's, 0644), the lines of `nova_recovery_authorized_keys` (`-e @file`, never
  this repository; post-quantum types only, else the run stops before any change), apart from every login's own;
- `/etc/ssh/recovery_sshd_config`, whole (no `Include`): `AllowUsers root`, `PermitRootLogin prohibit-password`,
  publickey only, the post-quantum key type, kex and host key only, no forwarding; `UsePAM yes` (root's password
  field is `!` on most machines, and without PAM sshd refuses a locked account even by key); checked with `sshd -t`
  before it is written and `sshd -T` after;
- `nova-recovery-sshd.socket` on the tailnet addresses and the machine's port only (`nova_recovery_ports[<machine>]`,
  else `nova_recovery_port`, 2022), `FreeBind` (it listens
  from boot, before tailscaled has its address), and `nova-recovery-sshd@.service`, one `sshd -i` per connection.
  Never a standing daemon: `/run/sshd`, the privilege-separation chroot every build has compiled in, is nova-sshd's
  `RuntimeDirectory`, so stopping nova-sshd removes it and a standing sshd then resets every login (amd-3,
  2026-12-17); each connection makes it first. ufw allows tailscale0 already; the kernel's list of what is bound on
  the port is checked to be the tailnet addresses alone.

The port is not 22, the machine's login port, a WSL guest's port, openssh.yml's probe port (2222, also Forgejo's on
the git hosts) nor its second port. From the
control node, on new connections: `ssh-keyscan` gets the pinned banner and the host key made there (written to
`nova_openssh_cache/recovery_known_hosts.<machine>`, the only host key the proofs trust); root logs in with
`nova_recovery_proof_secret` alone (base64, from the control node's nova-secrets, seat `nova_openssh_proof_seat`, in a
throwaway agent) and the session's binary is the recovery build's `sshd-session`; a password or keyboard-interactive
offer gets `Permission denied (publickey).`. nova-sshd's config, unit and revert, `sshd_config`, root's own
`authorized_keys`, and nova-sshd's pid and binary are hashed before and after and must be equal. The health play says
`nova-sshd's binary is missing` and `the recovery sshd is not ready` as HEALTH FAIL. The control node and Macs are
left, and WSL unless `-e nova_recovery_wsl=true`. The distros of one Windows share one port space (the host distro's
sshd on 22, a guest's on its own port), so a WSL machine names its own port in `nova_recovery_ports` (else the run
stops before any change); under mirrored networking Windows' tailscaled holds the tailnet addresses, and the play
reads them from the distro's interfaces when `tailscale ip` answers nothing there. The receipt: `RECOVERY-SSHD <machine> <version> listen=<addresses>:<port> hostkey=<type> proof=ok password=refused untouched=nova-sshd pid=<pid> exe=<binary>`.

```
nova-fleet recovery-sshd --check --diff -- -e @recovery.vars.yml -l <canary>
nova-fleet recovery-sshd -- -e @recovery.vars.yml
nova-fleet recovery-sshd -- -e @recovery.vars.yml -e nova_recovery_wsl=true -l <wsl machine>   # its port in nova_recovery_ports
ssh -F /dev/null -i <recovery key> -o IdentitiesOnly=yes -o UserKnownHostsFile=<cache>/recovery_known_hosts.<machine> -p 2022 root@<machine>
sudo systemctl disable --now nova-recovery-sshd.socket    # undo, on a machine; then remove the files above
```

## sshd

sshd's key exchange post-quantum only and logins by key only, on every machine but the control node: two drop-ins,
read before any other file there (sshd takes the first value it reads for each option, and both Ubuntu's
`sshd_config` and macOS's include `sshd_config.d/*` before their own lines):

```
/etc/ssh/sshd_config.d/00-nova-crypto.conf
  KexAlgorithms mlkem768x25519-sha256,sntrup761x25519-sha512,sntrup761x25519-sha512@openssh.com
  Ciphers aes256-gcm@openssh.com,chacha20-poly1305@openssh.com
  PubkeyAcceptedAlgorithms +ssh-mldsa44-ed25519          (OpenSSH 10.6; 10.5: ssh-mldsa44-ed25519@openssh.com)
  HostKeyAlgorithms ^ssh-mldsa44-ed25519                 (where the machine makes the post-quantum host key)
/etc/ssh/sshd_config.d/00-nova-keys-only.conf
  PasswordAuthentication no
  KbdInteractiveAuthentication no
  PermitRootLogin prohibit-password
  MaxAuthTries 3                                         (a Mac: 6, a person's agent offers several keys)
  X11Forwarding no
  PermitEmptyPasswords no
  AllowAgentForwarding no                                (Linux)
  Match Group nova-ai                                    (nova_ai_logins_group; a Match in an included file ends with it)
    AllowAgentForwarding yes
```

On Linux an agent is forwarded only into an AI's own login (`ai-logins`), so an AI's key travels hop to hop with it and
no one else's does; `sshd -T` must read `allowagentforwarding no`. A Mac's is `ai-users-macos`'s own drop-in.
`sshd -T` must also read `maxauthtries 3` (6 on a Mac), `x11forwarding no` and `permitemptypasswords no` on every machine, so a
machine set up apart from the fleet (a provider's image whose own drop-in sorts after these) still comes to the same
baseline.

(`nova_sshd_kex`, `nova_sshd_ciphers`, `nova_sshd_pubkey_add` and `nova_sshd_hostkey_add` in `group_vars/all.yml`.)
A client offering only classical key exchange (curve25519, nistp, Diffie-Hellman) is refused, so no session recorded
from now on can be opened by breaking X25519 or P-256 alone; no password or keyboard-interactive login is taken.

Every name comes from the machine's own OpenSSH (`ssh -Q kex`, `ssh -Q key`; on Linux the distro's, since the distro's
sshd reads the drop-ins too), because an sshd that reads a name it does not know refuses every connection. OpenSSH 10.6
renamed `ssh-mldsa44-ed25519@openssh.com` to `ssh-mldsa44-ed25519` and knows only the new name: macOS 27.3's update
left the MacBook's drop-in naming the old one, and the machine took no connection for 11 hours (2026-12-04). Each
post-quantum type is looked for in both spellings (`nova_sshd_pubkey_spellings`, `nova_sshd_hostkey_spellings`) and
written in the one the machine lists, or left out (the line is then a comment saying so). A post-quantum host key the
machine's OpenSSH cannot read (made by 10.5 under the old name) is moved to `<key>.unreadable` and made again.

One machine at a time (`serial: 1`):

1. On a Mac, Apple's own `sshd` must be the one that runs (`/System/Library/LaunchDaemons/ssh.plist` -> `/usr/libexec/sshd-keygen-wrapper` -> `/usr/sbin/sshd`, a regular executable file, with no custom `sshd` LaunchDaemon in `/Library/LaunchDaemons` beside `com.nova.sshd-guard.plist` and no `/opt/nova/openssh*` install: `SSHD CUSTOM-MACOS`), also under `--check`. Then the live config is read by `sshd -t`. One sshd refuses is reported (`SSHD <machine> LIVE-INVALID: ...`), and a
   `--check` run fails on it.
2. The machine's OpenSSH must offer a post-quantum kex of `nova_sshd_kex` (`sntrup761x25519` from 9.0,
   `mlkem768x25519` from 9.9), else the run stops there naming the upgrade (`SSHD UPGRADE`) and changes nothing.
3. The candidate: the live config copied to a temporary directory with the two drop-ins in place
   (`files/nova-sshd-candidate`), read by `sshd -t -f` and `sshd -T -f`, which must be exactly the lists and keys
   only. Anything else stops the run there (`SSHD INVALID <machine>: ...; nothing was installed`), also under `--check`.
4. The files as they are are kept for the revert, and a detached dead-man's switch is armed: after `nova_sshd_deadman`
   seconds (180) it creates the decision file and, if it created it, puts them back (the tailscale role's switch,
   `tla/SSHOff.tla`).
5. The drop-ins are written (each checked alone with `sshd -t -f`), the whole config is checked (`sshd -t`) and
   `sshd -T` must read the lists; sshd reloads (`systemctl try-reload-or-restart ssh.service` on Linux, which keeps
   open sessions; macOS starts sshd per connection).
6. From the control node, new connections (`ControlPath=none`): one must log in by key and negotiate a post-quantum
   kex; one offering only `curve25519-sha256,ecdh-sha2-nistp256` must be refused (`no matching key exchange method`);
   one that may not use a key must be told `Permission denied (publickey)`, publickey alone; and where the control
   node's ssh knows the machine's spelling of the post-quantum host key type, one taking only that type must verify
   the key made on the machine.
7. The play creates the decision file. If it loses to the switch, or any step failed, the files that were there
   before (or none) are put back, sshd reloads, and the run stops at that machine (`SSHD ROLLED-BACK <machine>`).

Once kept, the copies of the crypto drop-in set aside (`/etc/ssh/00-nova-crypto.conf.disabled` by hand,
`.invalid` by the guard) are removed. On a Mac, a LaunchDaemon (`com.nova.sshd-guard`, `files/nova-sshd-guard`) runs
`sshd -t` at boot and every `nova_sshd_guard_interval` seconds (60): when sshd refuses the config it moves the crypto
drop-in to `/etc/ssh/00-nova-crypto.conf.invalid`, so an OS update that renames an algorithm costs post-quantum key
exchange until the play runs again, never the machine; the keys-only drop-in stays. `nova-fleet health` fails
(`HEALTH FAIL <machine>: sshd -t refuses the live config: ...`, or `the crypto drop-in is set aside as ...`) on
Linux and macOS alike, under `--check` too.

The control node is left as it is (`SSHD <machine> LEFT`) unless `-e nova_sshd_control=true`: a person's own devices
reach it, and a phone or tablet ssh client (libssh2, for one) may have no post-quantum kex. A machine that does not
answer is `SSHD <machine> OFFLINE`. With `-e nova_sshd_pubkey_only=true` (for the control node, with
`nova_sshd_control`) the crypto drop-in only adds the post-quantum user key types: key exchange, ciphers and host keys
stay as the machine has them, and the classical-only connection must log in (`classical=kept`). One line per machine:
`SSHD <machine> kex=<negotiated> classical=<refused|kept> password=refused file=<set|as declared>[ live-was=INVALID][ pq-hostkey=<type> checked|not checked (...)]`,
or under `--check`, `SSHD <machine> WOULD-SET <files>`.

```
nova-fleet sshd --check --diff
nova-fleet sshd -- -l <one machine>     # a canary first
nova-fleet sshd
```

### sshd identities

With `-e nova_ssh_identity_dir=<dir>` (public keys, `<dir>/id_<name>.pub`, one line each) the same run places the keys
of `nova_ssh_root_identities` (names): each is a line of root's `/root/.ssh/authorized_keys` (root, 0600) on Linux; on
a Mac, where root does not log in, a line of the login's `~/.ssh/authorized_keys`. Lines already there stay. An AI's
own login is the `ai-logins` play's.

Every key and name is checked before anything is written (`SSHD IDS REFUSED ...`). A key of a type the machine's
OpenSSH does not know is placed all the same and works once OpenSSH there is upgraded. `accepts=` is what the sshd
answering port 22 takes: on a Linux machine `openssh` switched, nova-sshd's own binary reading
`/etc/ssh/nova-sshd.conf` (`sshd -T`), not the distro's sshd that the drop-in is written for. One line per machine:
`SSHD IDS <machine> accepts=<types|no: ...> root|login=<names> classical-on-root=<n> (<type comment>; ...)`,
the last counting root's keys of a type outside `nova_sshd_pubkey_spellings`.

```
nova-fleet sshd -- -l <one machine> -e nova_ssh_identity_dir=<dir> -e '{"nova_ssh_root_identities": ["alice"]}'
```

## ai-logins

One login per AI on every Linux machine (`all:!windows`; Macs and an offline machine are left, `AI-LOGINS <machine>
OFFLINE`), but a machine of `nova_ai_logins_never` (below), where none may exist. The AIs are `nova_ai_logins`, from a vars file beside the inventory (`-e @<vars file>`), one entry each:

```
# ai-logins.vars.yml
nova_ai_logins:
  - { name: alice, key: "ssh-ed25519 AAAA... alice", sudo: true }
  - { name: bob, key: ["ssh-ed25519 AAAA... bob", "ssh-ed25519 AAAA... bob-mas"] }
```

Each `name` must be an enabled friend row (`nova-config friend list`), not `root`, the record's login or the runner
login, and named once; each `key` one public key line or a list of them (every key that AI holds, such as its seat
key and its Nexus key; none twice); `sudo` true or false (default false). An empty list or any bad
entry refuses the run before anything is written (`AI-LOGINS REFUSED ...; nothing was changed`).

Per machine, as root:

| Made | What |
|---|---|
| user `<name>` | bash, password locked, its own group and `nova_ai_logins_group` (`nova-ai`, made by the play; sshd forwards an agent only into its members) and no other, comment `nova-fleet ai-logins` |
| `/home/<name>`, `~/.ssh` | `<name>:<name>` `0700` |
| `~/.ssh/authorized_keys` | `0600`, its own keys and nothing else (the whole file) |
| `/etc/sudoers.d/90-nova-ai-<name>` | only for `sudo: true`: `<name> ALL=(ALL:ALL) NOPASSWD: ALL`, `root:root` `0440`, read by `visudo -cf` before it is installed |
| `~/.gitconfig` `user.name`, `user.email` | the AI's own git identity (below); every other line of the file is left |

**Git identity.** Every commit an AI makes is its own, never a person's (`commit-guard` refuses an AI-marked commit
under a guarded person's address, and the cause is a login that commits as one): each login's `~/.gitconfig` gets
`user.name` and `user.email`, the entry's `git_name` and `git_email`, or by default the name capitalised and
`<name>@<nova_ai_git_domain>` (`robotgamedevelopers.ai`, `group_vars/all.yml`), as in
`{ name: rowan, key: ..., git_email: rowan@mas-bandwidth.com }`. A name that is not plain, an address that is not one,
two AIs with one address, or an address of `nova_push_guard_people` (when the run is given them) refuses the run before
anything is written (`AI-GIT-IDENTITY REFUSED`). `ai-users-macos` gives each AI user the same, in `/Users/<name>`. The
receipt's `git=<login>=<address> <unchanged|changed|would-change>...` names each. **Rollback:** `git config --file
~<name>/.gitconfig --unset user.name` and `--unset user.email`.

A `90-nova-ai-*` drop-in whose name has no sudo in the list is removed. An AI without sudo is root through no other login: a line of any
other login's `~/.ssh/authorized_keys` (root, the fleet login, a person's, a provider's) that holds any of those AIs'
keys, or whose comment is the AI's name or starts with it and `-`, `@`, `.` or `_` (a key minted for it elsewhere, such
as `<name>-fleet-<date>`), is removed by its exact key (`home-file.sh keys absent`, as the login; any type) and named in
`removed`. A sudo AI's keys elsewhere, each AI's own file, and a line with a forced command (`command="..."`, which gives no
shell: a git gate) are left. On WSL, whose interop runs `wsl.exe -u root`
for any login, only the sudo logins are made; the rest are `withheld`. Then each login is read back (`id -nG`,
`sudo -n -l -U`): one without sudo that is in a group of `nova_ssh_privileged_groups` or that sudo lets run anything,
or a sudo login that sudo does not let run all, stops the run (`AI-LOGINS STOP <machine>: ...`). A second run changes
nothing. A login of a name the list no longer has is left as it is and named `stale`. One line per machine:

```
AI-LOGINS <machine> logins=<names> sudo=<names> withheld=<names (WSL: interop is root)|-> pq-keys=<yes|no (...)> stale=<names|-> git=<login>=<address> <state>... removed=<name-key-from-login,...|->
```

`pq-keys` is whether the running sshd (nova-sshd where `openssh` switched the machine, else the distro's) takes a
post-quantum user key; `no` names the run that changes it (`nova-fleet openssh -- -l <machine>`).

A machine in `nova_ai_logins_never` (roles/ai-logins/defaults/main.yml, by inventory name; default `[virtualgo]`, a
managed infra host serving the Virtual Go game backend) never carries an AI's login: the play makes no login, no
`nova-ai` group and no drop-in there, and before anything is written it reads whether a login of `nova_ai_logins`, a
login whose comment is `nova-fleet ai-logins` or a `/etc/sudoers.d/90-nova-ai-*` drop-in is there. One found fails the
run naming each, and none is removed (the admin decides: `userdel -r <login>`, `rm <drop-in>`, or take the machine out
of the list):

```
AI-LOGINS NEVER <machine>: present login alice, /etc/sudoers.d/90-nova-ai-alice; this machine is in nova_ai_logins_never, where no AI login may exist; nothing was removed: ...
```

The AI keys in other logins and every key on record (below) are held there as on any machine. Its line is:

```
AI-LOGINS <machine> NEVER none present kept=<names|-> removed=<name-key-from-login,...|-> unrecorded=<n>
```

A login its owner keeps on such a machine by hand is named in `nova_ai_logins_never_kept` (`{virtualgo: [stella]}`):
that login and its own `90-nova-ai-<name>` drop-in fail nothing and are named `kept=`; the play never makes, changes or
removes them, and its `authorized_keys` is still held to `nova_authorized_keys` (the play writes nothing there, so
the audit is the only reader: list the login's keys under its name, `stella: [...]`). Any other login of
the list, of the play's comment or drop-in there still fails the run.

`--check` reads the logins there are and compares the home, `~/.ssh` and `authorized_keys` of each AI login that is
there already, so a key the vars no longer name shows as a diff before a run rewrites it; a login `--check` would only
make is not compared (it has nothing yet).

| Variable | Default | |
|---|---|---|
| `nova_ai_logins` | `[]` (refused) | the AIs, from the vars file |
| `nova_ai_logins_never` | `[virtualgo, uptime]` | machines on which no AI login may exist; `-e '{"nova_ai_logins_never": [...]}'` replaces the list |
| `nova_ai_logins_never_kept` | `{}` | a machine of `nova_ai_logins_never` -> the AI logins kept there by hand (named `kept=`, never made or removed) |
| `nova_ai_logins_comment` | `nova-fleet ai-logins` | the logins' comment: how a run knows the logins it made |
| `nova_ai_logins_sudoers` | `/etc/sudoers.d/90-nova-ai-` | a sudo login's drop-in, `<prefix><name>` |
| `nova_authorized_keys` | `{}` | every other login's keys on record (below) |
| `nova_authorized_keys_exclusive` | `false` | remove an unrecorded key instead of failing on it |

```
nova-fleet ai-logins --check --diff -- -e @ai-logins.vars.yml
nova-fleet ai-logins -- -e @ai-logins.vars.yml -l <one machine>     # a canary first
nova-fleet ai-logins -- -e @ai-logins.vars.yml
```

### Every key on record

Then every other login's keys, root's too, are read (`~/.ssh/authorized_keys` and `authorized_keys2` of each login
`getent passwd` lists) and held to `nova_authorized_keys`, a map in the same vars file from login to the key lines it
may hold:

```
# ai-logins.vars.yml
nova_authorized_keys:
  root: ["ssh-ed25519 AAAA... alice"]
  admin: ["ssh-ed25519 AAAA... alice", "ssh-ed25519 AAAA... backup-pull"]
```

A key is compared by the key itself (options and comment aside). Kept whatever the map says: the control node's key
(`nova_control_key`, roles/controlkey: the plays' way in) in a login the plays log in as, the fleet login and the
machine's admin login (`nova_admin_login`, root or another; "The admin login"); the runner login's loopback key
(`from="127.0.0.1,::1"`, comment `nova-localhost@<machine>`, github-runners); and a line with a forced command. Every
other key fails the run, after the play's writes, naming each (`AI-LOGINS UNRECORDED <machine>: <login> <file> <type>
<comment>; ...`). With `-e nova_authorized_keys_exclusive=true` each is removed by its exact key instead
(`home-file.sh keys absent`, as the login, any type; `--check` lists them as `would-remove=`), but only from a login the
map lists (a login it does not list is never pruned: nothing says what it should hold, so its keys stay named), and
never from a login the plays log in as while the control node's key is not in its file (the plays reach it some other
way). The receipt adds `unrecorded=<n>` and, when exclusive, `pruned=<logins>`.

```
nova-fleet ai-logins --check --diff -- -e @<vars file>                                     # names every unrecorded key
nova-fleet ai-logins --check --diff -- -e @<vars file> -e nova_authorized_keys_exclusive=true -l <canary>
nova-fleet ai-logins -- -e @<vars file> -e nova_authorized_keys_exclusive=true -l <canary>
```

## ssh-names

`ssh <machine>` by its tailnet name, from every machine of the fleet, over the tailnet: the name resolves everywhere,
and only the control node's login gets in. The play runs on every machine of the inventory, as its login, and writes
three things there:

- `~/.ssh/config.d/nova-fleet`: one block per machine of the inventory, `Host <name> <address>` with `HostName` the
  record's address, `User` the record's login, `UserKnownHostsFile ~/.ssh/known_hosts
  ~/.ssh/nova-fleet.known_hosts` and `KexAlgorithms mlkem768x25519-sha256,sntrup761x25519-sha512@openssh.com`: to a
  fleet machine the client offers post-quantum key exchange only, as its sshd takes only that (`sshd`). The address is the machine's MagicDNS name (the `tailscale` play records it), so
  `ssh <name>` resolves through MagicDNS and travels over the tailnet whatever `/etc/hosts` maps the short name to.
  Where every client of `nova_ssh_names_clients` (`ssh` on PATH and `/usr/bin/ssh`; an absent path skipped) lists a type of `nova_sshd_pubkey_add` in `-Q key`, each block also has `PubkeyAcceptedAlgorithms
  +ssh-mldsa44-ed25519` (10.5's `ssh-mldsa44-ed25519@openssh.com` where that is the spelling the clients list), so a post-quantum key is offered (an unknown type would break every ssh there).
  On the control node only, `-e nova_ssh_names_root_identity=~/.ssh/<key>` adds `Match originalhost <every name and
  address> user root` with that `IdentityFile`: `ssh root@<machine>` offers that key, and the record's logins keep theirs.
  Then one `Host *` block for every other connection the login makes: `KexAlgorithms
  mlkem768x25519-sha256,sntrup761x25519-sha512@openssh.com,curve25519-sha256` and `Ciphers
  aes256-gcm@openssh.com,chacha20-poly1305@openssh.com`. ssh reads the user's config before `/etc/ssh`, so this
  wins over macOS's `/etc/ssh/crypto.conf`, which puts `ecdh-sha2-nistp256` and `aes128-gcm` first; `curve25519-sha256`
  is the fallback for an sshd with no PQ kex. Every algorithm name in the file is one every client of
  `nova_ssh_names_clients` lists now (`-Q key`, `-Q HostKeyAlgorithms`, `-Q kex`; OpenSSH 10.6 renamed
  `ssh-mldsa44-ed25519@openssh.com` to `ssh-mldsa44-ed25519`), and the file goes into place only after each of those
  clients reads it (`ssh -G -F <new file> <name>`, exit 0): otherwise the run fails with `SSH-NAMES REFUSED` and the
  client's own error, and the file that was there stays (`--check` does not run that read, so it can show a change
  the run then refuses). A post-quantum host key is preferred only where its stored type is spelled as the client
  spells it. After an OpenSSH update (a macOS update) run `nova-fleet
  ssh-names` again: a file written before it names what the old client knew.
- `~/.ssh/nova-fleet.known_hosts`: each machine's ed25519 host key, as `<name>,<address> ssh-ed25519 ...`, read from
  the machine itself (`/etc/ssh/ssh_host_ed25519_key.pub`) over the play's own connection, whose host key the control
  node checks. Tailscale SSH presents the same key. A machine that does not answer this run keeps the line the file
  held. It sits outside `config.d`, so a login that includes `~/.ssh/config.d/*` never reads it as config.
- `Include ~/.ssh/config.d/nova-fleet` as the first line of `~/.ssh/config` (moved there from elsewhere at the top
  level, CRLF lines too; the file made if there is none; through a symlink, the file it names); nothing else in the
  file is changed, and the file as it was is kept beside it as `config.<n>.<time>~` (undo: move it back). An `Include`
  of it inside a `Host` or `Match` block (a `Match all` included) is moved out to the first line too, and the run
  prints `SSH-NAMES <machine> INCLUDE MOVED` with the line it was on. The control node's (`tag:control`)
  `~/.ssh/config` is its login's own and never written: a misplaced `Include` there is reported as
  `SSH-NAMES <machine> INCLUDE NOT WRITTEN` with the line to move by hand.

A key pair the fleet retired leaves the login's `~/.ssh` for `~/.ssh/retired/` (undo: move it back):
`nova_ssh_retired_keys` (a host or group variable, or `-e`) is a list of SHA256 fingerprints, each checked against
`SHA256:` and 43 base64 characters before anything runs, and a `~/.ssh/*.pub` with one of them goes together with its
private half, provided that half derives the same public key (`ssh-keygen -y`). A private half that derives another
key, or needs a passphrase, is left and reported. The control node's own pairs are its way in to every machine and are
never moved (`RETIRED-KEYS left: the control node's keys ...`); retire them by hand. `authorized_keys` is not touched:
take a retired key out of it by hand. Each machine prints `SSH-NAMES <machine> RETIRED-KEYS
<retired|would-retire|left> <path> <fingerprint>` per pair (`none here` when it holds none).

```
nova-fleet ssh-names --check -- -e '{"nova_ssh_retired_keys": ["SHA256:..."]}'
```

`nova_ssh_revoked_keys` (`-e`, or a host or group variable) maps a machine's name to SHA256 fingerprints: each
line of that machine login's `~/.ssh/authorized_keys` whose key has one of them is removed, and every other line
stays byte for byte (a line `ssh-keygen` cannot read, such as a key type this OpenSSH does not know, stays). Before
anything is removed, the control node logs in to the machine on a fresh connection (no agent, `IdentitiesOnly`)
offering only its own identity files for it (`ssh -G`) whose fingerprints are not revoked; if that fails, nothing is
removed (`SSH-NAMES REVOKE REFUSED`). One line per named machine: `SSH-NAMES <machine> REVOKED-KEYS
<revoked|would-revoke> <fingerprint>...` or `none here`. The first use (2026-12-04) removed the MacBook's way in to
space, the mesh's one open pair.

```
nova-fleet ssh-names --check -- -e '{"nova_ssh_revoked_keys": {"space": ["SHA256:..."]}}'
```

Before anything is written anywhere, every machine checks the whole record and every key read against the tailnet as
the control node's `tailscale status --json` shows it, and the run is refused (`SSH-NAMES REFUSED ...`, naming the
machine and the field) on: an address that is not `<label>.<the tailnet's MagicDNS suffix>` or an IP; a user that is
not a login name (`[a-z_][a-z0-9_-]*`); a host key that is not one the tailnet publishes for that machine; a tailnet
that cannot be read. A machine that does not serve Tailscale SSH publishes no host key, so its key is written
unchecked and named in the receipt. A write limited with `-l` is refused too: every machine's file holds every
machine's key, so a write runs on all of them (`--check` takes `-l`).

ssh takes the first value it reads for an option, so for a fleet name the `HostName` and `User` of this file win over
a hand-written `Host` block of the same name later in `~/.ssh/config`, and that block's other options (an
`IdentityFile`, a `HostKeyAlias`, `ControlMaster`) still apply. A machine added to the record has its name everywhere
on the next run.

The fleet names a login's own blocks check under a `HostKeyAlias` are read with `ssh -G -F` over a copy of
`~/.ssh/config` without the play's `Include` line, so a fleet file the machine's ssh refuses never blocks its own
rewrite (the MacBook, 2026-12-04: OpenSSH 10.6 refused the file's `ssh-mldsa44-ed25519@openssh.com`, and every
`ssh -G` with it).

The names say where a machine is; they let no one in. A login from one machine to another is refused by design: the
fleet's rule is "CI jobs should not have root or sudo, nor any way to get it" (the fleet's owner, 2026-11-10), a CI
job runs as a machine's login, and that login sudoes with no password, so a machine that could log in to another
would give a job root there (`tailscale` above). Tailscale SSH is off and no ssh rule names a machine's tag, so a
target's sshd decides, and a login's `authorized_keys` holds the control node's key and its provider's first keys,
never another machine's; this play writes no `authorized_keys`. The control node is the one way in: a transfer
between machines goes through it.

Then two checks, all pairs at once, never under `--check`:

- The mesh: from each machine but the control node (`tag:control` on the tailnet), `ssh -o BatchMode=yes -o
  ConnectTimeout=10 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=~/.ssh/nova-fleet.known_hosts <name> true` to
  every other machine that answered this run, the control node included. Each must be refused by the far side:
  `Permission denied (publickey...` from sshd, or `tailnet policy does not permit` from Tailscale SSH. A login that
  succeeds fails the run, naming the pair (`SSH-NAMES MESH <machine> OPEN <machine>-><target>`), and so does a host
  key that does not match the fleet's known hosts (`SSH-NAMES MESH <machine> HOSTKEY <target>`): that refusal is the
  client's and says nothing about the far side. A pair that times out, or fails another way (no route, no sshd, a
  local error), is reported and does not fail the run: it is no login.
- The control node: from the control node, `ssh -o BatchMode=yes -o ConnectTimeout=10 -o StrictHostKeyChecking=yes -l
  <the record's login> <the record's address> true` to every machine that answered this run but itself, with its own
  `known_hosts`. Each must log in by key; one that does not fails the run with ssh's own last line
  (`SSH-NAMES CONTROL FAILED ...`). A machine whose node still publishes host keys in `tailscale status` still
  serves Tailscale SSH, which lets in a node and not a key, so its login proves nothing: it is reported
  `tailscale-ssh` and fails the run (run `nova-fleet tailscale` on it).

A machine that did not answer (a laptop asleep or away) is `OFFLINE`, skipped, and never fails the run.

```
nova-fleet ssh-names --check --diff
nova-fleet ssh-names
```

**Check.** Per machine `SSH-NAMES <machine> machines=<n> online=<n> config=<written|same> known_hosts=<written|same>
include=<set|moved-out-of-a-block|first|not-first-left> unchecked=<names>`, `SSH-NAMES MESH <machine> refused=<n> open=<pairs>
timeout=<names> unreached=<names> offline=<names>` (none for the control node), and once `SSH-NAMES CONTROL ok=<n>
failed=<names> offline=<names>`; a machine that did not answer prints `SSH-NAMES <machine> OFFLINE`. Under `--check`
nothing is written and no pair is tried. **Rollback.** Remove the `Include` line, `~/.ssh/config.d/nova-fleet` and
`~/.ssh/nova-fleet.known_hosts`.

### An AI's hops

On a Linux machine, each member of `nova_ai_logins_group` (an AI's login, `ai-logins`) gets the same fleet config, written
as root into its home: `~/.ssh/config` (the Include line alone), `~/.ssh/config.d/nova-fleet` with `User <the AI>` and
`ForwardAgent yes` in every fleet machine's block (the `Host *` block forwards nothing), and
`~/.ssh/nova-fleet.known_hosts`. The post-quantum types in it are those of the ssh first on a login's `PATH`
(`/usr/local/bin/ssh` where `openssh` linked it). So an AI that logs in to one fleet machine with its key in a forwarded
agent runs `ssh <machine>` from there into its own login on the next, and on from that one; the key is on no machine,
and sshd forwards the agent into no other login.

Then, from the control node, for each AI: a ring over the machines where it has a login and its ssh takes the
post-quantum type, each machine to the next, as the AI with its key (`nova_ssh_names_ai_secret` in its seat
`nova_ssh_names_ai_seat`, `nova_ssh_names_ai_key`) in a throwaway 300-second agent, forwarded: `ssh <next> true` must log
in. Each pair is also asked one refusal, by one AI in turn: another AI's login on the next machine, or the record's
login there; it must be refused (`Permission denied (publickey`). One refusal per pair keeps a machine's sshd
`PerSourcePenalties` under its 15-second threshold. An AI with no seat key file on the control node is `unproven`.

```
SSH-NAMES AI-HOPS ok=<n> failed=<ai:A->B,...|-> timeout=<...|-> refused=<ai:A->user@B,...|-> open=<...|-> unreached=<...|-> unproven=<...|->
```

A failed hop or an open refusal fails the run (`SSH-NAMES AI-HOPS FAILED ...`).

## seat

Each machine's seat in the secrets store. The seat is `nova_seat`, the machine's name unless a host variable says
otherwise: the name `nova-secrets --as` and `services` open it by. A plain Windows host and a managed machine (group
`managed`, "Inventory") have none: both plays target `all:!windows:!managed`, and run by `join`, the machine joining
less `managed`.

1. On the machine: `<nova_secrets_key_dir>/<seat>.key` made by `age-keygen` where it is missing; never over an
   existing file, never copied. It is of the kind of the store's `recovery.pub`: post-quantum (`-pq`) for an
   `age1pq1...` recovery key, else classic (`-pq=false`), since nova-secrets refuses a seat file sealed to both kinds.
   Only the public half leaves the machine.
2. On the control node, in your clone of the store (`nova_seal_store`): where `.sops.yaml` has no rule for the seat,
   `nova-secrets seat add <seat> <public half> --store <clone>`, which writes the rule and commits it. The public
   half is also pinned outside the store, `<nova_seal_pins>/<seat>.pub`, the key `nova-secrets grant` seals to,
   before the rule is committed. A rule or a pin that names a different key (a rebuilt machine's old seat) stops the
   run by name: replacing a seat is yours.

```
nova-fleet seat --check --diff -- -l web-1 -e nova_seal_store=$HOME/secrets
nova-fleet seat -- -l web-1 -e nova_seal_store=$HOME/secrets
git -C $HOME/secrets push
```

Then fill the seat from the control seat on the control node, `nova-secrets grant NAME --to <seat> --pins P --as
<control seat> --store S --key K` (no `--pub`: the pin is there), which is what `join.yml` does, or set a value of its
own on the machine with its own key and the recovery pin join.yml put there (`nova-secrets set NAME --as <seat>
--store S --key K --pins P`).

| Variable | Default | |
|---|---|---|
| `nova_seal_store` | none, required | the control node's clone of the secrets store |
| `nova_seal_pins` | `~/.config/nova-secrets/pins` | where the seat's public key is pinned on the control node |
| `nova_seat` | the machine's name | |
| `nova_secrets_key_dir` | `~/.config/nova-secrets` | where `<seat>.key` lives on the machine |
| `nova_age_keygen` | `<nova_bin_dir>/age-keygen`, Homebrew's on macOS | |

**Check.** `SEAT PUB <seat> age1...` and `SEAT <seat> host=<machine> rule=present pin=present`; `nova-secrets seat list
--store S` shows `rule=yes`. **Rollback.** Before the push, `git -C S reset --hard HEAD~1`; after it, `git revert` the
`seat <seat>` commit. The key file on the machine is left; delete it by hand if the machine leaves.

**Post-quantum seat keys** (nexus `docs/post-quantum-migration.md`, 1.2 and 1.7; `nova-secrets rekey`). With
`-e nova_seat_pq=<step>` the play does that one step on each machine and nothing else (no rule, no pin). The step is
for the machine's own seat; with `-e nova_seal_store=S` it is also for every other seat kept on that machine: each
`<name>.key` (or `.pq.key`, `.classic.key`) in the key directory whose `<name>` has a rule in `S/.sops.yaml`, such as
an AI's or a person's seat. A seat kept as `<name>/identity.age` (no `<name>.key`) is found the same way; its new key is
`<name>/identity.pq.age` and a swap keeps the old one as `<name>/identity.classic.age`. A key with no rule there (the recovery key, a local tool's key) is never touched:

| Step | What it does | Again |
|---|---|---|
| `mint` | `<seat>.pq.key` made by `age-keygen -pq` (mode 0600) beside `<seat>.key` where missing; the old key is never touched. Prints `SEAT PQ PUB <seat> age1pq1...` (the public half; no private half is printed). With `-e nova_seat_pq_keys=<file>`, writes `<seat> <public half>` into that file on the control node (0600, one line per seat, the keys file `rekey --keys` reads); a line that names another key for the seat stops the run | `present`; `already-pq` when `<seat>.key` is post-quantum; `already-swapped` after a swap |
| `swap` | after the store's rekey: `<seat>.key` moved to `<seat>.classic.key`, then `<seat>.pq.key` to `<seat>.key` | `already` |
| `swap-back` | the rollback: `<seat>.key` back to `<seat>.pq.key`, then `<seat>.classic.key` back to `<seat>.key`, byte for byte | `already` |

A swap or swap-back cut off between its two moves (no `<seat>.key`, both others there) is finished by running either
step again (`resumed`), in that step's direction; the seat play proper refuses to make a new `<seat>.key` in that
state. A step needs age 1.3 or later on the machine. Receipt per machine: `SEAT PQ <seat> host=<machine>
step=<step> result=<minted|present|already-pq|already-swapped|swapped|already|swapped-back|resumed>`; under
`--check`, `would-mint`, `would-swap`, `would-swap-back` or `would-resume` and nothing written. A refusal is
`SEAT PQ STOP <seat>: <cause>`.

```
nova-fleet seat --check -- -e nova_seat_pq=mint
nova-fleet seat -- -e nova_seat_pq=mint -e nova_seat_pq_keys=$HOME/pq-rekey/keys
nova-fleet seat -- -e nova_seat_pq=mint -e nova_seat_pq_keys=$HOME/pq-rekey/keys -e nova_seal_store=S   # every seat kept on each machine
nova-fleet seat -- -l web-1 -e nova_seat_pq=swap        # after the rekey, then secrets-refresh for web-1
nova-fleet seat -- -l web-1 -e nova_seat_pq=swap-back   # rollback
```

Deleting `<seat>.classic.key` after a working day (runbook 1.9) is not a step here yet.

## redis

The Redis `nova-bus` talks to, on each machine of the `services` group: the distribution's `redis-server` (7.0 or newer)
run by its own unit `nova-redis` on port 6379, listening on the machine's tailnet address only, AOF on (a crash loses
at most a second), `maxmemory` with no eviction.

- ACL users, each with a password made once on the machine (`<nova_redis_dir>/<user>.pass`, 0600, never regenerated
  while the file exists): `bus` (what nova-bus sends: streams and presence keys under `bus:`, nothing in `@dangerous`),
  `viewer` (read only) and `admin` (this play's own; its password never leaves the machine). `default` is off: a
  client must name its user.
- An ACL change is applied to the running server with `ACL LOAD`; nothing restarts for it. A change of the config or
  the unit restarts the server only after a `SAVE` and a finished AOF rewrite; a failed checkpoint refuses the
  restart. A server older than the admin user is restarted once only with `-e nova_redis_bootstrap=true`.
- With `nova_seal_store`, `nova_seal_seat` and `nova_seal_key` given, the bus password is set into that seat as
  `NOVA_BUS_PASSWORD` (from the machine's file to `nova-secrets set`'s stdin on the control node; never argv, a log or
  a file in the clear). A seat that holds the name already is left as it is. Push the store after.

On macOS (`tasks/darwin.yml`) the role adopts a server another supervisor already runs from
`<nova_redis_dir>/nova-redis.conf` (whose `aclfile` must be `<nova_redis_dir>/users.acl`, and which `INFO server`
must name as its `config_file`), and owns its passwords and `users.acl` only. The config, the data and the supervisor
are left as they are; nothing on macOS restarts, saves or reconfigures the server, and the handlers do not run there.
`users.acl` is rendered as `users.acl.next`; the server's ACL (its user names and each user's password hashes) is
compared with it, and it with `users.acl`. All equal: no `ACL LOAD`; `users.acl.applied` is seeded if missing. Any
difference, or a server that does not answer the admin user, stops the run naming users only and removes
`users.acl.next`, unless `-e nova_redis_darwin_change=true`: then `users.acl.next` becomes `users.acl` and is loaded
with `ACL LOAD`, the server's clients counted before and after. No seal on macOS. The receipt is `REDIS <machine> ...
acl=<same; applied=already|seeded; no ACL LOAD | loaded n users> clients-before=connected=<n>;users=<user>:<n>,...
restarted=no seal=not-run proof=names-match,<user>-hashes-match,<user>-login-ok,...`.

A client then runs with `NOVA_BUS_REDIS=<machine's tailnet name>:6379`, `NOVA_BUS_USER=bus` and `NOVA_BUS_PASSWORD`
from its seat; as a service row: `--env '{"NOVA_BUS_REDIS":"<host>:6379","NOVA_BUS_USER":"bus"}' --keys
NOVA_BUS_PASSWORD --seat <seat>`.

```
nova-fleet redis --check --diff
nova-fleet redis -- -e nova_seal_store=$HOME/secrets -e nova_seal_seat=<seat> \
  -e nova_seal_key=$HOME/.config/nova-secrets/<seat>.key
```

| Variable | Default | |
|---|---|---|
| `nova_redis_port` | `6379` | the distribution's own `redis-server` unit listens on 127.0.0.1 and is left as it is |
| `nova_redis_bind` | the tailnet address | a list replaces it |
| `nova_redis_dir` | `/var/lib/nova-redis` | data, passwords, `users.acl`; on macOS the adopted server's directory |
| `nova_redis_unit` | `nova-redis` | |
| `nova_redis_maxmemory` | `2gb` | |
| `nova_redis_users` | bus, viewer, admin | `{name, rules}` each |
| `nova_redis_darwin_change` | `false` | macOS: `true` lets a rendered ACL that differs from the server's be loaded |
| `nova_redis_brew_prefix`, `nova_redis_cli` | `/opt/homebrew`, its `bin/redis-cli` on macOS (`redis-cli` elsewhere) | |
| `nova_redis_seal_user`, `nova_redis_seal_name` | `bus`, `NOVA_BUS_PASSWORD` | |
| `nova_seal_store`, `nova_seal_seat`, `nova_seal_key` | none | all three, or no seal |

**Check.** `REDIS <machine> port=6379 bind=<100.x> version=<v> acl=same saved=no restarted=no` and `SEAL
NOVA_BUS_PASSWORD present in seat <seat>`; then `nova-bus who` from a member. **Rollback.** `systemctl disable --now
nova-redis` and `rm /etc/systemd/system/nova-redis.service`; `/var/lib/nova-redis` (the data and the passwords) is
left.

## postgres

The PostgreSQL nova-config keeps the fleet in, on each machine of the `services` group: `postgresql-<version>` from
the release's main or the PostgreSQL project's repository (its key refused unless its fingerprint is the pinned one),
listening on the tailnet address only; `scram-sha-256` from `nova_pg_allow_cidr` for the one database and everything
else rejected. The Debian cluster is adopted as it is: the play owns `conf.d/nova.conf`, `pg_hba.conf`, the database,
the roles of `nova_pg_roles` and the schema each owns (by default nova-config's: `nova_admin` owns the database,
`nova_config` owns schema `config`, `nova_read` reads it), nova-config's grants and default privileges on `config`,
and a nightly `pg_dump -Fc` kept `nova_pg_dump_keep_days`. It never drops a role, a schema or a database. Each role's
password is made once on the machine (`<nova_pg_dir>/<role>.pass`, root 0600) and proven by a login over the tailnet
address; only a role whose proof fails has its password set. With the three `nova_seal_*` variables, each role's
password that names a `secret` is set into that seat under that name (by default `nova_config`'s, as
`NOVA_PG_PASSWORD`, the name nova-config reads), then granted to the role's `seats` with `nova-secrets grant`.

```
nova-fleet postgres --check --diff
nova-fleet postgres -- -e nova_seal_store=$HOME/secrets -e nova_seal_seat=<seat> \
  -e nova_seal_key=$HOME/.config/nova-secrets/<seat>.key
nova-config schema | psql "postgres://nova_admin@<store>:5432/nova"      # the tables, once and after an upgrade
```

Another tool's role is one more entry. A list given with `-e` replaces the default, so it keeps nova-config's three:

```
nova-fleet postgres -- -e nova_seal_store=$HOME/secrets -e nova_seal_seat=<seat> \
  -e nova_seal_key=$HOME/.config/nova-secrets/<seat>.key -e '{"nova_pg_roles": [
    {"role": "nova_admin", "flags": "LOGIN CREATEDB CREATEROLE", "want": "t|t|t"},
    {"role": "nova_config", "schema": "config", "secret": "NOVA_PG_PASSWORD"},
    {"role": "nova_read"},
    {"role": "nova_sprint", "schema": "sprint", "secret": "NOVA_SPRINT_PG_PASSWORD", "seats": ["<seat>"]}]}'
```

The schema is applied as the database owner (`nova_admin`), never as `nova_config`: it starts with `CREATE SCHEMA IF
NOT EXISTS config`, which needs CREATE on the database, so as `nova_config` it stops with `permission denied for
database nova` and rolls back. Upgrading a store made by v1 to the v2 tables is the same one line, as the owner:
`nova-config schema | psql -1 -v ON_ERROR_STOP=1 "postgres://nova_admin@<store>:5432/nova"`.

| Variable | Default | |
|---|---|---|
| `nova_pg_version` | `18` | one major across the fleet |
| `nova_pg_source` | `auto` | `distro`, `pgdg`, or `auto` (distro when apt offers the package) |
| `nova_pg_listen` | the tailnet address | |
| `nova_pg_port`, `nova_pg_db` | `5432`, `nova` | |
| `nova_pg_allow_cidr` | `100.64.0.0/10` | the range tailscale assigns |
| `nova_pg_dir` | `/var/lib/nova-pg` | passwords and dumps |
| `nova_pg_brew_data`, `nova_pg_brew_bin`, `nova_pg_brew_socket` | `/opt/homebrew/var/postgresql@<version>`, its `bin`, `/tmp` | macOS: the Homebrew cluster, its tools and its socket directory |
| `nova_pg_loopback_trust` | `[nova_read]` | macOS: roles let in on loopback to `nova_pg_db` with no password |
| `nova_pg_loopback_proof` | `{nova_config: NOVA_PG_PASSWORD, nova_sprint: NOVA_SPRINT_PG_PASSWORD}` | macOS: roles proven on loopback after the reload, each with the environment variable holding its password |
| `nova_pg_dump_on_calendar`, `nova_pg_dump_keep_days` | `*-*-* 03:15:00 UTC`, `14` | |
| `nova_pg_roles` | nova-config's three | each `{role, schema, secret, seats}`: the role, the schema it owns (`""` none), the nova-secrets name its password is sealed as (`""` none), the seats that name is granted to; optional `flags`, `want` (default `LOGIN NOCREATEDB NOCREATEROLE`, `t\|f\|f`). A name that is not a plain identifier, or one given twice, stops the run first |

**On macOS** the role manages a Homebrew cluster's `pg_hba.conf` and `pg_ident.conf` and nothing else
(`roles/postgres/tasks/darwin.yml`; the data directory `nova_pg_brew_data`, by default
`/opt/homebrew/var/postgresql@<version>`). Over the socket every connection is `peer` through the map `nova`: an OS
login is the role of its own name, and the cluster's owner (a superuser already) may be any role. On loopback a password
(`scram-sha-256`), but for the roles `nova_pg_loopback_trust` names (default `nova_read`, the read role, which has no
password a reader on the store's machine could be given) on `nova_pg_db`; from `nova_pg_allow_cidr` and
`nova_pg_allow_cidr6` (`fd7a:115c:a1e0::/48`, the tailnet's IPv6 range) a password for `nova_pg_db`; everything else
rejected. So no local user can reach a role it is not, and no role with a password is
reached without it. The server parses the new files (`pg_hba_file_rules`, `pg_ident_file_mappings`) before `pg_ctl
reload`; after it the owner must log in over the socket, loopback must refuse the owner with no password, each
`nova_pg_loopback_trust` role must get in, and each role of `nova_pg_loopback_proof` (default `nova_config` with
`NOVA_PG_PASSWORD`, `nova_sprint` with `NOVA_SPRINT_PG_PASSWORD`) must log in on loopback with the password the
control node's environment holds under that name (in `PGPASSWORD`, never an argument). A name missing from the
environment stops the run before anything is written (`PG STOP`); a failed parse or proof puts back the files that
were there and reloads (`PG ROLLED-BACK <machine>: <why>`). One line: `PG <machine> access set|WOULD-SET|as declared
local=peer loopback=scram-sha-256 loopback-trust=<roles> tailnet=<cidrs>`.

```
nova-secrets exec --only NOVA_PG_PASSWORD,NOVA_SPRINT_PG_PASSWORD -- nova-fleet postgres --check --diff -- -l <mac>
nova-secrets exec --only NOVA_PG_PASSWORD,NOVA_SPRINT_PG_PASSWORD -- nova-fleet postgres -- -l <mac>
```

**Check.** `PG OK <machine> version=18 db=nova listen=<100.x>:5432 roles=3 timer=enabled changed=nothing` and `PG
REACH from=control`; a run with a gap ends `PG FAIL` with what is wrong. **Rollback.** `systemctl disable --now
nova-pg-dump.timer`; remove `conf.d/nova.conf`, restore `pg_hba.conf` and restart the cluster. The database, the
roles and the dumps are left.

## secrets-refresh

A machine's copy of the store stays fresh by a push from the control node (rsync over the ssh the play has, the
machine's host key verified as everywhere else; rsync on the machine comes from join): `nova-fleet up` step 8 copies
the encrypted store (no `.git`, stale files deleted, 0700/0600) to each machine's `nova_secrets_store`, and running
`up` again, or `nova-fleet secrets-refresh -- -e nova_seal_store=S`, pushes again. No machine needs read access to the
store's repository, and nothing on a machine fetches the store on a clock. A managed machine (group `managed`,
"Inventory") is never pushed the store: the play targets `all:!windows:!managed`. A second play in the file targets
`managed:!windows` and removes what such a machine holds of it (the copy of the store, the seat key, the pins and the
login's `NOVA_SECRETS_*` lines), for a machine that held a seat before its row became managed; the control node's seat
rule, grants file and pin go with `nova-secrets seat remove`.

The machine that writes the store sets `nova_secrets_refresh: false`, which changes nothing there.

```
nova-fleet secrets-refresh --check --diff -- -e nova_seal_store=S
nova-fleet secrets-refresh -- -e nova_seal_store=S
```

| Variable | Default | |
|---|---|---|
| `nova_seal_store` | none, required | the control node's clone of the store, to push; without it a machine with `nova_secrets_refresh: true` stops before anything changes, and a directory without `.sops.yaml` and `recovery.pub` is refused before the push |
| `nova_secrets_refresh` | `true` | `false` skips the push |

**Check.** `SECRETS-REFRESH <machine> mode=push files=<n> pushed` (or `same`). **Rollback.** Push the previous
commit of the store: check it out in the clone and run again.

## health

Guards that let a Linux machine get out of trouble by itself, and a disk report. Each is one file the play owns;
applying it restarts only the daemon it configures, never the login's units. A darwin machine gets only the Go build
cache trim and the reserve capacity below.

- nova-reserve's capacity, on Linux and macOS, for each machine `nova_reserve_slots` names (`{<machine>: <slots>}`,
  given with `-e`; a machine it does not name keeps its capacity): `nova-reserve set --slots <n>` in `nova_reserve_dir`,
  only while `nova-reserve status` shows no slot, `gate` or `all` held. A held one leaves it as it is and the run goes
  on: `RESERVE-CAPACITY SKIP host=<machine> capacity=<n> want=<n>: held <slots>; run again once nova-reserve status shows them free`.
  The receipt is `RESERVE-CAPACITY host=<machine> slots=<n> unchanged`, `set from <n>`, `would-set from <n>` under `--check`, or `skipped (held)`.
  A machine without `nova-reserve` in `nova_bin_dir` keeps the rest of the play: `RESERVE-CAPACITY SKIP host=<machine> want=<n>: no <bin>/nova-reserve; run: nova-fleet install -- -e nova_tools_version=<tag> -l <machine>`.

- The journal kept on disk (`/etc/systemd/journald.conf.d/90-nova-journal.conf`), up to `nova_health_journal_max_use`,
  so the boots before a failure can be read.
- A kernel panic reboots after `nova_health_panic_reboot` seconds, and an oops is a panic
  (`/etc/sysctl.d/90-nova-panic.conf`).
- Sessions over ssh run at OOM score 0 (`ssh.service.d/90-nova-oom.conf`; Debian's unit gives every session -1000, so a
  runaway command leaves the kernel nothing it may kill). sshd keeps -1000 for itself; open sessions survive the restart.
- rsyslog's files rotate at `nova_health_log_maxsize` as well, and a file of `nova_health_log_files` already over
  `nova_health_log_trim` bytes is cut to its first and last 32 MiB (kept beside it as `.flood`) and emptied.
- The login's user slice is killed inside at `nova_health_user_memory_max_pct` of RAM, and a killed user manager comes
  back (`user-<uid>.slice.d/90-nova-memory.conf`, `user@.service.d/90-nova-restart.conf`).
- On a `bench` or `runner` machine, `/system.slice` (`CPUWeight` and `IOWeight` `nova_health_system_slice_weight`, `10000`)
  outweighs `/user.slice` (`nova_health_user_slice_weight`, `1`) in `system.slice.d/90-nova-priority.conf` and
  `user.slice.d/90-nova-priority.conf`, so user builds yield CPU and disk I/O to 2-minute CI jobs while taking 100% when CI is idle.
- The login's user manager may lock `nova_service_memlock` (`user@<uid>.service.d/90-nova-memlock.conf`): a user
  unit cannot go past its manager's limit, and the services play gives its units that `LimitMEMLOCK`. A running
  manager's limit is raised in place (`prlimit`), so none of its units restarts.
- The login's ssh sessions, and what they start (nova-reserve's commands among them), may lock `nova_login_memlock`
  (`unlimited`, soft and hard; `/etc/security/limits.d/90-nova-memlock.conf`, read by pam_limits): what the runner
  units' `LimitMEMLOCK=infinity` gives CI, so an io_uring step locks the same on a bench as in CI. The login's user
  slice `MemoryMax` still bounds it. The next session has it; `nova-fleet health -- -l <machine> --tags memlock`
  writes this file and nothing else.
- Leftovers of older tooling are removed where found (a unit stopped and disabled first): rowan-tools'
  `90-nova-host-memory.conf` drop-ins (ssh, tailscaled, user.slice), v1's member and reader `20-memory.conf`
  drop-ins, a `nova-pg-dump.timer` with no `nova-pg-dump.service`, the hand `~/.config/systemd/user/service.d/90-nova-memlock.conf`,
  v1's `actions.runner.mas-bandwidth-nova-sprint.*` units and an unregistered `~/actions-runner-nova-sprint-*`.
- `nova-disk-report` every hour from `nova-disk-report.timer`: one line in the journal for /, the home filesystem
  and swap, `DISK-WARN` at priority warning over `nova_health_disk_warn_pct`, `DISK-CRIT` at priority crit at or over
  `nova_health_disk_crit_pct` (95). `nova-fleet health` fails by name on either.
- `nova-disk-clean` every hour from `nova-disk-clean.timer`, as the login: a top-level entry it owns in
  `nova_health_disk_clean_dirs` (`/tmp`) or a runner's `TMPDIR` goes whole once nothing under it changed (ctime, which an unpack cannot set back) for
  `nova_health_disk_clean_age_min`, it holds no socket, FIFO, `.git`, quarantine, pid or lock file, and no process of
  the login works in it, runs from it, maps it or holds a file in it (checked again just before the removal). A root
  that is `/`, the home or above it, or under a runner's `_work` or `actions-runner*` is refused (`CLEAN-REFUSED`); a file
  of `nova_health_disk_clean_caches` (Go's build cache) unchanged that long goes too. On a filesystem over
  `nova_health_disk_warn_pct` the age is `nova_health_disk_clean_pressed_min`. One `CLEAN` line per removal and a
  `CLEAN-DONE` line in the journal. A runner login of its own (github-runners, "The runner login") gets its own
  `nova-disk-clean-<login>.timer`, run as it, for `/tmp`, its runners' `TMPDIR`s and its Go build cache: the clean
  removes only what its user owns.
- The same hourly run (fleet login only) removes old work clones in the home (`nova_health_disk_clean_work_*`): a top-level
  directory by a work name (`rowan-*`, `w*`, `fix*`, `green-*`, ...) or a child of a container (`work`, `rowan-jobs`, ...) with nothing
  changed under it for 6 hours and no process in or holding it, never `sdk`, runners, services or a friend's (`emma-*`, ...). It also
  holds the Go build cache to `nova_health_disk_clean_gocache_max_gb` (20), oldest files first, the age stepping down from
  a day to `nova_health_disk_clean_pressed_min` and never below it: Go refreshes an entry it uses only past an hour, so a younger
  file may belong to a running build. A cache still over the cap there stays and says `CLEAN-OVER-CAP` at priority warning. A Go build cache anywhere under `nova_health_disk_clean_cache_roots` (`/var/tmp`, the home; found by Go's `trim.txt` and README, whatever the folder is called) loses its files unchanged for the same age. `DISK-WARN` is at 85% used (under 15% free).

```
nova-fleet health --check --diff
nova-fleet health
journalctl -t nova-disk-report --since -1d        # the disk lines
journalctl -t nova-disk-clean --since -1d         # what the clean removed
cat ~/Library/Logs/nova-go-cache-clean.log         # a Mac: what the trim removed
```

On a Mac the role does one thing: `nova-go-cache-clean`, hourly from the LaunchDaemon `com.nova.go-cache-clean` run as
the login, removes the files of the Go build cache `go env GOCACHE` names in the login's shell, and of the runners' cache
when the record's `runner_env` names another `GOCACHE` (an absolute `go-build` dir outside `/Volumes`), that are unchanged for
`nova_health_disk_clean_age_min` (`nova_health_disk_clean_pressed_min` on a volume over `nova_health_disk_warn_pct`).
No temp or working directory is touched; `nova_health_disk_clean: false` turns it off, and a cache under `/Volumes`
gets no daemon (launchd cannot read a removable volume without a privacy grant; Go trims its own cache). `DISK_CLEAN_DRY=1` with the
daemon's environment says `WOULD` and removes nothing.

A Mac that `nova_health_mac_clean_hosts` names (mini-m5) also gets the work clean: `nova-mac-clean`, hourly and at load
from the LaunchDaemon `com.nova.mac-clean` run as the login, applies the Linux clean's work rules
(`nova_health_disk_clean_work_names`, `_containers`, `_never`, `_age_min`: an old clone unchanged for the age and held by
no process of the login, by `lsof`) to the home, judges each build in `~/Library/Developer/Xcode/DerivedData` the same way,
and runs `xcrun simctl delete unavailable`. Its log is `~/Library/Logs/nova-mac-clean.log`. The Studio and the MacBook are
not named: their homes are Glenn's own too, and a work name there may be his.

Each machine's last housekeeping run, on Linux and macOS, read only: the first line of
`nova_health_housekeeping_status` (`~/.nexus/server/housekeeping.status`, which a nexus on the machine writes after each
run, its server's own timer or a services row running `nexus-server housekeep-run`) is the machine's
`HOUSEKEEPING <machine> last run at <time> (<reason>): removed <n> (<size>), ... ended <time>` line, or
`HOUSEKEEPING <machine> none: no <file>`. Then, once on the control node, what bills with nothing using it, read only:
a `RENTED-PAST` line for each `nova-fleet rented` box past its `return_by`, a `VOLUME-UNATTACHED provider=aws
region=<r> id=<vol> size=<n>GiB created=<time>` line for each AWS volume in the `available` state in every region the
account has (a region that does not answer is a `VOLUME-UNREAD` line), and `COST past=<n> unattached=<n>`. A read that
cannot run is `?` in the COST line with its reason and remedy: the record needs `NOVA_PG_PASSWORD`, the volumes
`AWS_ACCESS_KEY_ID` and `AWS_SECRET_ACCESS_KEY` in the environment. Nothing is ended or deleted here: that is the fleet
admin's, by name. The whole fleet's housekeeping and cost in one place, changing nothing:

```
nova-secrets exec --only NOVA_PG_PASSWORD,AWS_ACCESS_KEY_ID,AWS_SECRET_ACCESS_KEY -- nova-fleet health -- --check --tags housekeeping
```

The bus, also once on the control node and read only (`roles/health/tasks/bus.yml`, tags `housekeeping` and `bus`):
`nova-bus dropped --since <nova_health_bus_dropped_window>` (2h) with the environment's `NOVA_BUS_REDIS`,
`NOVA_BUS_USER` and `NOVA_BUS_PASSWORD`, which lists the entries nova-bus hooks dropped unread (cmd/nova-bus/README.md,
"Delivery": an entry the Nexus server refuses, which once deafened its inbox for good). A `BUS-DROPPED name=<inbox>
id=<id> <bad>` line for each, re-derived to that shape, and `BUS dropped=<n> window=<w>`; without `NOVA_BUS_REDIS`, or
a read that fails, `BUS dropped=?` with the reason, and nothing fails. Any drop names a reason on the summary below,
`HEALTH FAIL <nova_health_bus_host>: bus entries dropped: <n> in the last <w> (run: nova-bus dropped)`
(`nova_health_bus_host` is the `services` group's first machine, the bus's Redis), and then fails the run with that
line as its last task (`bus_page.yml`), so health-watch pages on it while the drop is in the window. A read that ran
and failed pages the same way, `the bus was not read (run: nova-bus dropped)`: a watch that cannot see drops says so.
The window is a Go duration (`2h`, `90m`).

The fleet page's health column (`nova-config dash --health <file>`): with `nova_health_summary_host` and
`nova_health_summary_path` both set, a whole run (no `--tags` and no `--limit`, so a part of the fleet never replaces
the fleet's summary; under `--check` too) ends by writing one summary, once, to that path on that machine, 0640, by a
copy that renames a temp file into place. Nothing a machine printed is copied: each field is re-derived from what the
run registered to the grammar the dash reads, printable ASCII only, so one machine's text cannot make another
machine's line: `HEALTH <machine> DISK <machine> <part=n% ...>` (or `HEALTH <machine> ok` without a disk report),
`HEALTH FAIL <machine>: <reason>; ...` (a reason the play does not write is `another reason (read the health run)`),
`HEALTH FAIL <machine>: the run failed on it before its receipt (read the health run)`, `HOUSEKEEPING <machine>
<when (why): removed n (size), ended when>` (or `none`, or `unrecognised (read the health run)`), and
`fatal: [<machine>]: UNREACHABLE!` for one the run registered nothing of. A Mac, whose run ends after its sshd check,
is ok or fails with that reason. A run in which every machine failed ends before its post tasks and writes none, and
the page shows the old file's age.

```
nova-fleet health -- --check -e nova_health_summary_host=hetzner2 -e nova_health_summary_path=/home/nova/.local/state/nova/health-summary.txt
```

A Mac also gets the open-files watch: a Mac whose `kern.num_files` reaches `kern.maxfiles` freezes, and the boot after
keeps no trace of who held them. `/usr/local/sbin/nova-files-watch` runs every `nova_health_files_watch_interval` (10)
seconds from the LaunchDaemon `com.nova.files-watch`, as root so `lsof` counts every process's descriptors. Under
`nova_health_files_watch_max` (50,000) open files it reads one sysctl and writes nothing; at or over it, one line in
`/Library/Logs/nova-files-watch.log` (rotated by newsyslog at 1 MiB, five kept):
`<time> FILES <machine> open=<n> max=<kern.maxfiles> over=<threshold> top: <command>:<pid>=<descriptors> ...`, the
`nova_health_files_watch_top` (10) holders of the most numbered descriptors. `nova_health_files_watch: false` removes
the daemon, the script and the rotation. The receipt is `FILES-WATCH <machine> every=10s over=50000 top=10 log=...`.

```
tail /Library/Logs/nova-files-watch.log            # a Mac: who held the files
```

| Variable | Default | |
|---|---|---|
| `nova_health_journal`, `nova_health_journal_max_use` | `true`, `4G` | |
| `nova_health_panic_reboot` | `10` | seconds; `0` is off |
| `nova_reserve_slots`, `nova_reserve_dir` | `{}`, `/var/tmp/nova-reserve` | each named machine's nova-reserve capacity, e.g. `-e '{"nova_reserve_slots": {"bench-1": 12}}'` |
| `nova_health_ssh_killable`, `nova_health_ssh_unit` | `true`, `ssh` | `sshd` on Red Hat |
| `nova_health_log_maxsize`, `nova_health_log_trim`, `nova_health_log_files` | `1G`, 4 GiB, syslog and kern.log | `0` trim is off |
| `nova_health_user_memory_max_pct` | `85` | `0` is no limit |
| `nova_health_slice_priority`, `nova_health_system_slice_weight`, `nova_health_user_slice_weight` | `true`, `10000`, `1` | cross-slice priority on `bench` and `runner` hosts |
| `nova_health_disk_report`, `nova_health_disk_warn_pct`, `nova_health_disk_on_calendar` | `true`, `80`, every 6 hours | |
| `nova_health_disk_clean`, `nova_health_disk_clean_dirs`, `nova_health_disk_clean_caches` | `true`, `/tmp`, `~/.cache/go-build` | |
| `nova_health_disk_clean_age_min`, `nova_health_disk_clean_pressed_min`, `nova_health_disk_clean_on_calendar` | `2880`, `360`, hourly | minutes |
| `nova_health_tmp_age` | `true` | `/etc/tmpfiles.d/tmp.conf` (`roles/health/files/tmp.conf`) over systemd's own: `/tmp` ages out at 2 days, everyone's entries, by `systemd-tmpfiles-clean.timer`; the `x` lines never age. An entry is skipped only while a process holds a BSD `flock` on it, never for being open; `--tags tmp-age` applies it alone; `false` removes it |
| `nova_health_files_watch`, `nova_health_files_watch_interval`, `nova_health_files_watch_max`, `nova_health_files_watch_top` | `true`, `10`, `50000`, `10` | a Mac; seconds, open files, processes |
| `nova_health_housekeeping_status` | `~/.nexus/server/housekeeping.status` | the HOUSEKEEPING line's file; empty: not read |
| `nova_health_summary_host`, `nova_health_summary_path` | empty, empty | where a whole run writes its per-machine summary for `nova-config dash --health`; either empty: none is written |

**Check.** `HEALTH <machine> journal=persistent panic=10 ssh_oom=0 slice_max=<bytes> user_memlock=<bytes> | DISK <machine> root=<n>%
swap=<n>% [i40e=in-tree|out-of-tree zc=yes|no ports=<iface>=<version>,...]`: the last part only on a machine with an Intel
700-series NIC, reported and never changed. Those machines run the in-tree i40e: AF_XDP zero copy is the mode, and Intel's
out-of-tree driver compiles it out (`src/i40e.h` undefines `HAVE_AF_XDP_ZC_SUPPORT` for SUSE, Ubuntu and kernels >= 5.2;
the fork mas-bandwidth/ethernet-linux-i40e is upstream 2.30.18 unchanged). `zc=yes` means the loaded module carries the
zero-copy path (`i40e_xsk_wakeup` in `/proc/kallsyms`). **Rollback.** Remove the file of the guard (named above), then `systemctl daemon-reload` and restart the
daemon it configures (`systemd-journald`, `ssh`) or `sysctl --system`; `systemctl disable --now nova-disk-report.timer`.

### The nightly reboot, drained

On every Linux machine of the play but a WSL one (a reboot inside WSL ends the distribution, not the machine),
`nova-reboot-drained.timer` runs `/usr/local/sbin/nova-reboot-drained` (`roles/health/files/nova-reboot-drained`)
once a night at the machine's own minute in `nova_health_reboot_timezone` (`America/New_York`, the timer's
`OnCalendar` and the script's `TZ` alike): `nova_health_reboot_start_hour` (2) plus its place in the sorted inventory
times the window split into `nova_health_reboot_slots` (32) slots, so no two of up to 32 machines start together and
`-l` never moves a machine's minute. It does nothing unless `/var/run/reboot-required` exists (unattended-upgrades
writes it) and the hour is in [`nova_health_reboot_start_hour`, `nova_health_reboot_end_hour`). Then it waits, stopping
nothing, for a moment when no `github-runner-*.service` runs a job (no `Runner.Worker` in its cgroup), no file is in
`/run/nova-netwatch/hold.d` or `/run/nova-reboot/hold.d`, and no process matches a line of
`/etc/nova/reboot-busy-patterns` (`nova_health_reboot_busy_patterns`: nova-reserve runs), checking every 30 s. At that
moment it stops every runner unit and reboots; the units start again at boot. Still busy when the window ends, it has
stopped nothing and waits for the next night: a long job costs the night's reboot, never the machine's other runners.
Each run writes one journal line (`journalctl -t nova-reboot`): `REBOOT none-required`, `outside-window`, `rebooting
stopped=<units>`, `gave-up busy=<what>` or `gave-up stop-failed=<unit> restarted=<units>`. A unit stopped in the second
after a job ends can lose the job GitHub has just dispatched to it (the play's own restarts take labels off first; this
one has no GitHub token at night). The play's line: `REBOOT-NIGHTLY <machine> at=<hh:mm> window=2-6 tz=<zone>
set|as declared|WOULD-SET required=<yes|no>`, or `off` (`nova_health_reboot: false`, WSL).

## netwatch

A Linux machine that loses its network or the tailnet gets itself back, with no person and no power cycle; one that
hangs is reset by its hardware watchdog. A darwin machine is skipped.

Every `nova_netwatch_tick_seconds` (30) the timer `nova-netwatch@<interface>.timer` runs one tick of
`/usr/local/sbin/nova-netwatch <interface>`, for each of `nova_netwatch_interfaces` (default: the interface of the
default IPv4 route); an instance on any other interface is stopped and disabled. A tick is a miss when either
signal fails:

- the LAN: the default gateway does not answer one ping and the interface received no packet since the last tick (a
  router outage, where packets still arrive, is no miss);
- the tailnet, read on `nova_netwatch_tailnet_interface` (default: the default route's) while the LAN works. It is
  **local** when tailscale does not answer its status or is in a state other than `Running`, or the rest of the
  tailnet sees the machine offline and no peer answers `tailscale ping` (up to `nova_netwatch_tailnet_tries` of
  `nova_netwatch_tailnet_peers`, else of the peers the status lists online), while the coordination server
  (`nova_netwatch_control_url`, else the ControlURL of `tailscale debug prefs`) answers an HTTPS request over the plain
  internet. It is **remote** when the coordination server does not answer, the machine needs a new login
  (`NeedsLogin`, `NeedsMachineAuth`), only its own node shows offline while peers answer, or no peer answers while its
  own node shows online (a relay outage, or the peers down: a fault every machine would see at once). `Stopped` (a
  `tailscale down` by hand) and a tailnet with no peer online are no miss.

After `nova_netwatch_threshold` misses in a row the tick climbs, waiting `nova_netwatch_backoff` times the rung's
number of ticks after each rung:

| Rung | Action | When |
|---|---|---|
| 1 | `systemctl restart tailscaled` (on the tailnet's interface; elsewhere nothing) | any miss |
| 2 | `ethtool -r <interface>` | the LAN misses |
| 3 | `ip link set <interface> down`, then up | the LAN misses |
| 4 | the interface's driver unloaded and loaded again (`modprobe -r`, `modprobe`) | the LAN misses |
| 5 | `systemctl reboot` | after rung 4 for a LAN miss, after rung 1 for a local tailnet miss |

A tailnet miss with the LAN working never touches the card. A remote one never reboots: after rung 1 it raises the
alert and does nothing more, so an outage of the coordination server does not reboot every machine at once; if the
server comes back and the peers still do not answer, the miss is local and the machine reboots. Rungs 2 to 4 have no
busy guard, because they run only while the LAN is down, when a job on the machine has lost its network anyway. The
reboot never runs while a protected job runs: a process matching one of `nova_netwatch_busy_patterns` (by default,
on a runner a GitHub Actions job, `Runner.Worker`; on a bench a held reservation, `nova-reserve ... run`), or any
file in `/run/nova-netwatch/hold.d` (`touch /run/nova-netwatch/hold.d/<name>` to hold it, remove the file to
release it).

The reboot budget is `nova_netwatch_max_reboots` reboots in `nova_netwatch_window` seconds and the same number in one
outage. When the next reboot would pass either, the watch raises the alert and halts: no rung and no reboot until a
healthy tick, or until a person removes the alert file, which starts the outage over. A fault that never clears
costs at most the budget, however long it lasts.

The alert, `/var/lib/nova-netwatch/ALERT.<interface>` (its first word the kind: `halt`, `busy` or `remote`) and a
journal line at priority crit, is raised by the budget, by `nova_netwatch_busy_wait_limit` deferrals (the deferral
goes on) and by a remote tailnet miss; a healthy tick clears it and logs `RECOVERED`. A state file that is not
numbers (a cut-short write, an older format) is reset with a `STATE reset` line.

The hang guard: `kernel.softlockup_panic` and `kernel.hung_task_panic` (`/etc/sysctl.d/91-nova-lockup.conf`, off by
default), and, when `/dev/watchdog0` exists, systemd driving the hardware watchdog
(`/etc/systemd/system.conf.d/90-nova-watchdog.conf`), its driver loaded at boot by `nova-watchdog-module.service`
when `nova_netwatch_watchdog_module` names one. `kernel.panic` and `kernel.panic_on_oops` are the health play's; this
play reports them and sets neither.

The model is `cmd/nova-fleet/tla/NetWatch.tla`, and `NetWatchTrace.tla` checks the ticks the script takes in its
tests against it.

```
nova-fleet netwatch --check --diff -- -l bench-1
nova-fleet netwatch -- -l bench-1
journalctl -t nova-netwatch --since -1d           # the ladder's lines
```

| Variable | Default | |
|---|---|---|
| `nova_netwatch_interfaces` | `[]` | empty is the default route's interface |
| `nova_netwatch_tailnet_interface`, `nova_netwatch_tailnet_peers`, `nova_netwatch_tailnet_tries` | `""`, `[]`, `3` | |
| `nova_netwatch_control_url` | `""` | empty is the ControlURL tailscale names |
| `nova_netwatch_tick_seconds`, `nova_netwatch_threshold`, `nova_netwatch_backoff` | `30`, `4`, `2` | |
| `nova_netwatch_busy_patterns` | by group, from `nova_netwatch_busy_patterns_by_group` | pgrep -f extended regular expressions |
| `nova_netwatch_busy_backoff`, `nova_netwatch_busy_wait_limit` | `4`, `10` | |
| `nova_netwatch_max_reboots`, `nova_netwatch_window` | `2`, `21600` | |
| `nova_netwatch_dry` | `false` | `true` logs each action (`DRY`) instead of taking it |
| `nova_netwatch_watchdog_module`, `nova_netwatch_runtime_watchdog` | `""`, `2min` | `sp5100_tco` on AMD mini PCs |
| `nova_netwatch_softlockup_panic`, `nova_netwatch_hung_task_panic` | `0`, `0` | |

**Check.** `NETWATCH <machine> <interface> timer=active state=<misses rung wait busywaits lastrx> alert=no
tailnet=<interface> dry=False watchdog=<interval> device=yes panic=<n> oops=<n> softlockup=0 hungtask=0`, then
` stopped=<interfaces>` when it stopped other instances.
**Rollback.** `systemctl disable --now nova-netwatch@<interface>.timer`, remove `nova-netwatch@.service`,
`nova-netwatch@.timer` and `nova-watchdog-module.service` from `/etc/systemd/system`,
`/etc/systemd/system.conf.d/90-nova-watchdog.conf` (then `systemctl daemon-reexec`) and
`/etc/sysctl.d/91-nova-lockup.conf`.

## security-check

An hourly, read-only check of each Linux machine's ssh keys, sshd, logins, public listeners and firewall, which fails
by name: no person has to remember to look. The play installs `/usr/local/sbin/nova-security-check`, its expected
values `/etc/nova-security/expected.conf` (from `nova_security_check_expect`) and `nova-security-check.timer`
(`OnCalendar=hourly`, `RandomizedDelaySec` `nova_security_check_delay`, `Persistent`), runs the check once through
`nova-security-check.service` and prints

```
SECURITY-CHECK <machine> status=<green|red> findings=<n> at=<time> push=<on|unchanged|removed>
```

A red machine then fails the play with each finding, and so does a run whose unit exited non-zero (`SECURITY-CHECK RED host=<machine>: <check>: <detail> | ...`).
A machine that is not Linux prints `SECURITY-CHECK SKIPPED`. The check changes nothing on the machine but
`/var/lib/nova-security/status.json`, and the play writes only its own files: it never touches an authorized_keys
file, an sshd config, a login or a firewall rule. Each finding is red:

| Check | Red when |
|---|---|
| `keys` | a line of an authorized_keys file has a key type not in `nova_security_check_pq_types` (default: the post-quantum types `sshd` adds, in both spellings), or no type the check can read; or the file is a symlink, FIFO or anything but a regular file (never opened, so a planted FIFO cannot hang the check). The files: each passwd login's `~/.ssh/authorized_keys` and `authorized_keys2`, the main sshd's `AuthorizedKeysFile` as it applies to that login (its Match blocks included; a login with no home keeps its absolute, non-`%h` paths), and `nova_security_check_key_files`. A finding names the file, line, type and comment, never the key. |
| `sshd` | no unit of `nova_security_check_main_sshd` is active (or its `.socket`); its ExecStart binary or `-f` config is missing; `sshd -t` fails; `sshd -T -C user=<login>,host=<machine>,addr=127.0.0.1` sets an `AuthorizedKeysCommand` for any login; or root's does not list each of `nova_security_check_sshd_accepts` in `pubkeyacceptedalgorithms`, so a client offering that type cannot log in; or a Match block, in the config or a file it Includes (or an Include inside a Match), sets `AuthorizedKeysFile`, `AuthorizedKeysCommand`, `PubkeyAcceptedAlgorithms`, `AuthorizedPrincipalsFile`, `AuthorizedPrincipalsCommand` or `TrustedUserCAKeys`, since `-C` sees one arrival only |
| `recovery` | no unit of `nova_security_check_recovery_units` is active, nothing listens on tcp `nova_security_check_recovery_port`, a connection to it gets no `SSH-2.0-` banner, a host key its `sshd -T` names is missing, or the recovery sshd fails `-t -f`: `nova_security_check_recovery_test` (`<binary> <config>`, default recovery-sshd's build and config), or, set empty, the ExecStart of the active unit's service (`<name>@.service` for a socket, whose port systemd holds even when the sshd behind it is broken). An entry may set its own `recovery_units` (`[]` for a machine without a recovery sshd), `recovery_test` and `recovery_port` (a WSL machine's, from `nova_recovery_ports`). |
| `logins` | a login with uid at least `nova_security_check_min_uid` (65534 aside) and a shell is not in the entry's `logins`; a login other than root has uid 0; `/etc/sudoers` does not have the entry's `sudoers_main` SHA-256; a file of `/etc/sudoers.d` (README aside) is not in the entry's `sudoers` or not its SHA-256 there; a member of the group `sudo`, `admin` or `wheel` is not in the entry's `sudo_members` (`<group>:<login>`) |
| `public` | a tcp or udp socket listens on an address that is not loopback (127/8, ::1, or any address on the `lo` interface, such as WSL's DNS tunnel 10.255.255.254), link-local or the tailnet's (100.64.0.0/10, fd7a:115c:a1e0::/48, or bound to tailscale0) and its `<port>/<proto>` is not in the entry's `public`, nor a daemon of the entry's `public_procs` (`{name: <process>/<proto>, exe: <path>}`, for a daemon whose ports are random, such as tailscaled's udp): every pid behind the socket must run that executable (`/proc/<pid>/exe`), owned by root and writable by no one else, as root, since a process name alone can be set by anyone. An entry with `public_judged_by: <machine>` (a WSL guest distro) reads no listener: the WSL2 distros of one Windows run in one VM with one socket table, so each sees the other's sockets without their processes, and `<machine>`'s check judges every socket of both |
| `firewall` | the entry's `firewall` is `ufw` and ufw is inactive or does not deny incoming by default, `nft` and no input chain has policy drop, or `wsl` (a WSL distro whose tailnet node is Windows's) and the table `inet nova_wsl_input` of `tailscale.yml` (firewall-wsl.yml) is not loaded or has no input chain with policy drop (`none` checks nothing) |
| `windows` | (an entry with `windows:`, a WSL distro with interop) Windows, read through interop's PowerShell (`nova_security_check_windows_powershell`, one `-EncodedCommand` script that only reads): a firewall profile (Domain, Private, Public) is off or does not block inbound by default; the Hyper-V firewall of WSL's VM creator (`nova_security_check_windows_vmcreator`) is off or does not block inbound; its rule `nova-wsl-tailnet` is missing, not an enabled allow, or admits other ranges than `nova_security_check_tailnet_cidrs`; the enabled inbound allow rules of the Hyper-V firewall (what may reach WSL) differ from `windows.hyperv_allow_count` and `windows.hyperv_allow_sha256` (the SHA-256 of their sorted `name\|protocol\|localports\|remoteaddresses\|vmcreator` lines, joined by newlines); Windows OpenSSH's `sshd` is not stopped and disabled; or PowerShell gives no complete answer. A `C:\ProgramData\ssh\administrators_authorized_keys` file is a `keys` finding (Win32-OpenSSH takes no post-quantum key). A guest distro with interop off has none of this: its host distro's entry reads the one Windows |
| `config` | the expected values are missing or hold an unknown line |
| `push` | a push to Gatus (below) failed: the run is red, so the status file never says green for a run Gatus did not hear |

Each machine needs an entry in `nova_security_check_expect`, given in a vars file; a machine without one stops the
play by name:

```yaml
nova_security_check_expect:
  bench-1:
    logins: [alice]
    sudoers: { 90-alice: <sha256 of the file> }
    sudoers_main: <sha256 of /etc/sudoers>
    sudo_members: ["sudo:alice"]
    public: [41641/udp, 68/udp, 22/tcp]
    firewall: ufw
  wsl-1:              # a WSL distro whose tailnet node is Windows's (interop on)
    ...
    public: [22/tcp, 2022/tcp]   # its own sshd and its guest's (one socket table)
    firewall: wsl
    windows: { hyperv_allow_count: 117, hyperv_allow_sha256: <sha256> }
    recovery_port: 2023
  wsl-1-ci:           # its guest distro (interop off)
    ...
    public_judged_by: wsl-1
    firewall: none
    recovery_port: 2024
```

With `nova_security_check_push_url` (a Gatus base URL) each run also posts its result to the Gatus external endpoint
`nova_security_check_push_endpoint` (default `security_<machine>`): `success=true`, or `success=false` with the count
and first findings. Give the endpoint a heartbeat of about two runs, so a machine that stops checking reads red too. Each
machine gets its own token, `sha256("<key>:<machine>")` from the control node's `nova_security_check_push_key_env`
(default `NOVA_SECURITY_CHECK_PUSH_KEY`), in `/etc/nova-security/push.header` (root 0600, handed to curl as a header
file, so it is on no command line); the Gatus side derives the same, and one machine cannot push for another. A
failed push is a `push` finding. A run with no `nova_security_check_push_url` (empty, or not given) leaves a machine's
`push.conf` and `push.header` as they are (`push=unchanged`), so a run that cannot hand over the key does not stop that
machine's pushes; `-e nova_security_check_push_remove=true` with no URL removes both (`push=removed`).

```
nova-fleet security-check --check -- -e @<vars file> -l bench-1
nova-secrets exec --only NOVA_SECURITY_CHECK_PUSH_KEY -- nova-fleet security-check -- -e @<vars file>
```

On a machine, `systemctl start nova-security-check.service` runs the check now (the unit fails when the machine is
red) and `cat /var/lib/nova-security/status.json` reads the last result:
`{"host":...,"checked_at":...,"epoch":...,"status":"green|red","findings":[{"check":...,"detail":...}]}`.

## audit

What a Linux bench or runner needs for the fleet's CI work is one file, `runner-requirements.tsv`, one requirement per
line: its name, the architectures it applies to (`any`, `amd64`, `arm64`, with `not-wsl` to leave out WSL machines and
`vm-tier` to leave out a machine whose `nova_runner_vm_kernel` is false),
the play that installs it (`runner-packages`, `sdk-toolchain`, `github-runners`, `base` for the Ubuntu image itself, or
`none` where no play installs it yet),
and a bash command that exits 0 when it is met. The pins in it, versions and sha256, are the ones the CI work checks
for itself. A new requirement is a new line.

The `audit` play checks every line on each Linux machine of the `bench` and `runner` groups, as the login CI jobs run as
(`github_runner_user` where that login exists, else the fleet login), with the PATH a runner's jobs start with and that
login's home (the PATH of the machine record's `nova_runner_env`, or the login's tools directory before the system's),
each check bounded to 120 seconds. It only reads, under `--check` or not. Per machine:

```
FLEET-AUDIT MISSING host=<machine> item=<name> install=<play> check=<command>
FLEET-AUDIT NOT-APPLICABLE host=<machine> item=<name> arch=<arch> declared=<arch list>
FLEET-AUDIT host=<machine> login=<login> arch=<arch> ok=<n> missing=<n> not-applicable=<n>
```

Beside the file, the audit reads the locked-memory limit an io_uring step gets three ways, as the fleet login over
its own ssh session: that session's (`ulimit -l`, soft and hard), that of a command `nova-reserve run` starts (in a
directory of its own, so it takes and waits for none of the machine's slots), and the runners' (each loaded
`github-runner-*` unit's `LimitMEMLOCK`, each running `Runner.Listener`'s `/proc/<pid>/limits`). Where they differ
or one is below `nova_login_memlock`:

```
FLEET-AUDIT MISSING host=<machine> item=memlock ssh=<soft>/<hard> reserve=<soft>/<hard> runner=<values|none> need=<soft>/<hard> install=<plays>
```

(bytes, or `unlimited`; `health` fixes the session's, `tools` a missing nova-reserve, `github-runners` a runner's). Under
`join` it is left out, as `health` and `tools` come after it in `up`; `-e nova_audit_memlock=false`
leaves it out.

Then the first steps of a CI job, once for each login an active `github-runner-*` unit runs as, with the environment
a job of that runner starts from: its main process's (`/proc/<MainPID>/environ`, read as that login) with the runner's
`.env` on top, in the unit's own mount namespace when it has one (a sandboxed runner's binds and write set: its
`TMPDIR` is a bind of the runner's job temp over a mount point of root's; joined with `sudo -n nsenter`, then `setpriv`
to the login). In a throwaway directory under its `TMPDIR`, removed after: rustup's toolchain install as
the write it needs (a temporary file in `rustup show home`'s `tmp`, the directories it writes writable), a `go build`
of an empty module, a CMake configure and build through `ccache` where it is on PATH, and every cache directory the
environment names (`CCACHE_DIR`, `CARGO_HOME` or `~/.cargo`, `GOCACHE`, `NUGET_PACKAGES`, `HEX_HOME`, `MIX_HOME`,
`OPAMROOT` and the like) writable. Each step is bounded to 180 seconds. A step that fails, a unit with no `User=`, an
environment that cannot be read and a probe that never answers (`job-run`):

```
FLEET-AUDIT MISSING host=<machine> item=job-<step> unit:<unit> login:<login> install=<plays> error=<its last lines>
```

A machine with no active runner unit runs no CI job: `FLEET-AUDIT NOT-APPLICABLE host=<machine> item=job reason=no
active github-runner unit`. `-e nova_audit_job=false` leaves the job out.

On a WSL machine (skipped during `join`, before `windows-runners` has run; `-e nova_audit_wsl=false` leaves it out), the
audit also checks the Windows side's unattended reliability over a bounded read-only PowerShell probe:
`wsl-keepalive`, `wsl-watchdog`, `wsl-sleep`, `wsl-crash`, `wsl-tailscale-unattended` and `wsl-winssh`. Any gap prints
`FLEET-AUDIT MISSING` with `install=windows-runners` and fails with `run: nova-fleet windows-runners -- -l <machine>`.

A machine with anything missing fails: `FLEET-AUDIT FAILED host=<machine> missing=<names>`. The fix is the play
the line names, run on that machine. A machine that is not Linux prints `FLEET-AUDIT SKIPPED`. `-e
nova_audit_requirements=<file>` checks another file of the same form.

```
nova-fleet audit -- -l bench
```

## runner-packages

The packages a CI runner's tests need, on each machine of the `bench` and `runner` groups (a bench runs the same gates), from `nova_runner_packages`
(`group_vars/all.yml`): a list per OS, Homebrew formulae on `darwin` (as the login; brew refuses root) and apt
packages on `debian`. The default is the toolchain of a fleet whose repositories build C, C++, Go, .NET, Java, OCaml
and Python and test them: on macOS `postgresql@18` (the functional tier), `cmake`, `libsodium`, `pkgconf` and `ccache` (the compiler cache); on
Debian and Ubuntu the compilers, assemblers and build systems (`build-essential`, `clang-18`, `lld`, `cmake`,
`ninja-build`, `ccache`, `nasm`), the libraries the tests link (libsodium, libbpf, libxdp, liburing, libcurl, MPFR,
zlib, OpenGL), a Linux desktop window's build (Wayland, xkbcommon, libdecor and fontconfig's headers, and
`fonts-dejavu-core` for its headless screenshots' text), headless Vulkan for a render build's offscreen tests (`libvulkan1`, the
loader, and `mesa-vulkan-drivers`, Lavapipe's CPU device), the runtimes (`golang-go`, `dotnet-sdk-10.0`, Mono, a Java runtime, `opam`, Python's pip and venv),
the analysers and provers (`cppcheck`, `valgrind`, `cbmc`, `cadical`, `z3`, `gappa`, `sollya`), the store clients
(`postgresql-client-18`, `redis-tools`, `redis-server`, `sqlite3`), containers, VMs and emulation (`podman`, `bubblewrap`, `virtme-ng`,
`qemu-system-x86`, `qemu-user`, `qemu-system-s390x` with the s390x cross compilers, and the s390x libraries a
big-endian build links, `libsodium-dev:s390x`, `libbpf-dev:s390x`, `libxdp-dev:s390x` and `libstdc++6:s390x`, from the
foreign architecture `s390x`), `bats`, `tcpdump`, GNU `time`, the archivers, the base tools CI steps call (`curl`, `git`,
`gnupg`, `iproute2`, `openssh-client`, `python3`) and `cloud-image-utils`; the list in `group_vars/all.yml` is
grouped that way. Every name resolves on Ubuntu 26.04; a Debian release or an older Ubuntu lacks some of the versioned
ones (`clang-18`, `postgresql-client-18`, `dotnet-sdk-10.0`), and there apt fails the task naming the package, and the
fix is your own list, below, without it. Debian has no Ubuntu ports archive, so there the play refuses the foreign
architecture; the fix is your own list without the `:s390x` names, run with the architecture turned off. A package already
installed is adopted as it is: never reinstalled, upgraded or auto-updated, so a run over it reports `changed=0`.
Only packages: no server is started, no `brew services`, no unit; the tests run their own `initdb` and `pg_ctl` (with
`LC_ALL=C`). CI never installs: the macOS functional job refuses when `initdb` is missing and names this play.

```
nova-fleet runner-packages --check -- -l bench      # WOULD-INSTALL apt-get install <name> (brew install --formula <name>), per missing one
nova-fleet runner-packages -- -l bench
```

A list given with `-e` replaces the default whole, not merged, so another list starts from a copy: a JSON value, or a
vars file after `-e @`, read from the directory you run in (the plays are elsewhere, so a file of yours never shadows
one). A list without the `:s390x` packages goes with the architecture off, `-e '{"nova_runner_foreign_architectures": []}'`.

| Variable | Default | |
|---|---|---|
| `nova_runner_packages` | `darwin`: `postgresql@18`, `cmake`, `libsodium`, `pkgconf`, `ccache`, `gh`, `git` (Homebrew's git, ahead of the Xcode shim on a runner's PATH); `debian`: the toolchain above (`group_vars/all.yml`) | another OS with a non-empty list is refused |
| `nova_runner_windows_ccache`, `nova_runner_windows_ccache_dir` | `4.14.3` and its zip's sha256; `C:\ProgramData\nova\ccache` | **Windows ccache.** On a WSL machine whose record names `windows_runners` or `windows_admin_runners`, ccache's own Windows release, checked and unpacked on the WSL side, then copied through `/mnt/c` into that directory, sealed before and after (owned by `Administrators`, nothing inherited, read and run for Authenticated Users and Users, so no job can change what every job runs; an admin runner's install refuses it otherwise), as `ccache.exe` and `msvc\cl.exe` (the same binary under the compiler's name: MSBuild runs it in place of cl.exe when a build sets `CLToolExe=cl.exe;CLToolPath=<dir>\msvc` in `CMAKE_VS_GLOBALS`, since the Visual Studio generator honours no compiler launcher; ccache then runs the real cl.exe from the PATH MSBuild sets). The version in `VERSION` beside it. Every run compares the directory with the release (the zip kept on the WSL side): anything else in it, a binary that differs or a link, and the directory is removed and made again, sealed in the one call that creates it (`files/ccache-dir.ps1`, which refuses `CCACHE-DIR-PLANTED` a folder a job made in the gap), so a file or a handle a job put there while it was open is never sealed in; one still there after the seal fails the run. An empty version skips it |
| `nova_runner_foreign_architectures` | `[s390x]` | Ubuntu: dpkg architectures the debian list may name packages of, as `<name>:<arch>` |
| `nova_runner_ports_uri` | `http://ports.ubuntu.com/ubuntu-ports/` | the archive a foreign architecture comes from |
| `nova_runner_vm_kernel` | `true` | Debian/Ubuntu (not WSL): keep each kernel image readable by the login, for a VM of the host's own kernel; a runner login of its own gets root's copies in `/opt/nova/vm-kernels` (its `~/vm-kernels`, a kernel hook for each new image) from `github-runners`, which fails with `VM-TIER-MISSING` naming what the tier lacks (vng, qemu, a writable `/dev/kvm`, the image, the modules) |
| `nova_runner_vm_kernel_dir` | `<home>/vm-kernels` | where the copies go, as `vmlinuz-<version>` |
| `nova_runner_gpu_hosts` | `[]` | Debian/Ubuntu: the hosts whose login (the fleet login) joins `render`, the group the GPU's render node `/dev/dri/renderD*` is open to, so Vulkan finds the GPU and not only lavapipe; a named host with no `render` group is refused |
| `nova_xcode_platforms` | `[iOS]` | macOS, read by the `sdk-toolchain` play: the Xcode simulator platforms whose general runtime is downloaded by `xcodebuild -downloadPlatform <name>` at background priority, when `xcrun simctl list runtimes` names none (Xcode's own runtime of a beta device family, such as `iOS-27-2-iPhone19-4`, has no iPhone or iPad Pro devices); `WOULD-INSTALL xcodebuild -downloadPlatform <name>` under `--check`; a Mac without Xcode is named and skipped; an empty list skips it |
| `nova_runner_packages_absent` | `{debian: [ansible, ansible-core, prometheus-node-exporter, prometheus-node-exporter-collectors, elixir, erlang-nox, erlang-base]}` | per OS as `nova_runner_packages`: packages removed where dpkg has them (`apt remove`: no purge, no autoremove, but apt takes what depends on a named one with it; `WOULD-REMOVE` under `--check`), for one that came on outside the list and must not stay. A runner's own `ansible-playbook` makes its functional tier run the play tests that skip on every other runner; node-exporter (`*:9100`, scraped by nothing) and the distro's Erlang, whose socket-activated epmd listens on `*:4369` (the runners' Erlang and Elixir are `sdk-toolchain`'s), are public listeners the security check refuses |
| `nova_runner_tla_jar`, `nova_runner_tla_jar_sha256` | `/opt/tla/tla2tools.jar`; the sha256 of TLA+ tools v1.7.4 (the one `tests/tla/tla2tools.sha256` pins) | Debian/Ubuntu: **TLC's jar**, below; an empty sha256 skips it |
| `nova_runner_tla_jar_url` | the TLA+ v1.7.4 release's `tla2tools.jar` | where a missing jar is downloaded from |
| `nova_runner_msan_libcxx_prefix`, `nova_runner_msan_libcxx_sha256` | `/opt/msan-libcxx-`; the llvm-project source sha256 of clang 18.1.3 and 21.1.8 | Debian/Ubuntu x86_64: **The MemorySanitizer libc++**, below; an empty map skips it |

Both switches apply on Debian and Ubuntu only; another OS skips them. The play reaches every bench as well as every runner: a WSL2 machine (`/proc/sys/fs/binfmt_misc/WSLInterop`, or a WSL kernel: a guest distro with interop off) has no `/boot/vmlinuz-<version>` and no `kvm` group, so the VM tier is skipped there.

**Foreign architectures.** A cross build that links a library of another architecture (`libsodium-dev:s390x`) needs
dpkg multiarch. For each architecture the list names, the play runs `dpkg --add-architecture` where
`dpkg --print-foreign-architectures` lacks it, writes `/etc/apt/sources.list.d/ubuntu-ports-<arch>.sources` (deb822,
`Architectures: <arch>`, the release's suites with `-updates` and `-security`, signed by the Ubuntu archive key), and
restricts the native sources in `/etc/apt/sources.list.d/ubuntu.sources` to the native architecture by adding
`Architectures: <native>` to each, so the main archive is never asked for the foreign architecture nor the ports archive
for the native one. It edits that file only when none of its sources has an `Architectures` line, and refuses when
some do and some do not. It never edits `/etc/apt/sources.list` (the one-line form, which Ubuntu 22.04 uses): a `deb`
line there with no `[arch=...]` is refused, naming the line; restrict it by hand (`deb [arch=amd64] http://...`) and run
again. Other files in `sources.list.d` are left as they are. apt reads its sources again after any of these changes. The
presence check matches `<name>:<arch>` as package_facts names a foreign architecture's package, so an installed one is
adopted like any other. `--check` prints `WOULD-ADD-ARCHITECTURE dpkg --add-architecture <arch>` and diffs the sources.

**The VM tier's kernel.** A CI job that boots a VM of the host's own kernel (virtme-ng: `vng --run
<dir>/vmlinuz-$(uname -r)`) needs that kernel's image readable by the runner's login, and Ubuntu installs
`/boot/vmlinuz-<version>` readable by root only. With `nova_runner_vm_kernel: true` the play writes the kernel hook
`/etc/kernel/postinst.d/zz-nova-vm-kernel`, which copies every kernel image the host installs from then on into
`nova_runner_vm_kernel_dir` (owned by the login, mode 0600), so an upgrade brings its copy with it; copies the running
kernel's image there now; and adds the login to `kvm`, the group `/dev/kvm` is open to. A host whose running kernel has
no image in `/boot`, or that has no `kvm` group, is refused with the package to add. The VM tools themselves are entries
of the debian list (`virtme-ng`, `qemu-system-x86`). Joining `kvm` reaches a runner already running only when it
restarts. Copies of kernels later removed stay until deleted.

**The login's bwrap.** Ubuntu 24.04 and later restrict unprivileged user namespaces with AppArmor
(`kernel.apparmor_restrict_unprivileged_userns = 1`), so `bwrap --unshare-net` (the sandbox tests' network wall) fails
`loopback: Failed RTM_NEWADDR: Operation not permitted` unless a profile lets `/usr/bin/bwrap` make one. Ubuntu's
apparmor package loads `bwrap-userns-restrict` (the profiles `bwrap` and `unpriv_bwrap`) itself from 25.04; 24.04 ships
it only as an extra of `apparmor-profiles`. Where the sysctl is 1, `/usr/bin/bwrap` is there and
`/sys/kernel/security/apparmor/profiles` has no `bwrap` profile, the play installs `apparmor-profiles`, copies
`/usr/share/apparmor/extra-profiles/bwrap-userns-restrict` into `/etc/apparmor.d`, loads it with `apparmor_parser -r`
and checks that `bwrap` and `unpriv_bwrap` are loaded. Wherever the sysctl is 1, it then runs
`bwrap --unshare-net --ro-bind / / true` as the login and fails `BWRAP-USERNS FAIL` when that does not exit 0. It
never changes the sysctl: the restriction stays for every other program, and `unpriv_bwrap` confines what bwrap runs.
Each machine gets `BWRAP-USERNS host=<machine> restrict=<0|1|none> bwrap=<present|absent> profile=<loaded|none>
loaded=<yes|would|no> runs=<yes|no|unchecked>`; `--check` prints `WOULD-LOAD-PROFILE` where it would load one.
Rollback: `sudo apparmor_parser -R /etc/apparmor.d/bwrap-userns-restrict`, then `sudo rm` it.

**TLC's jar.** A model check runs `java -cp <jar> tlc2.TLC` with the Java runtime of the debian list and the jar at
`nova_runner_tla_jar`. A jar there whose sha256 is the pin is left as it is. One that differs is refused, and nothing is
written: `TLA-JAR-MISMATCH host=<machine> path=<jar> want=<sha256> got=<sha256>`; remove it and run again. A missing jar
is downloaded from `nova_runner_tla_jar_url`, and a download whose sha256 is not the pin is refused before it lands:
the directory root's, 0755, the jar root's, 0644, so the fleet login and a runner login of its own both read it.
`--check` prints `TLA-JAR WOULD-DOWNLOAD`; each machine gets `TLA-JAR host=<machine> present|downloaded <jar> sha256=<pin>`.

**The MemorySanitizer libc++.** A MSan build links a libc++ and libc++abi built with
`LLVM_USE_SANITIZER=MemoryWithOrigins`, at the release of the clang that compiles it (the headers and the compiler move
together), from `<nova_runner_msan_libcxx_prefix><clang version>`. On x86_64 the play asks the system PATH's
`clang++ -dumpversion`; a prefix holding `lib/libc++.so` and `include/c++/v1/__config_site` is left as it is. Otherwise it
downloads that release's `llvm-project-<version>.src.tar.xz`, refused unless its sha256 is the pin, configures the
runtimes with Ninja, builds them as the login under `nova-reserve run` (one slot's share of the machine's CPUs; on a
machine joining, which has no nova tools yet and runs nothing else, half the CPUs at nice 10), installs
them as root and removes the build directory. A clang with no pin is refused: `MSAN-LIBCXX-NO-PIN host=<machine>
clang=<version>`. Each machine builds its own because the library must match its own compiler; on a 48-core bench a
slot's share builds it in about ten minutes. `--check` prints `MSAN-LIBCXX WOULD-BUILD`; each machine gets
`MSAN-LIBCXX host=<machine> clang=<version> present|built <prefix>`.

**Check.** `RUNNER-PACKAGES host=<machine> wanted=<n> present=<n> installed=<n>`, one line per machine.
**Rollback.** The play never removes a package: one taken out of the list stays installed until a play removes it. Nor
does it remove a foreign architecture, a ports source, the `Architectures` lines, the kernel hook, the copies, TLC's jar or the MemorySanitizer libc++.

## sdk-toolchain

The language toolchains a bench's gates and a runner's CI jobs build and test with, in the login's own SDK directory
(`nova_sdk_dir`, `~/sdk`), on each machine of the `bench` and `runner` groups. Every version is pinned in
`roles/sdk-toolchain/defaults/main.yml`; an archive is checked against the publisher's own digest before it is unpacked. Each tool goes into
`~/sdk/<tool>-<version>`, its commands are linked into `~/sdk/bin`, and `~/sdk/env.sh` puts `~/sdk/bin` first on PATH
(on Linux, `~/.bashrc` sources it on its first line, before an early return for a non-interactive shell) and sets
`JAVA_HOME` to the pinned JDK's home (`~/sdk/jdk-<version>`, on a Mac its `Contents/Home`, the path a machine record's
`runner_env` gives a runner), replacing one set before it; `~/sdk/java-home.sh`, written on Linux and macOS alike,
exports that `JAVA_HOME` alone. On a Mac the pinned JDK's bundle is also linked as `~/Library/Java/JavaVirtualMachines/nova-sdk-jdk.jdk`, where
`/usr/libexec/java_home -v 21` finds it. It is the one
PATH: on Linux the play removes the hand Go that came before it (the "fleet Go" block in `~/.bashrc`, and `~/go/bin/go`
and `gofmt` linked to an SDK Go, unless `~/.local/bin/go` points at the link) and the hand `~/sdk/bin/gh` link to
gh 2.102.0. The play runs
as the login and never as root; run `runner-packages` first, which brings the compilers, `cmake`, `opam` and LLVM 18
that the source builds need. The play follows every symlink in `nova_sdk_dir` first and works on the real directory,
so `env.sh` and every link in `~/sdk/bin` name real paths: a sandbox that grants the SDK by its real path cannot
traverse a symlink outside its grants.

```
nova-fleet sdk-toolchain --check --diff -- -l bench      # SDK-TOOLCHAIN WOULD-INSTALL tool=<name> version=<v>, per missing one
nova-fleet sdk-toolchain -- -l bench
```

On x86_64 Linux and WSL: Go, Node, Dart, Erlang/OTP, Elixir, a Temurin JDK, .NET 10 with the .NET 8 SDK and runtime in
the same directory, golangci-lint, staticcheck, nilaway, wasmtime (the wasm32-wasip1 runner), modernize (gopls v0.23.0's analyzer, prebuilt so a gate runs it offline), ESBMC, SpotBugs with find-sec-bugs, Deno, Jazzer,
google-java-format, TypeScript, ESLint, sbcl, Lua, luacheck, StyLua, Luau, moo (built from its tag, the commit it was
built from in `~/sdk/moo-v<version>/PIN` and, beside the analyzer, `bin/PIN`; and the same tag built with
`MOO_OVERFLOW_ERRORS=ON`, the CLI only, as `~/sdk/moo-v<version>-checked`, linked as `moo-checked` and named by `MOO_CHECKED`), Goose, Lobster, Squirrel (and a second Squirrel built as sq64 with
`SQUSEDOUBLE`, not on PATH, named by `SQ`), CPython 3.11 and 3.15 built from source, each with mypy from hash-locked
wheels (`python3.11`, `python3.15`, as `~/sdk/python-<version>`), CRuby 3.4 (the floor) and 4.0 built from source with YJIT
and psych against a pinned libyaml source, each with RuboCop, Steep and RBS from hash-locked source gems (`ruby3.4`, `ruby4.0`,
as `~/sdk/ruby-<version>`, named by `RUBY_FLOOR` and `RUBY`), serialize v2.1.1's release tree, the family corpus, as
`~/sdk/serialize-v2.1.1` (its commit in `PIN`, nothing built or linked), clang-format, LLVM (as `~/sdk/llvm`, not on PATH), cppcheck, AFL++, Frama-C with Alt-Ergo and Why3 in their own opam root (`~/sdk/opam`), MrDocs, FFmpeg (built from
its release tarball), KataGo with its networks, a gtp config and `~/sdk/katago/katago.env`, SharpFuzz's command line
(a wrapper on the SDK's dotnet), TLC's jar (TLA+ tools 1.7.4 as `~/sdk/tla/tla2tools.jar`, where nexus's nightly model
checks look first: the same file as `runner-packages`' `/opt/tla/tla2tools.jar`, its run probe holding it to the pinned
digest, so a bump replaces it), and the tools of schema's newer legs: Kotlin with JUnit's console launcher, Zig,
TypeScript 7 (the native compiler, in `~/sdk/typescript-7.0.2` with `@types/node`, named by `TSC`; `tsc` stays
TypeScript 5; a run probe holds the native package and `@types/node` to their pinned integrity), Godot (the editor binary, run with `--headless`), Odin (which links with
`clang` from `runner-packages`), Haxe with utest (its tag's checkout) and scala-cli. A Mac gets the tools
with a `darwin` pin: Go, Node, Dart, Erlang/OTP, Elixir, the JDK, .NET, Lua, StyLua, Luau, moo, Goose, Lobster, the
double Squirrel, CPython 3.11 and 3.15 with mypy, CRuby 3.4 and 4.0 with their analyzers, the checked moo, serialize's tree, modernize, Rust, TLC's jar,
and the tools of schema's newer legs below (there TypeScript 7 is also linked as `tsc`). Erlang/OTP there is built from the release's source (hex.pm
publishes no macOS build), with crypto and ssl linked statically against Homebrew's `openssl@3` or `openssl@4`, one of which must be on the
host (`postgresql@18` from `runner-packages` brings one), as must the Xcode command-line tools. Rust there is the
release's standalone installer (`static.rust-lang.org`, held to its `.sha256`) with `clippy` and `rustfmt` and the std of `aarch64-apple-ios` and
`aarch64-apple-ios-sim` (the release's `rust-std` tarballs, each held to its `.sha256`; a toolchain without them is installed again),
giving the same commands in `~/sdk/bin` as the rustup below. A Mac also gets the pinned `rustup-init` (held to its `.sha256`) as `~/sdk/bin/rustup`, for a CI job that installs its own toolchain into its own `RUSTUP_HOME`. Each tool has one of six kinds: an `archive` or a
`file` (a URL and its sha256 or sha512), `git` (a tag, refused unless it is the pinned commit, then built), `go`
(`go install` of a module version, which Go checks against its checksum database), `npm` (refused unless the lock file
the install writes has the pinned integrity; the package's own dependencies resolve from the registry at install time)
and `script` (a build alone: Frama-C's opam root, at pinned package versions from the opam repository as it is then).

Rust, on Linux, comes through a pinned rustup: `rustup-init` at `nova_sdk_rustup.version`, checked against its
`.sha256`, installs rustup into `~/sdk/rustup-<version>` with the first toolchain (a release, `1.98.1`) as the
default and self-update off; each toolchain then gets its components (`clippy`, `rustfmt`) and targets (the release
gets `wasm32-wasip1`, a 32-bit std where `u64` still aligns to 8, linked by the toolchain's `rust-lld` named by its
absolute path and run under the SDK's wasmtime, which env.sh names as `CARGO_TARGET_WASM32_WASIP1_RUNNER`), and the dated
nightly that `cargo fuzz` runs on is installed beside it. The first toolchain's own binaries (`cargo`, `rustdoc`,
`rustfmt`, `cargo-fmt`, `cargo-clippy`, `clippy-driver`) are linked into `~/sdk/bin`. `~/sdk/bin/rustc` is a wrapper
that runs the toolchain's `rustc` with `-C linker=/usr/bin/cc` (`nova_sdk_rustup.linux.linker`): given a bare `cc`,
rustc starts it by fork with a socketpair that a seccomp sandbox such as `nova-sandbox` refuses, and the link fails
with `could not exec the linker`; cargo's own `-C linker` comes later and wins. `~/sdk/bin/rustup` is a
wrapper that uses this rustup's home unless the caller set `RUSTUP_HOME`, so a CI job that installs its own toolchain
into its own home is unaffected. `cargo-fuzz` is built with `--locked` into `~/sdk/cargo-fuzz-<version>`.
Each runner of a runner login of its own has such a home of its own (`RUSTUP_HOME` and `CARGO_HOME` under
`~/.rust-homes/<runner>/`, set by its unit whatever the record's `runner_env` names), seeded with links to the shared
SDK's pinned toolchains, so no two runners' jobs write one rustup tree at once (rustup takes no lock). github-runners
keeps the channel a job's `dtolnay/rust-toolchain` installs (`github_runner_rust_channel`, `stable`) whole there,
never as a link to one a fleet-login job left in the shared home:
installed with `github_runner_rust_channel_components` (clippy, rustfmt) when absent, given the ones it lacks when a
job installed it with the minimal profile, which also made it that runner's default. rustup keeps installed
components when a later job updates the channel. The default itself is left as it is.

.NET 8: each SDK of `nova_sdk_dotnet_more` (8.0, with its 8.0 runtime) is unpacked from Microsoft's archive, held to
its SHA-512 from `releases.json`, into the dotnet directory beside the 10.0 SDK, keeping the newer `dotnet` host, so
one `~/sdk/bin/dotnet --list-runtimes` lists both and a `net8.0` target runs on .NET 8 rather than rolling forward.

A tool whose probe (`dir`/`probe` in the defaults) is in its directory is adopted as it is: never downloaded,
replaced or upgraded, so a second run reports `changed=0`. A tool with a `run` probe must also pass it: a shell
command run in its directory with `$dest` its real path, under `--check` too. One that fails is broken
(`SDK-TOOLCHAIN BROKEN host=<machine> tool=<name> rc=<n>: <probe>`) and is installed again like a missing one. Erlang/OTP's
holds the root `bin/erl` falls back to inside its own real directory and runs `erl -noshell -eval 'halt().'`, so an
install made through a symlinked SDK is rebuilt. A missing one is fetched into `~/sdk/dl`, unpacked in a
stage beside the SDK and moved into place (a `git` or `script` tool builds into its directory); a directory there
without its probe, or broken, is moved aside to `<dir>.broken-<time>`, never deleted. `env.sh` keeps a dated backup of the file it
replaces. Every link the defaults name is pointed at the pinned version, so a machine whose `~/sdk/bin` named
another version of a tool names the pinned one after a run; the other version's directory is left where it is. A
version bump installs the new directory beside the old and moves the links.

| Variable | Default | |
|---|---|---|
| `nova_sdk_dir` | `<home>/sdk` | the SDK directory, used by its real path |
| `nova_sdk_shared` | on for a Linux or macOS runner whose runners are another login's (`github_runner_user`) | Linux and macOS: the SDK in `/opt/nova/sdk` (`nova_shared_dir`, made by `github-runners` with a runner login of its own), the login's and readable by every login, with `nova_sdk_dir` a link to it, so a runner login of its own runs the same tools. The shared SDK is installed fresh (its files name their own path) while `~/sdk` stays in use; at the end of the run `~/sdk` becomes a link to it (`SDK-TOOLCHAIN SHARE`) and the old one is deleted. Nothing in it is left writable by other logins, and a run fails on anything in it they cannot read (but `dotnet-home/.nuget`, NuGet's user config, mode 0600 by design, which the run removes and a runner whose `DOTNET_CLI_HOME` still names that directory writes again); an old `~/sdk` holding what the shared one lacks (an older version a link names, a directory put there by hand) stays in use and the run fails naming it (`SDK-TOOLCHAIN SHARE-HELD`; compared two levels down, and further into rustup's toolchains and cargo tools and each opam switch's packages and commands); and while any process of the login runs from the old `~/sdk` (its executable, working directory, an open or mapped file; `/proc` on Linux, `lsof` on macOS) nothing is moved or deleted and the run fails naming the processes, which it never stops (`SDK-TOOLCHAIN SDK-IN-USE`) |
| `nova_sdk_aside_dir` | empty | `nova_sdk_shared`: a top-level entry of the shared SDK that no pin names (a tool or link put there by hand) fails the run (`SDK-TOOLCHAIN UNPINNED`); with this set to an absolute directory outside the SDK (`-e nova_sdk_aside_dir=/home/nova/sdk-aside-<date>`), each such entry, the play's own leftovers (`env.sh` backups, `<dir>.broken-<time>`) and what `SHARE-HELD` names in the old `~/sdk` are moved there under their own paths once no process of any login runs from them (`SDK-TOOLCHAIN ASIDE`, `SHARE-ASIDE`), never over anything there; undo: move them back |
| `nova_sdk_tools` | the toolchain above | one entry per tool: `name`, `version`, `dir`, `probe`, `links`, `kind`, `build`, `alias`, `wrapper`, `run`, and a `linux` and/or `darwin` pin (a pin's own `build` or `links` replaces the tool's on that platform); a list given with `-e` replaces it whole |
| `nova_sdk_dotnet_more` | the .NET 8.0 SDK | more SDKs in the dotnet directory, each a `version` and a `url` and `sha512` per platform |
| `nova_sdk_rustup` | rustup 1.29.1; `1.98.1` with `clippy` and `rustfmt`, and `nightly-2026-10-01` | `version`, the `linux` rustup-init `url`, `sha256` and `host`, the `toolchains` (each `name`, `components`, `targets`; the first is on PATH) and the commands `links` puts in `~/sdk/bin` |
| `nova_sdk_cargo_tools` | `cargo-fuzz` 0.13.1 | crates built with `cargo install --locked` |
| `nova_sdk_env` | `DART`, `NODE`, `JAVA`, `JAVAC`, `ELIXIR`, `MIX` set to their commands | make variables `env.sh` exports |
| `nova_sdk_env_files` | `SQ`: `squirrel-3.2-double/bin/sq`; `LUA`, `LUAU`, `LUAU_ANALYZE`, `MOO`, `MOO_ANALYZE`, `MOO_CHECKED`, `GOOSE`, `LOBSTER`, `RUBY_FLOOR`, `RUBY`, `PYTHON_FLOOR`, `PYTHON`, `MYPY`, `KOTLINC`, `ZIG`, `TSC`, `GODOT`, `ODIN`, `HAXE`, `SCALA_CLI`: each the interpreter, compiler or analyzer under its tool's directory (`GODOT` per platform: a value may be `{linux: <path>, darwin: <path>}`); `NOVA_SDK`: `.` (the SDK directory, for a Makefile that stages a pinned toolchain from `~/sdk/<tool>-<version>` instead of downloading it) | make variables naming a file under the SDK; `env.sh` exports each only where that file is executable |
| `nova_sdk_env_paths` | `KOTLIN_HOME`, `JUNIT_CONSOLE` (the console launcher's jar), `TS_TYPE_ROOTS` (`@types` of TypeScript 7's prefix), `HAXE_STD_PATH` (Haxe's `std`, which a `haxe` outside its install prefix finds only through it), `UTEST_CP` (utest's `src`), `TLA2TOOLS_JAR` (TLC's `tla/tla2tools.jar`) | make variables naming a path under the SDK that is not a command; `env.sh` exports each only where that path exists |
| `nova_sdk_java_home` | the `jdk` pin's home on the platform | `JAVA_HOME` in `env.sh` and `java-home.sh`, each exported only where its `bin/java` is; empty (no `java-home.sh`) where no JDK is pinned |
| `nova_sdk_shell_rc` | `true` | Linux: `~/.bashrc` sources `env.sh` on its first line, unless a line of it already names `sdk/env.sh` |

**Check.** `SDK-TOOLCHAIN host=<machine> platform=<linux|darwin> tools=<n> present=<n> installed=<n> dotnet=<runtimes>`,
one line per machine (`would-install=<n>` under `--check`, counting the tools; the .NET SDKs and Rust print their own
`WOULD-INSTALL` lines). Another platform is refused, naming `-l '!<machine>'`.
**Rollback.** The play removes nothing: set the old version back in the defaults (with its URL and digest) and run it
again, and the links name the old directory, which is still there.

## trial-assets

What schema's benchmark trial walls read, on each machine of the `bench` group (Linux and macOS), as its login and
never root. Each commit is given at run time as its full hash; there is no default, so nothing floats to a branch's
head. Run `sdk-toolchain` first: the caches are built with the SDK's `go`, `scala-cli` and JDK. `nova_trial_parts`
names what a run makes (`referee,gomodcache,coursier` by default); the commits are needed only for the referee and the
Go module cache, so the coursier cache alone takes none.

```
nova-fleet trial-assets --check -- -e nova_schema_referee_ref=<commit> -e nova_schema_ref=<commit> -l <machine>
nova-fleet trial-assets -- -e nova_schema_referee_ref=<commit> -e nova_schema_ref=<commit> -l bench
nova-fleet trial-assets -- -e nova_trial_parts=coursier -l bench
```

**The control node** (once per run, delegated to localhost, so `-l` cannot leave it out; a failure there stops every
bench). git runs with `GIT_CONFIG_GLOBAL=/dev/null` and `GIT_CONFIG_NOSYSTEM=1`, so no URL-scoped helper or `insteadOf`
is consulted, and with one credential helper, `nova_trial_git_credential` (`!gh auth git-credential`), named alone. Each
commit is fetched by its hash into a scratch bare repository. The referee is refused if its tree has a `.gitattributes`
with `export-ignore` or `export-subst` (its archive would not be its tree) or a file name with a newline. Its `git
archive` is unpacked by `roles/trial-assets/files/tree.py` to take the tree's digest (every path, file content,
executable bit and link target); the repositories and the unpacked tree are deleted in the same shell, under a trap.
Only the archive stays, until every bench has its copy, then it goes. The scratch directory is in nova-fleet's own
(`NOVA_FLEET_DIR`), so it goes at the end of the run, under `--check` and after an interrupt or hangup too. No bench
holds or receives a credential.

**`~/schema-referee`**: mas-bandwidth/schema-referee at `nova_schema_referee_ref`, mode 0700. Its place is an
allowlist: its directory must be the login's home by realpath (case-folded on macOS), and it must not be a link, not be
in the SDK (by realpath), and, when it exists, be a directory the login owns (`TRIAL-ASSETS STOP` names which). A tree
with the control node's digest is left as it is. Otherwise the archive is copied into the run's work directory (below),
with that directory as ansible's remote temp for the copy, so the copy ansible stages first, which an interrupt leaves
behind, is there and never in `~/.ansible/tmp`. It is checked against the control node's sha256, unpacked by the same
`tree.py` into a stage beside the tree (it refuses `..`, absolute paths, newlines, members below a link, other member
types, and any link whose realpath leaves the tree), checked against the digest, the allowlist judged again, and
exchanged into place. A tree at another commit, or edited in place, is replaced. A trial wall reads it and works on a scratch copy (`run-referee.sh`
copies the tree before it runs anything), so no run writes into it.

**`<sdk>/gomodcache-schema`** (`GOMODCACHE_SCHEMA`): Go's module cache of exactly schema's module dependencies at
`nova_schema_ref` (now `pgregory.net/rapid` v1.3.0), `files/gomodcache.sh`. Into an empty stage, `go mod download`
with `GOPROXY=nova_trial_goproxy` (`https://proxy.golang.org`), `GOSUMDB=sum.golang.org`, `GOFLAGS`, `GONOSUMDB`,
`GOPRIVATE`, `GONOPROXY` and `GOINSECURE` empty, `GOENV=off` and a scratch `HOME` (go checks every module against
`go.sum`, and one it lacks against the checksum database), then `go mod verify` with `GOPROXY=off`. The copy of go.mod
and go.sum go ran with must be byte for byte unchanged after: that comparison is the guard that go wrote nothing into
them (a `GOFLAGS` `-mod` setting is not: download and verify do not read it). `.nova-schema/` keeps the commit
and the control node's go.mod and go.sum as they came. Present means that commit's files, and an offline `go mod
download` and `go mod verify` against it pass; a cache changed in place fails the verify and is repaired.

**`<sdk>/coursier-schema`** (`COURSIER_CACHE_SCHEMA`): a coursier cache holding what `scala-cli test --server=false`
needs to compile and run a munit test offline (`nova_trial_coursier`: scala-cli 1.19.0, the SDK's JDK 21, Scala
3.10.1, munit 1.2.1), `files/coursier.sh`, holding exactly the artifacts of its lock, `nova_trial_coursier_lock`
(`files/scala-coursier.lock`: 40 jars and poms, one line each, the SHA-256 and the path under
`https://repo1.maven.org/maven2/`). One such run on a scratch test fills a stage (`COURSIER_CACHE` pointed at it);
`tree.py pinned` then checks the stage holds every artifact of the lock with its SHA-256 and no other (coursier's own
`.`-named download records and a `maven-metadata.xml` version listing aside), and stops the build with the old cache in
place when it does not (`TRIAL-ASSETS coursier: what the online run fetched is not the lock's`); the stage is made
read-only, its `tree.py` digest recorded in `.nova-schema/DIGEST`, and the same run repeated with
`COURSIER_MODE=offline`. Every scala-cli run has a fresh project, `HOME`, `TMPDIR`, XDG directories, `SCALA_CLI_HOME`,
`SCALA_CLI_CONFIG` and `COURSIER_CONFIG_DIR`, `-Duser.home=<that HOME>` for scala-cli (whose native launcher takes its
caches from `user.home` and `SCALA_CLI_HOME`, not `HOME`) and for the test's JVM, and none of the login's
`COURSIER_REPOSITORIES`, `COURSIER_MIRRORS`, `COURSIER_CREDENTIALS`, `JAVA_TOOL_OPTIONS`, `JDK_JAVA_OPTIONS` or
`JAVA_OPTS` (its JVMs get `JAVA_TOOL_OPTIONS=-XX:-UsePerfData` alone, so no `/tmp/hsperfdata_<login>`), so nothing
comes from or goes to `~/Library/Caches` or `~/.cache`. Present means the same pin (`.nova-schema/PIN`: scala-cli, the
JDK, Scala, munit and `lock=<the lock's sha256>`), the same digest (a jar changed, added or removed means replace), the
lock's artifacts with their SHA-256s (`tree.py pinned`), and the offline run passes; a replace is named by
`TRIAL-ASSETS REPLACE` with its reason. The digest catches accidents, not
the login: the login owns the cache and could rewrite `DIGEST` with it. The offline run is the real check. A wall uses
it with `COURSIER_CACHE` pointed here, `COURSIER_MODE=offline` and `--server=false` (no Bloop server).

**The run's work directory.** On a bench a run's scratch is one 0700 directory beside the referee,
`<home>/.schema-referee.work-*`, never system temp: the role's scripts, schema's go.mod and go.sum, the archive until it
is unpacked, and every probe's and build's own scratch (`mktemp -d` under it). A detached `tree.py hold` holds a
`flock` on its `.held` for the run's whole life: until the directory goes at the end of the run, or, for a run that was
interrupted, `nova_trial_work_hold` seconds (4 hours) later.

**Replacement.** Each destination is replaced only under its lock (`tree.py lock`, a `flock` on
`<parent>/.<name>.lock`, opened `O_NOFOLLOW`): built in a stage beside it (`.<name>.stage-*`) and swapped in by one
exchange rename (`renameat2(RENAME_EXCHANGE)` on Linux, `renamex_np(RENAME_SWAP)` on macOS; two renames where the
filesystem has neither), then the old one deleted (a link is removed as a link; nothing is reached through one). Every
run first sweeps what an interrupted run left beside each destination: `.<name>.stage-*`, `.old-*`, and each
`.<name>.work-*` whose `.held` it can take (a live run's is left, `TRIAL-ASSETS HELD`); read-only trees are made
writable first; `--check` only names them. A wall already reading the old tree or cache keeps the old inodes until it
ends: trials grant these per run, so the next run reads the new one.

Both caches are read-only (directories 0555, files 0444) and readable by every login (in a shared SDK a runner login
reads them too). They and their locks are sdk-toolchain's `nova_sdk_kept` entries: its `UNPINNED` check keeps them, and
counts a `.<name>.stage-*` or `.old-*` an interrupted run left as the play's own leftover (moved aside with
`nova_sdk_aside_dir`, never failing the run), the old `~/sdk`'s `SHARE-HELD` check passes over them (trial-assets makes
them again in the shared SDK), and `env.sh`
exports `GOMODCACHE_SCHEMA` and `COURSIER_CACHE_SCHEMA` where each directory is, for reference: `GOMODCACHE` and
`COURSIER_CACHE` are left as they are. The play's own python runs (`tree.py`, always `python3 -I`) have
`PYTHONDONTWRITEBYTECODE=1`.

| Variable | Default | |
|---|---|---|
| `nova_schema_referee_ref` | none | schema-referee's commit, 40 hex digits |
| `nova_schema_ref` | none | schema's commit whose `go.mod` and `go.sum` the Go module cache is made from |
| `nova_trial_git_base` | `https://github.com/mas-bandwidth` | the repositories are `<base>/<name>.git` (`nova_trial_referee_repo`, `nova_trial_schema_repo`) |
| `nova_trial_git_credential` | `!gh auth git-credential` | the control node's git credential helper, the only one its fetch asks |
| `nova_trial_home`, `nova_trial_login` | the login's home and name | where the referee's directory must be, and who must own it |
| `nova_trial_referee_dir` | `<nova_trial_home>/schema-referee` | the referee's tree |
| `nova_trial_goproxy` | `https://proxy.golang.org` | where a bench's go downloads schema's modules from |
| `nova_trial_work_hold` | `14400` | seconds an interrupted run's work directory is held against the next run's sweep |
| `nova_trial_coursier` | scala-cli `1.19.0`, java `21`, scala `3.10.1`, munit `1.2.1` | what the coursier cache is for; scala-cli and the JDK must be the SDK's |
| `nova_trial_coursier_lock` | `scala-coursier.lock` | the coursier cache's lock, a file of the role or an absolute path |
| `nova_trial_parts` | `referee,gomodcache,coursier` | what a run makes, comma separated; another name is refused (`TRIAL-ASSETS STOP`) |

**Check.** One line per machine: `TRIAL-ASSETS host=<machine> referee=<state> (<commit>) gomodcache=<state> (<commit>)
coursier=<state>` (the parts the run makes), each state `present`, `installed`, or under `--check` `would-install` (missing), `would-replace`
(another commit or pin, a tree changed in place, a cache whose files changed) or `would-repair` (a cache that fails its
offline check, named by `TRIAL-ASSETS BROKEN`). A second run at the same commits changes nothing. What `--check`
writes: on the control node, the fetched commits, in its scratch in nova-fleet's directory (removed); on a bench, the
run's work directory with the role's scripts, its `.held` and the probes' scratch under it (removed at the end; the
holder goes with it), the coursier probe's offline run with its own fresh `HOME` there (no `hsperfdata`), and ansible's
own module payloads in its remote temp. No lock file, tree, cache or stage is made, and nothing is swept.
**Rollback.** Run it again with the old commits: the tree and the Go cache are replaced by theirs.

## prompt

Each login's shell prompt, the one networknext's relays use (networknext/next `scripts/setup_relay.sh`): the machine's
fleet name and its kind in cyan, the colour reset, the directory with `~` for home, then ` # `. On every machine of the
inventory (not a plain Windows host), as its login and never root, one managed block at the end of `~/.bashrc`, and of
`~/.zshrc` when the login's shell is zsh (the Macs):

```
# BEGIN nova-fleet prompt (nova-tools cmd/nova-fleet prompt.yml)
PS1='\[\033[36m\]hulk [linux] \[\033[00m\]\w # '
# END nova-fleet prompt (nova-tools cmd/nova-fleet prompt.yml)

# BEGIN nova-fleet prompt (nova-tools cmd/nova-fleet prompt.yml)
PS1='%F{cyan}studio [mac] %f%~ # '
# END nova-fleet prompt (nova-tools cmd/nova-fleet prompt.yml)
```

The name is the inventory's (the record's name, never `hostname`), and a name that is not one plain name (letters,
digits, `.`, `_`, `-`) is refused before anything is written. The kind is `mac` on macOS, `wsl2` on a Linux whose
kernel is Microsoft's, `linux` otherwise. The `#` is literal for every user; there is no window title and no colour
test, as networknext has none. The block goes at the end, after the stock prompt, so it is the one a shell shows. A run
changes only what lies between the markers (the file made if there is none, through a symlink to the file it names, its
mode left as it is); nothing else in the file is touched, and a second run changes nothing.

```
nova-fleet prompt --check --diff
nova-fleet prompt
```

| Variable | Default | Meaning |
|---|---|---|
| `nova_prompt_shell` | the login's shell (`ansible_user_shell`) | zsh also gets the block in `~/.zshrc` |
| `nova_prompt_bash`, `nova_prompt_zsh` | the prompts above | the line between the markers, with `prompt_name` and `prompt_kind` |
| `nova_prompt_marker` | `# {mark} nova-fleet prompt (nova-tools cmd/nova-fleet prompt.yml)` | the marker lines |

**Check.** `PROMPT host=<machine> kind=<linux|mac|wsl2> files=.bashrc[,.zshrc] <changed|unchanged>`, one line per
machine (`would-change` and `(check: nothing changed)` under `--check`).
**Rollback.** Delete the lines from `# BEGIN nova-fleet prompt` to `# END nova-fleet prompt` in `~/.bashrc` and
`~/.zshrc`; the prompt before it comes back in a new shell.

## nexus-bwrap-apparmor

Ubuntu 24.04 and later restrict unprivileged user namespaces with AppArmor (`kernel.apparmor_restrict_unprivileged_userns
= 1`). The bubblewrap nexus builds for its sandbox (`<runner home>/.cache/nexus-ci/<runner>/sandbox-build/sandbox/bwrap/bwrap`)
is refused (`setting up uid map: Permission denied`) unless a profile attached to its path allows `userns`. nexus's
driver loads that profile itself through passwordless sudo; a CI runner's login (`ghrunner`) has none, so the nightly's
Claude driver token wall (`claude-driver-wall-linux`) failed on it from 2026-11-28. This play, as the fleet login, writes
the same profile text, byte for byte (`drivers/claude/src/tools.ts` `appArmorProfile`), one per runner directory:
`/etc/apparmor.d/nexus-bwrap-<first 16 hex of sha256 of the path>`, attached to that one quoted path, `userns,` and
nothing else, then `apparmor_parser -r` loads it and the kernel's profile list is checked. It never changes the sysctl:
the restriction stays for every other program (the system `/usr/bin/bwrap` is no way round it; its profile confines what
it runs). `/etc/apparmor.d` must be a folder owned by root, not a link, mode 0755 or stricter, or the play refuses. A
kernel with no such sysctl (WSL2) is reported `restrict=none` and left alone.

```
nova-fleet nexus-bwrap-apparmor --check --diff -- -l amd-1,amd-2,amd-3
nova-fleet nexus-bwrap-apparmor -- -l amd-1,amd-2,amd-3
```

| Variable | Default | Meaning |
|---|---|---|
| `nova_nexus_bwrap_runners` | `<machine>-1`, `-2`, `-nexus-nightly-1`, `-nexus-nightly-2` | the runner directories to write a profile for (a name of letters, digits, `.`, `_`, `-`) |
| `nova_nexus_bwrap_cache` | `<runner home>/.cache/nexus-ci` | where each runner's `sandbox-build` is |

**Check.** `NEXUS-BWRAP host=<machine> profiles=<n> changed=<n>`, one line per machine (`(check: nothing changed)` under
`--check`).
**Rollback.** For each file the run wrote (`nova-fleet nexus-bwrap-apparmor --check` lists the names; the files are the
ones in `/etc/apparmor.d` whose first line says "nexus: lets nexus's own bubblewrap"): `sudo apparmor_parser -R
/etc/apparmor.d/nexus-bwrap-<hash>`, then `sudo rm` it. The restriction then holds for that bwrap again.

## push-guard

Each seat login's git pre-push hook, so a push that sends a commit an AI made under a guarded person's address is
refused before it leaves the machine (`commit-guard`, above). On each machine of the bench, runner and services groups
(where `install` puts `nova-fleet`), as its login and never root:

| Written | What |
|---|---|
| `~/.config/nova-fleet/commit-guard` | the rules: a `person` line for each of `nova_push_guard_people`, a `marker` line for each of `nova_push_guard_markers` |
| `~/.config/nova-fleet/git-hooks/pre-push` | reads git's lines, runs `nova-fleet commit-guard --pre-push` from `nova_bin_dir` on them, and on a pass runs the repository's own `pre-push` with the same lines |
| `~/.config/nova-fleet/git-hooks/<name>` | for each of `nova_push_guard_chain`, the repository's own hook of that name, when it has one: `core.hooksPath` hides `.git/hooks` |
| `git config --global core.hooksPath` | that directory |

A machine in `nova_push_guard_skip` (one whose login is a person's own) is left as it is. Before anything is written,
a login whose `core.hooksPath` already names another directory fails (`HOOKS-PATH-TAKEN`, naming it), and so does one
whose `nova-fleet` has no `commit-guard` (`NO-VERB`, with the `install` line), since its hook would refuse every push. A
repository whose own config sets `core.hooksPath` (husky does) runs its own hooks and not these, and a tool that refuses
a global `core.hooksPath` (`pre-commit install`) needs its hook put in the repository by hand; `git push --no-verify`
skips any hook. The pull-request workflow is the check a hook cannot be. A second run changes nothing.

```
nova-fleet push-guard --check --diff -- -e @<vars file>
nova-fleet push-guard -- -e @<vars file>
```

| Variable | Default | Meaning |
|---|---|---|
| `nova_push_guard_people` | `[]` (required) | the guarded people's commit addresses |
| `nova_push_guard_markers` | `[]` (required) | the AI markers, each one line |
| `nova_push_guard_skip` | `[]` | machines left unhooked, by inventory name |
| `nova_push_guard_chain` | the client hooks and `pre-receive`, `update`, `post-receive`, `post-update` | the hook names that run the repository's own; never `push-to-checkout` or `proc-receive`, whose presence alone changes what git does |
| `nova_push_guard_dir` | `~/.config/nova-fleet` | where the rules and `git-hooks` go |

**Check.** `PUSH-GUARD host=<machine> login=<login> identity=<its user.email|unset> <changed|unchanged>`, one line per
machine (`would-change` under `--check`), with a `WARN` when the login's own `user.email` is a guarded address (its
AI-marked commits are refused until it commits as itself); `PUSH-GUARD host=<machine> SKIPPED` for a skipped one.
**Rollback.** `git config --global --unset core.hooksPath`, then remove `~/.config/nova-fleet/git-hooks` and
`~/.config/nova-fleet/commit-guard`; the repositories' own hooks run as before.

## trial-users

A wall (nova-sandbox) run as the login can change the mode and times of any file the login owns (Landlock does not
mediate `chmod` or `utime`), signal the login's processes and read their `/proc/<pid>` files. This play gives each
nova-reserve slot of a Linux bench a user of its own, `trialK`, that owns nothing but its own directories, and lets
the login run root's nova-sandbox as it, with `--system-roots minimal --net-deny` first.

It changes only the machines named twice: by `-l` and by `-e trial_users_hosts=<machine>,...`. A run without `-l`,
without the list, or whose `-l` reaches a machine the list does not name is refused whole (`TRIAL-USERS-HOSTS`).
Of those, a row whose `os` is not `linux`, and WSL (its interop gives any login root), are skipped, and a machine whose
login is not one of `trial_users_logins` is refused (`TRIAL-USERS-LOGIN`: a person's own account never gets trial
users). N is `nova_reserve_slots[<machine>]` from the inventory, never read from the machine (`TRIAL-USERS-NO-SLOTS`
without it). For each K of 1..N:

| Made | What |
|---|---|
| group `trialK` | a system group; its members are `trialK` and the login |
| user `trialK` | a system user: password locked, shell `/usr/sbin/nologin`, primary group `trialK` and no other, home `<root>/home/trialK`, no skeleton copied in |
| `<root>/home/trialK` | `trialK:trialK` `0700` |
| `<root>/slotK` | the trial's scratch, `trialK:trialK` `0700` |
| `<root>/out/slotK` | the trial's output, `trialK:trialK` `0750`: the login reads it through group `trialK` |
| `<root>/in/slotK` | the trial's input, `<login>:trialK` `0750`: the trial reads it through group `trialK` and cannot write it |
| the login in group `trialK` | `usermod -a -G`; a process of the login started before the run does not have it |
| limits of `trialK` | hard `nproc` `trial_users_nproc` (512: every process of the user, so a fork bomb stops there), `fsize` `trial_users_fsize_kib` (8 GiB), `nofile` `trial_users_nofile` (8192), in `/etc/security/limits.d/90-nova-trial-users.conf`, applied by `pam_limits` when sudo starts the wall (`TRIAL-USERS-LIMITS-UNREAD` when `/etc/pam.d/sudo` has no `pam_limits` session line) |

and once per machine `<root>` (`/var/lib/nova-trial`, or a directory under it), `<root>/home` and `<root>/out`
(`root:root` `0755`), `<root>/in` (the login's, `0755`), `/opt/nova/trial/bin` with root's `nova-sandbox`,
`nova-trial-reset` and the trial's opencode, `opencode` and `opencode.bin` (`root:root` `0755`), and `/etc/sudoers.d/90-nova-trial-users` (`root:root` `0440`, read by
`visudo -c` before it is installed, and under `--check` too):

```
Runas_Alias NOVA_TRIAL_USERS = trial1, trial2, trial3
Cmnd_Alias NOVA_TRIAL_SANDBOX = /opt/nova/trial/bin/nova-sandbox --system-roots minimal --net-deny *
Cmnd_Alias NOVA_TRIAL_RESET = /opt/nova/trial/bin/nova-trial-reset
Defaults>NOVA_TRIAL_USERS env_reset, !setenv
Defaults>NOVA_TRIAL_USERS !env_keep
alice ALL = (NOVA_TRIAL_USERS) NOPASSWD:NOSETENV: NOVA_TRIAL_SANDBOX
alice ALL = (root) NOPASSWD:NOSETENV: NOVA_TRIAL_RESET
```

`/opt/nova/trial/bin`, the sudoers drop-in, the limits file and `<root>` are what removal deletes, so the run refuses
any value of `trial_users_bin`, `trial_users_sudoers` or `trial_users_limits` but these, and a `trial_users_root` that
is not `/var/lib/nova-trial` or under it, before it reads the machine.

The `nova-sandbox` is the release's (`nova_tools_version`, required): downloaded into a directory of root's own
(`0700`), checked there against the release's `SHA256SUMS`, its help read for `--system-roots`
(`TRIAL-USERS-NO-MINIMAL` without it; under `--check` too), installed from there, and the installed file hashed again.
`SHA256SUMS` comes from the same release, so this catches a download damaged on the way, not a release that was
itself replaced. It is never copied from the login's `~/.local/bin`, and it is not `<nova_shared_dir>/bin`, which
install refreshes from there.

The trial's harness is the opencode the `opencode` role pins (`roles/opencode/defaults/main.yml`, read by the run
itself, so a host variable cannot move it off the pin): the same `nova_opencode_version` from the same release archive,
downloaded into a directory of root's own (`0700`, under `--check` too), checked against the same
`nova_opencode_sha256`, unpacked there and its binary hashed, installed as `/opt/nova/trial/bin/opencode.bin` with the
wrapper `/opt/nova/trial/bin/opencode` beside it (it sets `nova_opencode_env` and execs `opencode.bin`, as the login's
`~/.local/bin` pair does), and the installed binary hashed again (`TRIAL-USERS-PINNED` when it differs). The run then
asks the wrapper `--version` as the login and fails (`TRIAL-USERS-OPENCODE-VERSION`) unless it answers the pinned
version; root never runs it. A platform the pin has no archive for is refused before anything is written
(`TRIAL-USERS-NO-OPENCODE`). The login's own `~/.local/bin` copy, which install keeps, is left as it is: a trial user
cannot enter the login's home, so it could not run that one.

The run fails (`TRIAL-USERS-PINNED`) unless every program in `/opt/nova/trial/bin` (`nova-sandbox`, `nova-trial-reset`,
`opencode`, `opencode.bin`) and every directory above it are root's, written by no one else and no symbolic link.

Under sudo-rs a rule's listed arguments must be the command's first arguments, exactly, and `*` at the end allows any
after them; sudo-rs allows no other wildcard in arguments. So the login can run, as `trialK`, only
`nova-sandbox --system-roots minimal --net-deny <more flags> -- <command>`: a second `--system-roots` that differs is
refused by nova-sandbox, `--net-deny` cannot be taken back, and the verbs (`check`, `probe`, `roots`, `help`) cannot be
reached. `--net-allow` can follow, and it opens TCP connect to its port on every address, not only loopback (Landlock's
network rule names a port, never an address): a trial could reach a server of its own listening on that port anywhere
it can route to. The worker passes exactly one, `--net-allow 127.0.0.1:<port>` for its key proxy's port, chosen at
random for each run, and nothing else. The environment is reset: a wall's `--env NAME` is refused unless
`trial_users_env_keep` names it. PATH is sudo's and HOME the trial user's home: point HOME and TMPDIR inside a
`--write`. While the login also holds a broader rule (`NOPASSWD: ALL`), that rule lets it run anything as `trialK` and
as root, so these rules hold only once the broader one is gone; they are what the worker is held to.

What a separate uid gives a trial, on top of its wall: it cannot change the mode, times or flags of any file of the
login's (it owns none), signal or trace the login's processes, read their `environ`, `fd`, `maps` or `mem` under
`/proc`, or reach another slot's directories. What it does not: `/proc` is mounted without `hidepid`, so every
process's `cmdline`, `comm`, `stat` and `status` on the machine is readable (the worker's command lines among them;
put nothing secret in an argument); every file other logins may read is readable wherever the wall grants a path (the
login's umask decides what that is); the channels the wall leaves between walls that run at once (locks, timing, CPU,
memory) stay open; and disk is not limited (no quota): a trial can fill the filesystem `<root>` is on, up to
`fsize` per file. A trial's processes can outlive its wall: nova-sandbox's parent-death signal reaches only its own
child, so a process the command started in the background keeps running after the wall returns.

The login's home and its private paths are closed only because other logins cannot enter them: before anything is
written the run reads each of `trial_users_private` and every directory above it and fails
(`TRIAL-USERS-PRIVATE-OPEN`) where another login could enter or read it; once the users exist it asks as each
(`runuser -u trialK -- test -r` and `-x`), checks sudo grants them nothing and they are in no other group, and fails
(`TRIAL-USERS-REACH`) on anything reachable and on any check that could not be made. Under `--check`, before the users
exist, that part is not asked: `TRIAL-USERS-REACH-UNVERIFIED` says so and the receipt says `reach=unverified`. The run
names each toolchain of the SDK other logins cannot read or may write (`TRIAL-USERS-SDK host=<machine> UNREADABLE
<toolchain> <count> <first path>`, or `READABLE <sdk>`) and changes none of it. An account that holds a name and is not
a trial user fails the run (`TRIAL-USERS-TAKEN`) before anything is written. Accounts past N are named (`extra=`) and
left in place, and the rule no longer names them.

### The worker's contract

No directory is written by both a trial and the login, and nothing a trial left is read while any of its processes
runs. For each trial of slot K the worker (the login):

1. Checks the free space of the filesystem `<root>` is on, and deals no trial when it is short.
2. Runs `sudo -n /opt/nova/trial/bin/nova-trial-reset trialK`: it stops and kills every process of `trialK` (each
   pass `pkill -STOP -u`, `SIGCONT` to a stopped parent of another user, then `pkill -KILL -u`, until `ps` shows none
   but zombies; a parent that still has not reaped them is killed if it is the login's `sudo -u trialK` or root's
   `nova-sandbox` writing `<root>/slotK`, and otherwise named on stderr and left), empties `<root>/home/trialK`,
   `<root>/slotK` and `<root>/out/slotK`, and gives each back `trialK:trialK` and its mode (`0700`, `0700`, `0750`). It
   refuses any argument but `[--kill] trial<K>`, and a user that is not one of this play's.
3. Makes `<root>/in/slotK` afresh: removes it, then creates it `<login>:trialK` `0750` and writes the inputs there,
   none of them writable by group `trialK` or others, and no set-group-id directory.
4. Runs the wall: `sudo -n -u trialK /opt/nova/trial/bin/nova-sandbox --system-roots minimal --net-deny --net-allow
   127.0.0.1:<proxy port> --read <root>/in/slotK --write <root>/slotK --write <root>/out/slotK [--read <toolchain>]...
   -- <command>`, with exactly one `--net-allow`. Every grant lies outside the login's home. When the trial runs the
   harness, the command is the absolute path `/opt/nova/trial/bin/opencode` (the `trial_users_opencode` default),
   never the login's `~/.local/bin/opencode` and never a name looked up on a PATH, with `--read /opt/nova/trial/bin`
   among the grants: `--system-roots minimal` drops `/opt`, and the wrapper execs `opencode.bin` beside it.
5. The moment the wall returns, before reading anything: `sudo -n /opt/nova/trial/bin/nova-trial-reset --kill
   trialK`, which stops and kills every process of `trialK` and touches no file. Its stdout, read while the wall ran,
   is the one result taken before this.
6. Reads `<root>/out/slotK` only through file descriptors, never by path, each file at most `<max bytes>` and at most
   `<max files>` files (the worker's caps):

   ```go
   // dirfd: the output directory itself, no link followed, owned by the trial user
   dirfd := open("<root>/out/slotK", O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)
   fstat(dirfd) // S_ISDIR, st_uid == trialK's uid, else refuse
   for name := range getdents(dirfd) { // "." and ".." skipped
       if files++; files > maxFiles { refuse("too many files") }
       // RESOLVE_BENEATH: no .. out of dirfd; RESOLVE_NO_SYMLINKS: no link anywhere on the way;
       // O_NONBLOCK: a FIFO cannot block the open; O_NOFOLLOW: the last component is not a link
       fd := openat2(dirfd, name, open_how{
           flags:   O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC,
           resolve: RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS | RESOLVE_NO_XDEV,
       })
       st := fstat(fd) // the file opened, not the name
       if !S_ISREG(st.mode) || st.uid != trialUID || st.nlink != 1 || st.size > maxBytes {
           close(fd); refuse(name) // a FIFO, device, directory, someone else's file, a hard link, too big
       }
       data := read(fd, maxBytes+1) // the processes are gone, so nothing grows it; more than maxBytes is refused
       close(fd)
       keep(name, data) // copied into the worker's own memory or files before it is used
   }
   ```

   A file that fails any check is a failed trial, never skipped silently. A subdirectory is opened the same way
   (`openat2` with `O_DIRECTORY`, then `fstat`), and counts against the same caps.
7. Runs `nova-trial-reset trialK` again once the results are taken.

```
nova-fleet trial-users --check --diff -- -e trial_users_hosts=<machine> -e nova_tools_version=v2.0.92 -l <machine>
nova-fleet trial-users -- -e trial_users_hosts=<machine> -e nova_tools_version=v2.0.92 -l <machine>
nova-fleet trial-users -- -e trial_users_hosts=<machine> -e trial_users_remove=true -l <machine>
```

| Variable | Default | Meaning |
|---|---|---|
| `trial_users_hosts` | `""` (required) | the machines the run may change, comma-separated; `-l` must reach no other |
| `trial_users_logins` | `[]` (required) | the fleet logins the play may give trial users to |
| `nova_reserve_slots` | `{}` (required) | N for each machine, as health takes it |
| `nova_tools_version` | none (required) | the release whose `nova-sandbox` the rule runs |
| `trial_users_opencode` | `/opt/nova/trial/bin/opencode` | the trial's harness, root's copy of the pinned opencode; fixed |
| `trial_users_root` | `/var/lib/nova-trial` | their directories; `/var/lib/nova-trial` or under it |
| `trial_users_nproc`, `trial_users_fsize_kib`, `trial_users_nofile` | `512`, `8388608`, `8192` | each trial user's hard limits |
| `trial_users_env_keep` | `[]` | names sudo keeps for the wall's `--env` |
| `trial_users_private` | the login's home, `~/.ssh`, `nova_secrets_key_dir`, `nova_secrets_store` | paths no trial user may read or enter |
| `trial_users_sdk` | `<nova_shared_dir>/sdk` | the SDK checked readable |
| `trial_users_leftover_dirs` | `/tmp`, `/var/tmp`, `/dev/shm` | where a removed uid's files are looked for |
| `trial_users_remove` | `false` | remove it all (below) |

**Check.** `TRIAL-USERS host=<machine> slots=<N> created=<users|none> sudoers=<ok|written|would-write>
reach=<ok|unverified> limits=<nproc=<n>,fsize=<n>k,nofile=<n>|unread> sandbox=<tag>[ (installed|would-install)]
opencode=<version>[ (installed|would-install)] path=/opt/nova/trial/bin/opencode login=<login> [extra=<users>]`, one line per machine, `(check: nothing changed)` under `--check`. **Rollback.**
`-e trial_users_remove=true`: refused while any trial user runs a process (`TRIAL-USERS-BUSY`, with the
`nova-trial-reset` line); otherwise the sudoers drop-in goes first, then `/opt/nova/trial/bin`, the limits file, the
login's membership in each group, each user and group whose home is under `<root>`, and `<root>`; files the removed
uids still own in `trial_users_leftover_dirs` are named (`TRIAL-USERS-LEFTOVER host=<machine> <uid> <count> <first
path>`), never removed: a later account given the same uid would own them. `TRIAL-USERS host=<machine>
removed=<users|none> sudoers=<removed|absent> root=<removed|absent>`. A process of the login started before the
removal still holds the removed groups' gids, which a later group may be given: restart the worker after a removal.

## ai-users-macos

Each AI runs as a Unix user of its own on a Mac, never as a macOS person: no password, so no login at the login
window, by ssh password, by `su` or by Screen Sharing; no secure token and no keychain; hidden from the login window
and System Settings > Users (`IsHidden 1`, and an id below 500). The login (`glenn`) starts them with `sudo -u`.
Rowan stays in the login's own account and is never one of them.

It runs on every machine whose row's `os` is `darwin` (others end before anything connects). For each AI of
`ai_users_macos_users`:

| Made | What |
|---|---|
| group `<name>` | `PrimaryGroupID` the uid, `Password *`, `RealName` "AI `<name>`": a private group, never `staff` |
| user `<name>` | `UniqueID` and `PrimaryGroupID` the uid, `UserShell` `/bin/zsh`, `NFSHomeDirectory` `/Users/<name>`, `IsHidden 1`, `Password *`, no `AuthenticationAuthority`; in no group `admin`, so no sudo |
| `/Users/<name>` | `<name>:<name>` `0700`, made with `mkdir` (no template) |
| `/Users/<name>/.gitconfig` `user.name`, `user.email` | the AI's own git identity, as `ai-logins` gives it ("Git identity" there), from the same `nova_ai_logins` |

| AI | uid = gid |
|---|---|
| stella | 451 |
| johnny | 452 |
| emma | 453 |
| alex | 454 |
| aurora | 455 |

and once per machine the group `nexus-ai` (gid 450, `Password *`) whose members are exactly the AIs and the login
(`dseditgroup`, so `GroupMembers` too). On the control node (`ai_users_macos_keys_host`, `studio`), each AI's
`ai-<name>.key` and `ai-<name>.classic.key` from the login's `~/.config/nova-secrets` are copied into
`/Users/<name>/.config/nova-secrets/` (`.config` and it `0700`, the keys `0600`, all the AI's own); the login's copies
stay, for Nexus to remove when it moves each AI over. The copy runs with `no_log` and `diff: false`: no key's text is
ever printed, `--diff` included.

Before any write, `files/ai-users.sh read` (as the login) refuses the run on any machine where a name or id is held by
anything else, where an AI is in `admin`, or where the login is not an account (`AI-USERS-MACOS-CLASH`, nothing
written). `files/ai-users.sh plan` is what `--check` runs; `apply` (as root) makes the writes; each prints one
`CHANGE` line per write, so a second run reports `changes=0`. Last, the login's home is made no looser than `0750`:
when group may write it or others have any bit, `chmod g-w,o-rwx` (its ACL is left as it is). An AI is in no group of
the login's, so a home open to others is the one thing that would let it in. The receipt gives the home's mode as read
and `->closed` when the run closed it.

Each AI is reached by ssh as itself, with its own key only, and from there goes on to any fleet machine as itself
with that key forwarded (never a copy of the private key on any machine). The keys are ai-logins' own list,
`nova_ai_logins` from its vars file (README "ai-logins"; an entry of a name that is not a Mac user, `rowan`, is not
used here), and each must be one `ssh-mldsa44-ed25519` public key line (`AI-USERS-MACOS-NO-PUB` before anything is
written for ssh otherwise):

| Made | What |
|---|---|
| `/Users/<name>/.ssh`, `.ssh/config.d` | the AI's own, `0700` |
| `~/.ssh/authorized_keys` | `0600`, its own key and nothing else |
| `~/.ssh/config.d/nova-fleet`, `~/.ssh/nova-fleet.known_hosts` | copied from the login's own (`nova-fleet ssh-names` writes them from the record; `AI-USERS-MACOS-NO-NAMES` without them), `0600` |
| `~/.ssh/config` | for every fleet name and address and `*.<tailnet suffix>`: `User <name>`, `ForwardAgent yes`, `StrictHostKeyChecking yes`; `ForwardAgent no` for every other host; then `Include ~/.ssh/config.d/nova-fleet` |
| group `com.apple.access_ssh` | each AI added when the group exists (Remote Login limited to "Only these users"); no other member touched |
| `/etc/ssh/sshd_config.d/00-nova-agent-forwarding.conf` | `AllowAgentForwarding no`, then `Match User rowan,<the AIs>` `AllowAgentForwarding yes` (`root:wheel` `0644`, checked by `sshd -t -f` before it is installed) |

After the drop-in is written, `sshd -T -C user=<each>` must show `AllowAgentForwarding yes` for every AI and rowan and
`no` for the login; otherwise the drop-in is removed and the run fails (`AI-USERS-MACOS-SSHD`). A Mac whose
`sshd_config` does not include `/etc/ssh/sshd_config.d/` is refused (`AI-USERS-MACOS-SSHD-NO-INCLUDE`). macOS's sshd
runs per connection from launchd, so nothing is restarted.

The Nexus server runs as its person (`nexus_person`, the login) and starts each AI's harness as that AI's own user
through sudo, one fixed command per AI. Right after the users and `nexus-ai` exist:

| Made | What |
|---|---|
| `nexus_runtime_root` (`/Users/Shared/nexus-<person>`) and its `bin` | the person's, group `nexus-ai`, `0750`: the server publishes `bin/nexus` there; the AIs read and run it, never write it |
| `/etc/sudoers.d/nexus-ai` | `templates/nexus-ai.sudoers.j2`, the fleet's copy of `nexus-server ai-user sudoers` byte for byte: for each AI of `nexus_ai_users` (default every AI user), `<person> ALL = (<ai>) NOPASSWD: <root>/bin/nexus server ai-launch <ai>`, under `env_reset, closefrom_override, !use_pty`; `root:wheel` `0440`, checked by `visudo -cf` before it is installed |

The rule's run-as user is always an AI, never root or `ALL`, and no AI gets any rule or a place in `admin`: no AI can
become root. The shape check refuses, before any write, a person that is root or an AI, an AI in `nexus_ai_users` that
is not one of the play's users, or a runtime root that is not an absolute, normalised path (no spaces, no `.`, `..` or
empty part). `/Users/Shared` is every user's to write, so the root is never followed: each of the root and its `bin`
is read without following a link and must be absent or a real directory of the person's or root's, a root found there
must hold nothing of anyone else's (else nothing is written, and the refusal names what to remove), the write follows
no link, and the result is read again before the sudo rule is written. `-e
nexus_ai_sudoers=false` leaves the file as it is; `-e nexus_ai_sudoers_state=absent` removes it (the rollback; the
runtime root is left). The receipt's `nexus-ai-sudoers=` says `written`, `ok`, `removed`, `absent` or `off`.

```
AI-USERS-MACOS host=studio users=stella,johnny,emma,alex,aurora created=none changes=0 nexus-ai=450 ssh-config=0 sshd-forwarding=ok authorized_keys=0 keys=copied:0 nexus-ai-sudoers=ok home-glenn=700
```

```
nova-fleet ai-users-macos --check --diff -- -e @ai-logins.vars.yml
nova-fleet ai-users-macos -- -e @ai-logins.vars.yml -l mini-m5     # a canary first
nova-fleet ai-users-macos -- -e @ai-logins.vars.yml
nova-fleet ai-users-macos -- -e @ai-logins.vars.yml -e nexus_ai_sudoers_state=absent -l mini-m5   # the launch rule, removed
```

## Refusals

Each refusal exits 2 before running a play. Invocation errors are one line on
stderr; missing prerequisites also print one diagnostic per gap on stdout:

| You ran | It says |
|---|---|
| an unknown play or verb | the verbs and the plays, and `run: nova-fleet help` |
| an unknown flag before `--`, or a word before `--` | `ansible-playbook flags go after --` |
| `--inventory` naming nothing | the path, and to name an existing file or script |
| `nova-fleet` with no verb or play | `nova-fleet: want a verb or a play; run: nova-fleet help` |
| ansible-playbook, its `ansible.posix` collection, or (with no `--inventory`) nova-config missing | one `CHECK MISSING <name>: <the pasteable fix line>` per gap on stdout, all at once, then `this control node lacks <n> of what the play needs ...; run: nova-fleet check` |

A play whose machine groups match no host is refused with exit 1 before it runs: `no host is in <groups> ...; run:
nova-config machine set <machine> --roles <its roles>,<group> --actor <you>, then nova-fleet <play> again`.
Otherwise the exit is 0 when ansible-playbook passed and 1 when it did not, with `nova-fleet <play>: FAILED
ansible-playbook exit=<n>` naming its status on stderr (2 never means a failed host here); an ansible-playbook killed
by a signal is `killed by signal <N> (exit 128+N)`. Before running, nova-fleet prints the ansible-playbook, inventory
and play paths it uses on stderr. The extracted directory is removed on every
exit, a refusal included.

## Build and test

```sh
build_dir=$(mktemp -d)
go build -o "$build_dir/nova-fleet" ./cmd/nova-fleet
go test ./cmd/nova-fleet                   # unit: the embedded tree, purposes, arguments, refusals (no ansible)
go test -tags functional ./cmd/nova-fleet  # ansible-core on PATH: the plays run through the binary and templar
```

Add a play by adding `<name>.yml` here with a `# purpose:` line at its top; the binary embeds the whole directory.
