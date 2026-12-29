# v1 parity fixture: PORTS row 53 (v1.0.72, #1841 part)

Row: "Config writes are refused when committed journal bytes are missing; a restored history can be retried".
v2 home: A2 `app/store/journal.cpp` (the store under S5 `scripts/fleet/records.star`).
Done check: "A store test truncates the journal, and the next write is refused with both files intact".

Source: main `01058c7a`, the change landed in `0edfb98c5` (#1841, commit "Refuse config writes when committed journal
bytes are missing"). Lines below are `git show 01058c7a:<path>`; the cited code is the same at release v1.0.80 (`6f6b54693`).

## v1 behaviour

v1's config store (`tools/config/local.go`) is two files: `state.json` (the rows, plus `Journal`, the committed byte
length of the history, and `NextID`) and `history.jsonl` (the history, append-only). `state.json`'s rename is the
commit (local.go:19-31, field at :39).

- local.go:96-101: opening the journal refuses one shorter than its committed length, before truncating or reading it:
  `invalid config store: the history journal is shorter than its committed length`.
- local.go:274-283: only a store with no committed journal bytes (`Journal == 0`) may create `history.jsonl`; with
  committed bytes, a missing journal is the open error itself (`open <dir>/history.jsonl: no such file or directory`)
  and the write fails.
- In both refusals the write returns id 0, `state.json` is byte-for-byte unchanged, a missing journal stays missing,
  and a short journal keeps exactly its remaining bytes (local_test.go:175-208).
- Restoring the committed journal bytes lets the same write be retried, and it gets the next id (2 after one earlier
  write) (local_test.go:210-215).
- Before #1841 the write opened the journal with `O_CREATE|O_EXCL`, fell back to `O_RDWR`, and truncated to the
  committed length: a missing journal was silently recreated and a short one zero-extended.

## Mapping to v2

| v1 | v2 (A2 store) |
|---|---|
| `history.jsonl` | `<store>/log` (TXB2 batches) |
| `state.json` (committed length) | `<store>/log.floor` (committed sequence and log length), superseded by `<store>/snapshot` when compaction covers that sequence |
| history id | committed transaction seq (`Transaction::commit(&seq)`) |
| `Write` returns error, id 0 | `Store::open` or the write's `commit` returns non-ok, no seq |

v1 rewrites `state.json` on every write; v2 writes `snapshot` only on compaction. So the fixture has each damage case
twice: right after one write (v1's own test, no v2 snapshot yet), and after a compaction plus a later write (a v2
snapshot exists, and the lost batch is past it). Either way committed history is gone, and v1's rule is the same.

## cases.tsv

Tab-separated, one case per line, header first.

- `setup`: `;`-separated steps on a fresh store: `put kind/key=value` (one committed transaction) or `compact`.
- `damage`: `none`, `remove-log` (delete the journal), `drop-last-log-byte` (rewrite it one byte short: v1's
  `committed[:len(committed)-1]`).
- `write`: the write tried after reopening the damaged store.
- `expect`: `seq=N` (committed with that seq) or `refused` (open or write fails; no seq).
- `files_after`: `unchanged` (journal and snapshot bytes, or their absence, as they were right after the damage),
  `log-present` (the journal exists after the write).
- `retry`: `restore-log seq=N`: put back the committed journal bytes, reopen, repeat the write; it commits as seq N.
- `v1_message`: v1's error text (`DIR` is the store directory); `-` when v1 accepts the write.
- `v1_source`: the main lines the case comes from.

Values are synthetic (invented names `ada`, `claude`, `anthropic`); nothing secret.

## Torn-tail recovery

A durable floor records the committed prefix independently of the journal. Short or missing committed prefixes are
refused before the journal is changed. Recovery can still trim a torn tail beyond the committed prefix. A legacy store
without a floor records the intact recovered log on its first successful writable open, after replay and schema checks.
A read-only open never enrolls a log. Transactions written by older binaries after rollback remain outside the protected
prefix until the next successful writable open with an upgraded binary. A missing complete batch that predates enrollment
cannot be discovered from a shorter valid legacy log alone. Compaction retires the floor only after syncing the snapshot.

## What v2 does otherwise, on purpose

`overrides.tsv` holds it, case by case. A write to an open store whose log has lost committed bytes is refused, as in v1.
An open is not, when a snapshot is there to go on from (with none it is, and nothing is written): v2's store is the whole server, and one lost change must not leave a person without it. The open keeps what
is damaged aside, writes down which changes are lost, and says so until a person has read it (app/store/journal.h).
