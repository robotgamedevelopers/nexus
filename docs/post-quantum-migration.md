# Moving the secret stores to post-quantum keys

A runbook for re-sealing our age-encrypted secret stores from classic X25519 keys to post-quantum ML-KEM-768+X25519
keys ([age and post-quantum cryptography](https://age-encryption.org/pq-warning)). It is read cold before anyone runs
it. Nothing here reads, prints or copies a secret value: every check is an exit status, a count of recipients or a
list of names.

Two kinds of store are moved, each with its own section:

1. **The fleet store**: nova-secrets' git store on the control node (`nova_seal_store`), with its copies pushed to
   every machine (`nova_secrets_store`, by `nova-fleet secrets-refresh`) and the server login's own seat, which
   `nexus_secrets exec` reads.
2. **The Nexus vaults**: one store per AI and account slot, `<server dir>/vault/<AI>/<SLOT>/`, each with its own owner
   key and recovery key beside it (`docs/secrets.md`, "/secrets"). Each slot is moved on its own.

The tool is `nova-secrets rekey` (`nexus-secrets rekey` in the vault build), documented in nova-tools
`cmd/nova-secrets/README.md`, "rekey: move a store to post-quantum keys". It is write-ahead: no file is replaced
until every new copy has been opened with the new recovery key to the same values, a refusal before that point
changes nothing, and a run that stopped part way is run again as it was.

## What this does not fix

A value sealed to classic keys stays in the store's git history, in every backup and in any copy someone already took.
Re-sealing protects what is written from now on; it does not protect a copy taken before. A value that must stay
secret against a future quantum attacker is rotated at its source (a new token, a new password) after the move,
and set again in the post-quantum store. Decide which values those are before the move; the list is ours, not the
tool's.

## Before either store

- **Versions.** sops 3.12 or later and age 1.3 or later wherever a store is read or written (the fleet pins sops
  3.13.3 and age 1.3.2 in `group_vars/all.yml`; the vault build bundles sops 3.13.3 and age-keygen 1.3.2). A macOS
  machine's come from Homebrew: read `age-keygen --version` and the first line of `sops --version` there (join's
  receipt prints both as `age=<v> sops=<v>`). A machine with an older sops cannot open a post-quantum file.
- **The tools.** A nova-tools release with `rekey` and the mixed-recipient refusal, installed on the control node and
  every machine (`nova-fleet install`), and a Nexus build with the same `tools/secrets` change, staged and running.
  An older nova-secrets on a machine still opens post-quantum files with `exec` (sops does the work), but only a new
  one refuses to write a mixed file.
- **Quiet.** No `set`, `grant`, `seat add` or vault write while a store is moved: pause the sprint, and stop
  `nexus-server` for the vault section.

## 1. The fleet store

Roles: the **control node** holds `nova_seal_store` (below, `S`) and the pins (`~/.config/nova-secrets/pins`, below,
`P`); the **recovery key** is kept offline and is brought to the control node only for step 1.5; each **machine**
holds its seat key at `~/.config/nova-secrets/<seat>.key`.

### 1.1 Back up

On the control node:

```sh
backup=~/pq-backup-$(date +%Y%m%d)
mkdir -m 700 "$backup"
git -C "$S" status --short          # must print nothing: rekey starts from a committed store
git -C "$S" rev-parse HEAD > "$backup/store-head"
git -C "$S" bundle create "$backup/store.bundle" --all
cp -a "$P" "$backup/pins"
```

The old recovery key stays where it is kept offline, untouched: it is the rollback. No machine's old seat key is
moved or overwritten until step 1.7, and then it is kept beside the new one until step 1.9.

### 1.2 Make the new keys

- **Recovery.** Where the recovery key is kept offline: `age-keygen -pq -o recovery-pq.key`. Keep it exactly as the
  old one is kept (two offline copies). Its public half, `age-keygen -y recovery-pq.key`, goes in the keys file.
- **Each seat, on its own machine.** A new key beside the old one, `~/.config/nova-secrets/<seat>.pq.key`
  (`age-keygen -pq -o`, mode 0600), never copied off the machine; only `age-keygen -y` of it travels. The control
  node's own seat is a seat like the others.

  This is a host change on every machine, so it is a nova-fleet play run, not an ssh by hand. `seat.yml` makes a
  seat key only where none is, so it does not do this step as it stands: **a play step that makes
  `<seat>.pq.key` where missing and prints its public half (`SEAT PUB`) is owed before this runbook can be run**.
  Reading the public half (`age-keygen -y <seat>.pq.key`) is a read and may be done over ssh.

Write the keys file on the control node, one line per seat with a rule in `S/.sops.yaml` and one for recovery:

```text
studio age1pq1...
bench-1 age1pq1...
recovery age1pq1...
```

`nova-secrets seat list --store "$S"` lists the seats it must name. A line missing, a classic key or a key named
twice is refused before anything is read.

### 1.3 Dry run on a copy

On the control node, against a scratch clone and scratch pins, with the old recovery key brought online for the run:

```sh
scratch=$(mktemp -d)
git clone -q "$S" "$scratch/store"
cp -a "$P" "$scratch/pins"
nova-secrets rekey --store "$scratch/store" --key <old recovery.key> --keys <keys file> \
  --verify-key <recovery-pq.key> --pins "$scratch/pins"
```

It prints `SECRETS REKEY OK seats=<n> files=<n> resealed=<n> pins=<n> committed`. `files` must be the number of
`*.yaml` seat files in the store (`ls "$S"/*.yaml | wc -l`). Then the copy names no classic key:

```sh
grep -h 'recipient: age1' "$scratch/store"/*.yaml | grep -vc 'recipient: age1pq1'   # 0
grep -c 'age1pq1' "$scratch/store/recovery.pub"                                     # 1
```

A refusal names its reason and changes nothing in `S`; fix the cause (usually the keys file) and run the dry run
again.

### 1.4 Check the recovery key opens every file now

Still on the scratch copy, for each file, the new recovery key opens it (the exit status only; the output goes to
`/dev/null`):

```sh
for f in "$scratch/store"/*.yaml; do
  (cd "$scratch/store" && HOME=$(mktemp -d) SOPS_AGE_KEY_FILE=<recovery-pq.key> sops -d --output /dev/null "$(basename "$f")") \
    || echo "FAILED $f"
done
```

No `FAILED` line. rekey already did this; this check is a second reader of the same fact. Then `rm -rf "$scratch"`.

### 1.5 Rekey the store

The same command as the dry run, on `S` and `P`:

```sh
nova-secrets rekey --store "$S" --key <old recovery.key> --keys <keys file> --verify-key <recovery-pq.key> --pins "$P"
```

If it stops part way (a crash, a refusal after the replace began), run the same command again; it keeps the files it
re-sealed and finishes the rest. Do not push yet. Repeat the checks of 1.3 and 1.4 on `S`, and
`git -C "$S" show --stat HEAD` shows one commit, `rekey <n> seat file(s)`, touching the seat files, `.sops.yaml` and
`recovery.pub`. Take the old recovery key offline again.

### 1.6 Push the store

```sh
git -C "$S" push
```

### 1.7 Swap each machine to its new key, then refresh its copy

Per machine, back to back so its window without a working key is short: put `<seat>.pq.key` in the place of
`<seat>.key`, keeping the old one as `<seat>.classic.key` (a play run, as in 1.2: **owed with it**), then push the
store to it:

```sh
nova-fleet secrets-refresh -- -e nova_seal_store="$S" -l <machine>
```

The control node's own seat: move `~/.config/nova-secrets/<seat>.pq.key` to `<seat>.key` the same way.

### 1.8 Verify on every machine

Reads only, so ssh is fine. On each machine, the names are there (no key needed) and one value opens with the new key
(exit status only, nothing printed):

```sh
ssh <machine> 'nova-secrets names | wc -l'
ssh <machine> 'nova-secrets exec --only <a name the seat holds> -- true && echo opened'
```

On the control node, a grant still works through the rewritten pins (`nova-fleet up` step 6, or one
`nova-secrets grant <name> --to <seat> --pins "$P"`), and `nexus_secrets exec` in Nexus runs one command.

### 1.9 Retire the classic keys

After every machine opened its values and a working day passed: delete each `<seat>.classic.key` (a play run) and
the old recovery key's copies. Until then they are the rollback. Then rotate at their source the values chosen in
"What this does not fix", and `set` them again.

### Rollback

- **Before the push (1.6):** `git -C "$S" reset --hard "$(cat "$backup/store-head")"`, `rm -rf "$P" && cp -a
  "$backup/pins" "$P"`. Machines were not touched.
- **After the push:** the same reset, then `git -C "$S" push --force-with-lease`, `nova-fleet secrets-refresh`, and
  on each machine already swapped, put `<seat>.classic.key` back as `<seat>.key` (a play run). The classic keys and
  the old recovery key still open everything the backup holds.

## 2. The Nexus vaults

Each slot `D=<server dir>/vault/<AI>/<SLOT>` keeps its store, keys and pins under `D/.config/nova-secrets/` (below,
`C`): `store/`, `owner.key`, `recovery.key`, `pins/`. Both keys are on the server, so a slot is moved there without
the offline step. The helpers are in the staged bin directory (below, `B`): `nexus-secrets`, `nexus-sops`,
`nexus-age-keygen`. Nothing here touches `<server dir>/accounts/`, which holds no age-sealed file.

Stop `nexus-server` first: the vault takes its slot lock only while the server runs a vault request, so nothing else
may write a slot during its move.

For each slot:

```sh
D=<server dir>/vault/<AI>/<SLOT>; C="$D/.config/nova-secrets"
cp -a "$D" "$D.pre-pq"                                   # the rollback, mode 0700 kept
work=$(mktemp -d); ln -s "$B/nexus-age-keygen" "$work/age-keygen"
"$B/nexus-age-keygen" -pq -o "$C/owner.pq.key"
"$B/nexus-age-keygen" -pq -o "$C/recovery.pq.key"
chmod 600 "$C/owner.pq.key" "$C/recovery.pq.key"
HOME="$D" "$B/nexus-secrets" seat list --store "$C/store"  # every seat listed needs a line below
```

A seat other than `owner` was added with `nexus_secrets seat add` for a key held elsewhere. Its new public key comes
from where its private half is (made there with `age-keygen -pq`), or the seat is removed before the move
(`nexus_secrets seat remove`) and added and granted again after it. Then the keys file and the rekey:

```sh
printf 'owner %s\nrecovery %s\n' "$("$B/nexus-age-keygen" -y "$C/owner.pq.key")" \
  "$("$B/nexus-age-keygen" -y "$C/recovery.pq.key")" > "$work/keys"
env -i HOME="$D" PATH="$work:/usr/bin:/bin" NOVA_SECRETS_SEAT=owner \
  GIT_AUTHOR_NAME=Nexus GIT_AUTHOR_EMAIL=nexus@localhost GIT_COMMITTER_NAME=Nexus GIT_COMMITTER_EMAIL=nexus@localhost \
  GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 \
  "$B/nexus-secrets" rekey --store "$C/store" --key "$C/recovery.key" --keys "$work/keys" \
  --verify-key "$C/recovery.pq.key" --pins "$C/pins" --sops "$B/nexus-sops"
```

It prints `SECRETS REKEY OK ...`. Check the slot names no classic key, as in 1.3, on `"$C/store"`. Then put the new
keys in place, keeping the old ones beside them:

```sh
mv "$C/owner.key" "$C/owner.classic.key" && mv "$C/owner.pq.key" "$C/owner.key"
mv "$C/recovery.key" "$C/recovery.classic.key" && mv "$C/recovery.pq.key" "$C/recovery.key"
```

When every slot is moved, start `nexus-server`. Verify per slot in the window: `/secrets` lists the slot's names,
and holding Reveal on one shows it (the person checks; no AI sees it); `nexus_secrets names` from the slot's AI lists
the same names. Back up the new `recovery.key` with the server's protected state, as the old one was.

After a working day with every slot verified, delete `owner.classic.key`, `recovery.classic.key` and `$D.pre-pq`.

**Rollback** for a slot, with the server stopped: `rm -rf "$D" && mv "$D.pre-pq" "$D"`.

## Order

1. Before either store (versions, tools, quiet).
2. The fleet store, 1.1 to 1.8.
3. The Nexus vaults, slot by slot.
4. The fleet's 1.9 and the vaults' clean-up, after a working day.
5. The value rotations chosen in "What this does not fix".
