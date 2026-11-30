#!/usr/bin/env bash
# The model jobs from .github/model-shards.txt, as models.yml's matrix: {"include":[...]}, one object per job.
#
#   bash .github/model-jobs.sh <prime: true|false> [<shard or job names, space or comma separated>]
#
# A shard row runs in the job its `pack` line names, or alone; a pack line is `pack <job> <shard> <shard>...` and puts
# shards whose tests are short in one job, which saves each its own job's setup (checkout, configure, the programs'
# download): a pull request's jobs are fewer and fuller. Each job carries `rows`, its shards' run and skip regexes as
# `<run> <skip>;...` (`-` for none), and `node`, true when any of its shards needs Node. Without names: every row when
# prime (the nightly), the pr rows otherwise. With names: the shards and jobs named, whatever their tier. A name the
# table lacks, a shard in two packs, a pack naming no shard of the table, a bad tier, and a quote, backslash or
# semicolon in a regex fail.
set -euo pipefail
table=${MODEL_SHARDS:-.github/model-shards.txt}
want=" $(printf '%s' "${2-}" | tr ',' ' ' | xargs) "
awk -v prime="$1" -v want="$want" '
function fail(m) { print "::error::" m > "/dev/stderr"; bad = 1; exit 1 }
NR == FNR { if ($1 == "pack") { names = names " " $2 " "
    for (i = 3; i <= NF; i++) { if ($i in packOf) fail("shard " $i " is in two packs"); packOf[$i] = $2 } }
  next }
$1 == "pack" { next }
$1 == "" || $1 ~ /^#/ { next }
{
  shard = $1; tier = $2; run = $3; node = $4; skip = $5
  known[shard] = 1; names = names " " shard " "
  if (tier != "pr" && tier != "nightly") fail("shard " shard "\x27s tier is \x27" tier "\x27, not pr or nightly")
  job = (shard in packOf) ? packOf[shard] : shard
  if (want != "  ") { if (index(want, " " shard " ") == 0 && index(want, " " job " ") == 0) next }
  else if (prime != "true" && tier != "pr") next
  if ((run skip) ~ /["\;]/) fail("shard " shard " has a quote, backslash or semicolon in its regexes")
  if (!(job in rows)) { order[++n] = job; rows[job] = ""; nodes[job] = "false" }
  rows[job] = rows[job] (rows[job] == "" ? "" : ";") run " " skip
  if (node == "node") nodes[job] = "true"
}
END {
  if (bad) exit 1
  for (s in packOf) if (!(s in known)) fail("pack " packOf[s] " names " s ", which is no shard")
  split(want, ws, " ")
  for (i in ws) if (ws[i] != "" && index(names, " " ws[i] " ") == 0) fail("no shard or job " ws[i] " in the table")
  if (n == 0) fail("no shard selected")
  out = ""
  for (i = 1; i <= n; i++) out = out (i > 1 ? "," : "") "{\"shard\":\"" order[i] "\",\"rows\":\"" rows[order[i]] "\",\"node\":" nodes[order[i]] "}"
  print "{\"include\":[" out "]}"
}' "$table" "$table"
