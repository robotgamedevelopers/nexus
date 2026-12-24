use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet, VecDeque};

use allocative::Allocative;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value as JsonValue};
use starlark::environment::GlobalsBuilder;
use starlark::eval::Evaluator;
use starlark::starlark_module;
use starlark::values::none::NoneType;
use starlark::values::Value;

use crate::value::{json_to_starlark, starlark_to_plain_json};
use crate::EvalContext;

pub fn sha256_hex(data: &[u8]) -> String {
    const K: [u32; 64] = [
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    ];
    let mut h: [u32; 8] = [
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    ];
    let bit_len = (data.len() as u64) * 8;
    let mut padded = data.to_vec();
    padded.push(0x80);
    while (padded.len() % 64) != 56 {
        padded.push(0);
    }
    padded.extend_from_slice(&bit_len.to_be_bytes());
    for chunk in padded.chunks_exact(64) {
        let mut w = [0u32; 64];
        for i in 0..16 {
            w[i] = u32::from_be_bytes([
                chunk[i * 4],
                chunk[i * 4 + 1],
                chunk[i * 4 + 2],
                chunk[i * 4 + 3],
            ]);
        }
        for i in 16..64 {
            let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
            let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16]
                .wrapping_add(s0)
                .wrapping_add(w[i - 7])
                .wrapping_add(s1);
        }
        let (mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut hh) =
            (h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let ch = (e & f) ^ ((!e) & g);
            let temp1 = hh
                .wrapping_add(s1)
                .wrapping_add(ch)
                .wrapping_add(K[i])
                .wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let maj = (a & b) ^ (a & c) ^ (b & c);
            let temp2 = s0.wrapping_add(maj);
            hh = g;
            g = f;
            f = e;
            e = d.wrapping_add(temp1);
            d = c;
            c = b;
            b = a;
            a = temp1.wrapping_add(temp2);
        }
        h[0] = h[0].wrapping_add(a);
        h[1] = h[1].wrapping_add(b);
        h[2] = h[2].wrapping_add(c);
        h[3] = h[3].wrapping_add(d);
        h[4] = h[4].wrapping_add(e);
        h[5] = h[5].wrapping_add(f);
        h[6] = h[6].wrapping_add(g);
        h[7] = h[7].wrapping_add(hh);
    }
    let mut out = String::with_capacity(64);
    for word in h {
        use std::fmt::Write;
        let _ = write!(&mut out, "{:08x}", word);
    }
    out
}

#[derive(Clone, Debug, Default, Serialize, Deserialize, Allocative)]
pub struct FleetHistoryEntry {
    pub rev: u64,
    pub at_ms: u64,
    pub actor: String,
    pub reason: String,
    pub kind: String,
    pub name: String,
    pub op: String,
    #[allocative(skip)]
    pub before: JsonValue,
    #[allocative(skip)]
    pub after: JsonValue,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize, Allocative)]
pub struct PlayRun {
    pub run_id: String,
    pub profile: String,
    pub actor: String,
    pub state: String,
    pub exit_code: Option<i32>,
    pub started_at_ms: u64,
}

#[derive(Clone, Debug, Default, Allocative)]
pub struct StreamMockState {
    pub base_sha: String,
    pub branch_heads: HashMap<String, HashSet<String>>,
    pub diffs: HashMap<(String, String), Vec<String>>,
    pub authors: HashMap<(String, String), Vec<(String, String)>>,
    pub gates: HashMap<(String, String), (bool, String)>,
    pub force_conflict: bool,
}

#[derive(Clone, Debug, Allocative)]
pub struct DryRunGameState {
    pub now_ms: u64,
    pub jobs_now_ms: i64,
    pub fault_mode: String,
    pub caller: String,
    pub rev: u64,
    #[allocative(skip)]
    pub fleet_records: BTreeMap<String, BTreeMap<String, JsonValue>>,
    pub fleet_history: Vec<FleetHistoryEntry>,
    pub grants: BTreeMap<String, BTreeSet<String>>,
    #[allocative(skip)]
    pub commits: BTreeMap<String, Vec<JsonValue>>,
    pub runs: BTreeMap<String, PlayRun>,
    #[allocative(skip)]
    pub sprint_records: BTreeMap<String, (u64, JsonValue)>,
    pub injected_conflicts: VecDeque<String>,
    pub streams: HashMap<String, StreamMockState>,
    pub reserves: BTreeMap<String, String>,
    pub sessions: BTreeMap<String, String>,
    #[allocative(skip)]
    pub messages: Vec<JsonValue>,
    #[allocative(skip)]
    pub traces: Vec<JsonValue>,
}

impl Default for DryRunGameState {
    fn default() -> Self {
        Self {
            now_ms: 1_796_000_000_000,
            jobs_now_ms: 0,
            fault_mode: String::new(),
            caller: String::new(),
            rev: 0,
            fleet_records: BTreeMap::new(),
            fleet_history: Vec::new(),
            grants: BTreeMap::new(),
            commits: BTreeMap::new(),
            runs: BTreeMap::new(),
            sprint_records: BTreeMap::new(),
            injected_conflicts: VecDeque::new(),
            streams: HashMap::new(),
            reserves: BTreeMap::new(),
            sessions: BTreeMap::new(),
            messages: Vec::new(),
            traces: Vec::new(),
        }
    }
}

pub fn resolve_load_id(importer: &str, dep: &str, known: &HashSet<&str>) -> Option<String> {
    if known.contains(dep) {
        return Some(dep.to_owned());
    }
    if let Some((dir, _)) = importer.rsplit_once('/') {
        let sibling = format!("{}/{}", dir, dep);
        if known.contains(sibling.as_str()) {
            return Some(sibling);
        }
    }
    let under_game = format!("scripts/{}", dep);
    if known.contains(under_game.as_str()) {
        return Some(under_game);
    }
    None
}

fn try_live_or_local<'v, F>(
    eval: &mut Evaluator<'v, '_, '_>,
    cap: &str,
    args: JsonValue,
    local_fn: F,
) -> starlark::Result<JsonValue>
where
    F: FnOnce(&mut DryRunGameState) -> anyhow::Result<JsonValue>,
{
    let ctx = EvalContext::from_eval(eval).map_err(starlark::Error::new_other)?;
    if !ctx.is_test_mode {
        return ctx
            .try_invoke_custom_host(cap, &args)
            .map_err(starlark::Error::new_other)?
            .ok_or_else(|| {
                starlark::Error::new_other(anyhow::anyhow!(
                    "unknown host capability '{}' (live host has no silent mock fallback)",
                    cap
                ))
            });
    }
    local_fn(&mut ctx.game_state).map_err(starlark::Error::new_other)
}

// The host's answer to an act (a bus send, a reservation claim or release) for a script that goes on after the act
// is refused: {"ok": true, "why": ""} when the host did it, {"ok": false, "why": <the host's words>} when the host
// refused the act itself. The host is asked for the answer as a value ("as_value": true) and gives it only for the
// act's own refusal. Everything else stays an error: a capability the policy switched off, a missing grant, a seat
// that is not the caller, a capability no host has, an answer that is neither true nor {"ok", "why"}, a call during
// a module's top-level load and every limit.
fn act_answer_of(cap: &str, v: &JsonValue) -> anyhow::Result<JsonValue> {
    if v.as_bool() == Some(true) {
        return Ok(json!({"ok": true, "why": ""}));
    }
    if let Some(ok) = v.get("ok").and_then(JsonValue::as_bool) {
        let why = v.get("why").and_then(JsonValue::as_str).unwrap_or_default();
        return Ok(json!({"ok": ok, "why": if ok { "" } else { why }}));
    }
    anyhow::bail!("host capability '{}' gave no answer to the act: {}", cap, v)
}

fn try_live_or_local_answer<'v, F>(
    eval: &mut Evaluator<'v, '_, '_>,
    cap: &str,
    mut args: JsonValue,
    local_fn: F,
) -> starlark::Result<JsonValue>
where
    F: FnOnce(&mut DryRunGameState) -> anyhow::Result<JsonValue>,
{
    if let Some(o) = args.as_object_mut() {
        o.insert("as_value".to_owned(), JsonValue::Bool(true));
    }
    let v = try_live_or_local(eval, cap, args, local_fn)?;
    act_answer_of(cap, &v).map_err(starlark::Error::new_other)
}

#[starlark_module]
pub fn register_game_builtins(globals: &mut GlobalsBuilder) {
    fn assert_true(cond: bool, #[starlark(default = "")] msg: &str) -> starlark::Result<bool> {
        if !cond {
            return Err(starlark::Error::new_other(anyhow::anyhow!("assertion failed: {}", msg)));
        }
        Ok(true)
    }

    fn assert_eq<'v>(a: Value<'v>, b: Value<'v>, #[starlark(default = "")] msg: &str) -> starlark::Result<bool> {
        let ja = starlark_to_plain_json(a, 0).map_err(starlark::Error::new_other)?;
        let jb = starlark_to_plain_json(b, 0).map_err(starlark::Error::new_other)?;
        if ja != jb {
            return Err(starlark::Error::new_other(anyhow::anyhow!(
                "assert_eq failed ({}): left={} right={}",
                msg,
                ja,
                jb
            )));
        }
        Ok(true)
    }

    fn host_clock_now<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<i64> {
        let v = try_live_or_local(eval, "host_clock_now", json!({}), |st| Ok(json!(st.now_ms as i64)))?;
        Ok(v.as_i64().unwrap_or(1_796_000_000_000))
    }

    fn host_clock_set<'v>(ms: i64, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<NoneType> {
        if ms < 0 {
            return Err(starlark::Error::new_other(anyhow::anyhow!("negative timestamp")));
        }
        let _ = try_live_or_local(eval, "host_clock_set", json!({"ms": ms}), |st| {
            st.now_ms = ms as u64;
            Ok(JsonValue::Null)
        })?;
        Ok(NoneType)
    }

    fn host_digest(text: &str) -> starlark::Result<String> {
        Ok(sha256_hex(text.as_bytes()))
    }

    fn host_json_encode<'v>(val: Value<'v>) -> starlark::Result<String> {
        let jv = starlark_to_plain_json(val, 0).map_err(starlark::Error::new_other)?;
        serde_json::to_string(&jv).map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json encode: {}", e)))
    }

    fn host_json_decode<'v>(text: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let jv: JsonValue = serde_json::from_str(text)
            .map_err(|e| starlark::Error::new_other(anyhow::anyhow!("json decode: {}", e)))?;
        json_to_starlark(&jv, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn host_store_reset<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<NoneType> {
        let _ = try_live_or_local(eval, "host_store_reset", json!({}), |st| {
            let fault = st.fault_mode.clone();
            *st = DryRunGameState::default();
            st.fault_mode = fault;
            Ok(JsonValue::Null)
        })?;
        Ok(NoneType)
    }

    fn host_fault_mode<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        let v = try_live_or_local(eval, "host_fault_mode", json!({}), |st| {
            Ok(JsonValue::String(st.fault_mode.clone()))
        })?;
        match v {
            JsonValue::String(s) => Ok(s),
            JsonValue::Null => Ok(String::new()),
            other => Err(starlark::Error::new_other(anyhow::anyhow!(
                "host_fault_mode: expected string, got {}",
                other
            ))),
        }
    }

    fn host_store_get<'v>(kind: &str, name: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "host_store_get", json!({"kind": kind, "name": name}), |st| {
            Ok(st.fleet_records
                .get(kind)
                .and_then(|m| m.get(name))
                .cloned()
                .unwrap_or(JsonValue::Null))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn host_store_list<'v>(kind: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "host_store_list", json!({"kind": kind}), |st| {
            let mut out = Vec::new();
            if let Some(m) = st.fleet_records.get(kind) {
                for item in m.values() {
                    out.push(item.clone());
                }
            }
            Ok(JsonValue::Array(out))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    // The facts the window's sync holds for one record kind (app/sync/sync_facts.h): a list of
    // {"key", "version", "facts"}, the facts a dict of the record's fields. With `key`, only that record
    // (an empty list when the window holds none). Outside a window (tests): an empty list.
    fn sync_facts<'v>(
        kind: &str,
        #[starlark(default = "")] key: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "sync_facts", json!({"kind": kind, "key": key}), |_st| {
            Ok(JsonValue::Array(Vec::new()))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn host_store_commit<'v>(
        ops: Value<'v>,
        actor: &str,
        reason: &str,
        dry_run: bool,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let ops_json = starlark_to_plain_json(ops, 0).map_err(starlark::Error::new_other)?;
        let v = try_live_or_local(
            eval,
            "host_store_commit",
            json!({"ops": ops_json, "actor": actor, "reason": reason, "dry_run": dry_run}),
            |st| {
                let list = ops_json.as_array().ok_or_else(|| anyhow::anyhow!("ops must be a list"))?;
                let mut staged = Vec::with_capacity(list.len());
                for op_val in list {
                    let obj = op_val.as_object().ok_or_else(|| anyhow::anyhow!("op must be a dict"))?;
                    let op = obj.get("op").and_then(|x| x.as_str()).ok_or_else(|| anyhow::anyhow!("op missing"))?;
                    anyhow::ensure!(op == "add" || op == "set" || op == "remove", "invalid store op {}", op);
                    let kind = obj.get("kind").and_then(|x| x.as_str()).ok_or_else(|| anyhow::anyhow!("kind missing"))?;
                    anyhow::ensure!(!kind.is_empty() && !kind.contains('\0'), "invalid kind");
                    let name = obj.get("name").and_then(|x| x.as_str()).ok_or_else(|| anyhow::anyhow!("name missing"))?;
                    anyhow::ensure!(!name.is_empty() && !name.contains('\0'), "invalid name");
                    let after = obj.get("after").cloned().unwrap_or(JsonValue::Null);
                    staged.push((op.to_owned(), kind.to_owned(), name.to_owned(), after));
                }
                // A dry run is checked as the commit is, then writes nothing.
                if dry_run {
                    return Ok(json!({"ok": true, "dry_run": true, "rev": st.rev, "planned": list.len()}));
                }
                for (op, kind, name, after) in staged {
                    let before = st.fleet_records.get(&kind).and_then(|m| m.get(&name)).cloned().unwrap_or(JsonValue::Null);
                    st.rev += 1;
                    let rev = st.rev;
                    if op == "remove" {
                        if let Some(m) = st.fleet_records.get_mut(&kind) {
                            m.remove(&name);
                        }
                    } else {
                        st.fleet_records.entry(kind.clone()).or_default().insert(name.clone(), after.clone());
                    }
                    st.fleet_history.push(FleetHistoryEntry {
                        rev,
                        at_ms: st.now_ms,
                        actor: actor.to_owned(),
                        reason: reason.to_owned(),
                        kind,
                        name,
                        op,
                        before,
                        after,
                    });
                }
                Ok(json!({"ok": true, "dry_run": false, "rev": st.rev, "history_count": st.fleet_history.len()}))
            },
        )?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn host_store_history<'v>(
        kind: &str,
        name: &str,
        since_ms: i64,
        max_count: i64,
        after_rev: i64,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(
            eval,
            "host_store_history",
            json!({"kind": kind, "name": name, "since_ms": since_ms, "max_count": max_count, "after_rev": after_rev}),
            |st| {
                let mut matched = Vec::new();
                for h in st.fleet_history.iter().rev() {
                    if !kind.is_empty() && h.kind != kind {
                        continue;
                    }
                    if !name.is_empty() && h.name != name {
                        continue;
                    }
                    if since_ms > 0 && h.at_ms < since_ms as u64 {
                        continue;
                    }
                    if after_rev > 0 && (h.rev as i64) <= after_rev {
                        continue;
                    }
                    matched.push(serde_json::to_value(h)?);
                }
                let more = max_count > 0 && (matched.len() as i64) > max_count;
                if max_count > 0 && (matched.len() as i64) > max_count {
                    matched.truncate(max_count as usize);
                }
                Ok(json!({"items": matched, "more": more, "total": st.fleet_history.len()}))
            },
        )?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn host_grants_set<'v>(actor: &str, grants: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<NoneType> {
        let jv = starlark_to_plain_json(grants, 0).map_err(starlark::Error::new_other)?;
        let _ = try_live_or_local(eval, "host_grants_set", json!({"actor": actor, "grants": jv}), |st| {
            let arr = jv.as_array().ok_or_else(|| anyhow::anyhow!("grants must be list"))?;
            let set: BTreeSet<String> = arr.iter().filter_map(|x| x.as_str().map(str::to_owned)).collect();
            st.grants.insert(actor.to_owned(), set);
            Ok(JsonValue::Null)
        })?;
        Ok(NoneType)
    }

    fn host_caller_set<'v>(actor: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<NoneType> {
        let _ = try_live_or_local(eval, "host_caller_set", json!({"actor": actor}), |st| {
            st.caller = actor.to_owned();
            Ok(JsonValue::Null)
        })?;
        Ok(NoneType)
    }

    fn host_caller<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        let v = try_live_or_local(eval, "host_caller", json!({}), |st| {
            Ok(JsonValue::String(st.caller.clone()))
        })?;
        match v {
            JsonValue::String(s) => Ok(s),
            JsonValue::Null => Ok(String::new()),
            other => Err(starlark::Error::new_other(anyhow::anyhow!(
                "host_caller: expected string, got {}",
                other
            ))),
        }
    }

    fn host_has_grant<'v>(actor: &str, grant: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let v = try_live_or_local(eval, "host_has_grant", json!({"actor": actor, "grant": grant}), |st| {
            if !st.caller.is_empty() && !actor.is_empty() && actor != st.caller {
                return Ok(json!(false));
            }
            let who = if !st.caller.is_empty() { st.caller.as_str() } else { actor };
            Ok(json!(st.grants.get(who).is_some_and(|g| g.contains("admin") || g.contains(grant))))
        })?;
        Ok(v.as_bool().unwrap_or(false))
    }

    fn host_edges_seed_commits<'v>(project: &str, commits: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<NoneType> {
        let jv = starlark_to_plain_json(commits, 0).map_err(starlark::Error::new_other)?;
        let _ = try_live_or_local(eval, "host_edges_seed_commits", json!({"project": project, "commits": jv}), |st| {
            let arr = jv.as_array().ok_or_else(|| anyhow::anyhow!("commits must be list"))?;
            st.commits.insert(project.to_owned(), arr.clone());
            Ok(JsonValue::Null)
        })?;
        Ok(NoneType)
    }

    fn host_edges_git_log<'v>(project: &str, rev: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "host_edges_git_log", json!({"project": project, "rev": rev}), |st| {
            Ok(JsonValue::Array(st.commits.get(project).cloned().unwrap_or_default()))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn host_edges_plays_start<'v>(run_id: &str, profile: &str, actor: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "host_edges_plays_start", json!({"run_id": run_id, "profile": profile, "actor": actor}), |st| {
            if let Some(existing) = st.runs.get(run_id) {
                return Ok(serde_json::to_value(existing)?);
            }
            let r = PlayRun {
                run_id: run_id.to_owned(),
                profile: profile.to_owned(),
                actor: actor.to_owned(),
                state: "active".to_owned(),
                exit_code: None,
                started_at_ms: st.now_ms,
            };
            st.runs.insert(run_id.to_owned(), r.clone());
            Ok(serde_json::to_value(&r)?)
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn host_edges_plays_status<'v>(run_id: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "host_edges_plays_status", json!({"run_id": run_id}), |st| {
            Ok(st.runs.get(run_id).map(serde_json::to_value).transpose()?.unwrap_or(JsonValue::Null))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn host_edges_plays_finish<'v>(
        run_id: &str,
        state: &str,
        #[starlark(default = NoneType)] exit_code: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let ec = if exit_code.is_none() { None } else { exit_code.unpack_i32() };
        let v = try_live_or_local(eval, "host_edges_plays_finish", json!({"run_id": run_id, "state": state, "exit_code": ec}), |st| {
            let r = st.runs.get_mut(run_id).ok_or_else(|| anyhow::anyhow!("unknown run_id {}", run_id))?;
            r.state = state.to_owned();
            r.exit_code = ec;
            Ok(serde_json::to_value(&*r)?)
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn host_trace_emit<'v>(event: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<NoneType> {
        let jv = starlark_to_plain_json(event, 0).map_err(starlark::Error::new_other)?;
        let _ = try_live_or_local(eval, "host_trace_emit", json!({"event": jv}), |st| {
            st.traces.push(jv);
            Ok(JsonValue::Null)
        })?;
        Ok(NoneType)
    }

    fn store_reset<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let _ = try_live_or_local(eval, "sprint_store_reset", json!({}), |st| {
            *st = DryRunGameState::default();
            Ok(json!(true))
        })?;
        Ok(true)
    }

    fn store_prefix<'v>(prefix: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "sprint_store_prefix", json!({"prefix": prefix}), |st| {
            let mut items = Vec::new();
            for (k, (ver, val)) in &st.sprint_records {
                if k.starts_with(prefix) {
                    items.push(json!({"key": k, "version": *ver, "value": val}));
                }
            }
            Ok(JsonValue::Array(items))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn store_inject_conflict<'v>(key: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let _ = try_live_or_local(eval, "sprint_store_inject_conflict", json!({"key": key}), |st| {
            st.injected_conflicts.push_back(key.to_owned());
            Ok(json!(true))
        })?;
        Ok(true)
    }

    fn store_cas_tx<'v>(
        expected: Value<'v>,
        writes: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<Value<'v>> {
        let exp_j = starlark_to_plain_json(expected, 0).map_err(starlark::Error::new_other)?;
        let wr_j = starlark_to_plain_json(writes, 0).map_err(starlark::Error::new_other)?;
        let v = try_live_or_local(eval, "sprint_store_cas_tx", json!({"expected": exp_j, "writes": wr_j}), |st| {
            let exp_map = exp_j.as_object().ok_or_else(|| anyhow::anyhow!("expected must be dict"))?;
            let wr_map = wr_j.as_object().ok_or_else(|| anyhow::anyhow!("writes must be dict"))?;
            if let Some(inj) = st.injected_conflicts.front() {
                if exp_map.contains_key(inj) || wr_map.contains_key(inj) {
                    let ck = st.injected_conflicts.pop_front().unwrap();
                    return Ok(json!({"ok": false, "conflict": ck}));
                }
            }
            for (k, v) in exp_map {
                let want = v.as_u64().ok_or_else(|| anyhow::anyhow!("expected version for {} must be int", k))?;
                let cur = st.sprint_records.get(k).map(|(ver, _)| *ver).unwrap_or(0);
                if cur != want {
                    return Ok(json!({"ok": false, "conflict": k}));
                }
            }
            let mut new_vers = serde_json::Map::new();
            for (k, v) in wr_map {
                let cur = st.sprint_records.get(k).map(|(ver, _)| *ver).unwrap_or(0);
                if v.is_null() {
                    st.sprint_records.remove(k);
                    new_vers.insert(k.clone(), json!(0));
                } else {
                    let next_ver = cur + 1;
                    st.sprint_records.insert(k.clone(), (next_ver, v.clone()));
                    new_vers.insert(k.clone(), json!(next_ver));
                }
            }
            Ok(json!({"ok": true, "versions": new_vers}))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn edges_setup_stream<'v>(stream: &str, base_sha: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let _ = try_live_or_local(eval, "edges_setup_stream", json!({"stream": stream, "base_sha": base_sha}), |st| {
            st.streams.entry(stream.to_owned()).or_default().base_sha = base_sha.to_owned();
            Ok(json!(true))
        })?;
        Ok(true)
    }

    fn edges_setup_head<'v>(
        stream: &str,
        branch: &str,
        base_sha: &str,
        head_sha: &str,
        touched_paths: Value<'v>,
        author_name: &str,
        author_email: &str,
        gates_ok: Value<'v>,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<bool> {
        let tp = starlark_to_plain_json(touched_paths, 0).map_err(starlark::Error::new_other)?;
        let go = starlark_to_plain_json(gates_ok, 0).map_err(starlark::Error::new_other)?;
        let _ = try_live_or_local(
            eval,
            "edges_setup_head",
            json!({
                "stream": stream,
                "branch": branch,
                "base_sha": base_sha,
                "head_sha": head_sha,
                "touched_paths": tp,
                "author_name": author_name,
                "author_email": author_email,
                "gates_ok": go
            }),
            |st| {
                let mut paths = Vec::new();
                for p in tp.as_array().ok_or_else(|| anyhow::anyhow!("touched_paths must be list"))? {
                    paths.push(p.as_str().unwrap_or_default().to_owned());
                }
                let s = st.streams.entry(stream.to_owned()).or_default();
                if s.base_sha.is_empty() {
                    s.base_sha = base_sha.to_owned();
                }
                s.branch_heads.entry(branch.to_owned()).or_default().insert(head_sha.to_owned());
                s.diffs.insert((base_sha.to_owned(), head_sha.to_owned()), paths);
                s.authors.insert(
                    (base_sha.to_owned(), head_sha.to_owned()),
                    vec![(author_name.to_owned(), author_email.to_owned())],
                );
                if let Some(gm) = go.as_object() {
                    for (cmd, ok_val) in gm {
                        let ok = ok_val.as_bool().unwrap_or(false);
                        s.gates.insert(
                            (head_sha.to_owned(), cmd.clone()),
                            (ok, if ok { "ok".to_owned() } else { "gate failed".to_owned() }),
                        );
                    }
                }
                Ok(json!(true))
            },
        )?;
        Ok(true)
    }

    fn edges_set_conflict<'v>(stream: &str, conflict: bool, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let _ = try_live_or_local(eval, "edges_set_conflict", json!({"stream": stream, "conflict": conflict}), |st| {
            st.streams.entry(stream.to_owned()).or_default().force_conflict = conflict;
            Ok(json!(true))
        })?;
        Ok(true)
    }

    fn edges_head_on_branch<'v>(stream: &str, branch: &str, head_sha: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let v = try_live_or_local(eval, "edges_head_on_branch", json!({"stream": stream, "branch": branch, "head_sha": head_sha}), |st| {
            let ok = st.streams
                .get(stream)
                .and_then(|s| s.branch_heads.get(branch))
                .is_some_and(|set| set.contains(head_sha));
            Ok(json!(ok))
        })?;
        Ok(v.as_bool().unwrap_or(false))
    }

    fn edges_diff_paths<'v>(stream: &str, base_sha: &str, head_sha: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "edges_diff_paths", json!({"stream": stream, "base_sha": base_sha, "head_sha": head_sha}), |st| {
            let paths = st.streams
                .get(stream)
                .and_then(|s| s.diffs.get(&(base_sha.to_owned(), head_sha.to_owned())))
                .cloned()
                .unwrap_or_default();
            Ok(json!(paths))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn edges_check_authors<'v>(
        stream: &str,
        base_sha: &str,
        head_sha: &str,
        want_name: &str,
        want_email: &str,
        eval: &mut Evaluator<'v, '_, '_>,
    ) -> starlark::Result<bool> {
        let v = try_live_or_local(
            eval,
            "edges_check_authors",
            json!({
                "stream": stream,
                "base_sha": base_sha,
                "head_sha": head_sha,
                "want_name": want_name,
                "want_email": want_email
            }),
            |st| {
                let Some(list) = st.streams
                    .get(stream)
                    .and_then(|s| s.authors.get(&(base_sha.to_owned(), head_sha.to_owned()))) else {
                    return Ok(json!(false));
                };
                Ok(json!(!list.is_empty() && list.iter().all(|(n, e)| n == want_name && e == want_email)))
            },
        )?;
        Ok(v.as_bool().unwrap_or(false))
    }

    fn edges_run_gate<'v>(stream: &str, sha: &str, cmd: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "edges_run_gate", json!({"stream": stream, "sha": sha, "cmd": cmd}), |st| {
            let (ok, output) = st.streams
                .get(stream)
                .and_then(|s| s.gates.get(&(sha.to_owned(), cmd.to_owned())))
                .cloned()
                .unwrap_or((true, "ok".to_owned()));
            Ok(json!({"ok": ok, "output": output}))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn edges_base_sha<'v>(stream: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        let v = try_live_or_local(eval, "edges_base_sha", json!({"stream": stream}), |st| {
            Ok(json!(st.streams.get(stream).map(|s| s.base_sha.clone()).unwrap_or_default()))
        })?;
        Ok(v.as_str().unwrap_or_default().to_owned())
    }

    fn edges_fetch_and_merge<'v>(stream: &str, expected_base: &str, head_sha: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(
            eval,
            "edges_fetch_and_merge",
            json!({"stream": stream, "expected_base": expected_base, "head_sha": head_sha}),
            |st| {
                let s = st.streams.entry(stream.to_owned()).or_default();
                if !expected_base.is_empty() && s.base_sha != expected_base {
                    return Ok(json!({
                        "ok": false,
                        "base_moved": true,
                        "new_base_sha": s.base_sha,
                        "merge_sha": "",
                        "why": "origin base moved; re-run gates against moved base"
                    }));
                }
                if s.force_conflict {
                    return Ok(json!({
                        "ok": false,
                        "base_moved": false,
                        "new_base_sha": s.base_sha,
                        "merge_sha": "",
                        "why": "merge conflict with base branch"
                    }));
                }
                let tail: String = head_sha.chars().take(32).collect();
                let merge_sha = format!("deadbeef{}", tail);
                s.base_sha = merge_sha.clone();
                Ok(json!({
                    "ok": true,
                    "base_moved": false,
                    "new_base_sha": merge_sha,
                    "merge_sha": merge_sha,
                    "why": ""
                }))
            },
        )?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    // The whole Unix time in ms (audit 06 L1): never wrapped and never cut to 32 bits.
    fn jobs_now_ms<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<i64> {
        let v = try_live_or_local(eval, "jobs_now_ms", json!({}), |st| Ok(json!(st.jobs_now_ms)))?;
        Ok(v.as_i64().unwrap_or(0))
    }

    fn jobs_set_now_ms<'v>(ms: i64, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let _ = try_live_or_local(eval, "jobs_set_now_ms", json!({"ms": ms}), |st| {
            st.jobs_now_ms = ms;
            Ok(json!(true))
        })?;
        Ok(true)
    }

    fn jobs_reserve_claim<'v>(seat: &str, card_id: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let v = try_live_or_local(eval, "jobs_reserve_claim", json!({"seat": seat, "card_id": card_id}), |st| {
            if st.caller.is_empty() || seat.is_empty() {
                anyhow::bail!("REFUSED: jobs_reserve_claim requires an authenticated transport caller and seat");
            }
            if seat != st.caller {
                let can_coord = st
                    .grants
                    .get(&st.caller)
                    .is_some_and(|g| g.contains("admin") || g.contains("sprint.coordinate"));
                if !can_coord {
                    anyhow::bail!("REFUSED: jobs_reserve_claim seat mismatch");
                }
            }
            st.reserves.insert(seat.to_owned(), card_id.to_owned());
            Ok(json!(true))
        })?;
        Ok(v.as_bool().unwrap_or(false))
    }

    // jobs_reserve_claim for a caller that goes on when the ledger refuses the claim: the answer as {"ok", "why"}.
    fn jobs_try_reserve_claim<'v>(seat: &str, card_id: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local_answer(eval, "jobs_reserve_claim", json!({"seat": seat, "card_id": card_id}), |st| {
            if st.caller.is_empty() || seat.is_empty() {
                anyhow::bail!("REFUSED: jobs_reserve_claim requires an authenticated transport caller and seat");
            }
            if seat != st.caller {
                let can_coord = st
                    .grants
                    .get(&st.caller)
                    .is_some_and(|g| g.contains("admin") || g.contains("sprint.coordinate"));
                if !can_coord {
                    anyhow::bail!("REFUSED: jobs_reserve_claim seat mismatch");
                }
            }
            st.reserves.insert(seat.to_owned(), card_id.to_owned());
            Ok(json!(true))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    // jobs_reserve_release for a caller that goes on when the ledger refuses the release: the answer as {"ok", "why"}.
    fn jobs_try_reserve_release<'v>(seat: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local_answer(eval, "jobs_reserve_release", json!({"seat": seat}), |st| {
            if st.caller.is_empty() || seat.is_empty() {
                anyhow::bail!("REFUSED: jobs_reserve_release requires an authenticated transport caller and seat");
            }
            if seat != st.caller {
                let can_coord = st
                    .grants
                    .get(&st.caller)
                    .is_some_and(|g| g.contains("admin") || g.contains("sprint.coordinate"));
                if !can_coord {
                    anyhow::bail!("REFUSED: jobs_reserve_release seat mismatch");
                }
            }
            st.reserves.remove(seat);
            Ok(json!(true))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn jobs_reserve_release<'v>(seat: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let v = try_live_or_local(eval, "jobs_reserve_release", json!({"seat": seat}), |st| {
            if st.caller.is_empty() || seat.is_empty() {
                anyhow::bail!("REFUSED: jobs_reserve_release requires an authenticated transport caller and seat");
            }
            if seat != st.caller {
                let can_coord = st
                    .grants
                    .get(&st.caller)
                    .is_some_and(|g| g.contains("admin") || g.contains("sprint.coordinate"));
                if !can_coord {
                    anyhow::bail!("REFUSED: jobs_reserve_release seat mismatch");
                }
            }
            st.reserves.remove(seat);
            Ok(json!(true))
        })?;
        Ok(v.as_bool().unwrap_or(false))
    }

    fn jobs_active_reserves<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "jobs_active_reserves", json!({}), |st| Ok(json!(st.reserves)))?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn bus_set_session<'v>(seat: &str, session: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let _ = try_live_or_local(eval, "bus_set_session", json!({"seat": seat, "session": session}), |st| {
            if session.is_empty() {
                st.sessions.remove(seat);
            } else {
                st.sessions.insert(seat.to_owned(), session.to_owned());
            }
            Ok(json!(true))
        })?;
        Ok(true)
    }

    fn bus_who<'v>(seat: &str, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<String> {
        let v = try_live_or_local(eval, "bus_who", json!({"seat": seat}), |st| {
            Ok(json!(st.sessions.get(seat).cloned().unwrap_or_default()))
        })?;
        Ok(v.as_str().unwrap_or_default().to_owned())
    }

    fn bus_send<'v>(to_seat: &str, kind: &str, body: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<bool> {
        let bj = starlark_to_plain_json(body, 0).map_err(starlark::Error::new_other)?;
        // What the host said, never a fixed true: a host that answers false did not send it.
        let v = try_live_or_local(eval, "bus_send", json!({"to_seat": to_seat, "kind": kind, "body": bj}), |st| {
            st.messages.push(json!({"to": to_seat, "kind": kind, "body": bj}));
            Ok(json!(true))
        })?;
        Ok(v.as_bool().unwrap_or(false))
    }

    // bus_send for a caller that goes on when the bus refuses the send: the answer as {"ok", "why"}.
    fn bus_try_send<'v>(to_seat: &str, kind: &str, body: Value<'v>, eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let bj = starlark_to_plain_json(body, 0).map_err(starlark::Error::new_other)?;
        let v = try_live_or_local_answer(eval, "bus_send", json!({"to_seat": to_seat, "kind": kind, "body": bj}), |st| {
            st.messages.push(json!({"to": to_seat, "kind": kind, "body": bj}));
            Ok(json!(true))
        })?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }

    fn bus_messages<'v>(eval: &mut Evaluator<'v, '_, '_>) -> starlark::Result<Value<'v>> {
        let v = try_live_or_local(eval, "bus_messages", json!({}), |st| Ok(JsonValue::Array(st.messages.clone())))?;
        json_to_starlark(&v, eval.heap(), 0).map_err(starlark::Error::new_other)
    }
}
