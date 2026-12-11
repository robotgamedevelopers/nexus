#!/usr/bin/env bash
# The model jobs from .github/model-shards.txt, as models.yml's matrix: {"include":[...]}, one object per job.
#
#   bash .github/model-jobs.sh <prime: true|false> [<shard or job names, space or comma separated>]
#
# A shard row runs in the job its `pack` line names, or alone; a pack line is `pack <job> <shard> <shard>...` and puts
# shards whose tests are short in one job, which saves each its own job's setup (checkout, configure, the programs'
# download): a pull request's jobs are fewer and fuller. A slices line, `slices <job> <n>`, runs a job (a shard or a
# pack) as n jobs, each with every n-th of its tests by name (.github/model-select.sh), for a job whose tests take
# longer than one job's 2 minutes on the smallest share of cores. Each job carries `rows`, its shards' run and skip
# regexes as `<run> <skip>;...` (`-` for none), `node`, true when any of its shards needs Node, and `slice`, `<i>/<n>`
# (1/1 for a job not sliced). Without names: every row when prime (the nightly), the pr rows otherwise. With names: the
# shards and jobs named, whatever their tier, every slice of each. A name the table lacks, a shard in two packs, a pack
# naming no shard of the table, a slices line naming no job or a count not from 1 to 64, a job sliced twice, a bad
# tier, and a quote, backslash or semicolon in a regex fail.
set -euo pipefail
table=${MODEL_SHARDS:-.github/model-shards.txt}
want=" $(printf '%s' "${2-}" | tr ',' ' ' | xargs) "
awk -v prime="$1" -v want="$want" '
function fail(m) { print "::error::" m > "/dev/stderr"; bad = 1; exit 1 }
NR == FNR { if ($1 == "pack") { names = names " " $2 " "
    for (i = 3; i <= NF; i++) { if ($i in packOf) fail("shard " $i " is in two packs"); packOf[$i] = $2 } }
  if ($1 == "slices") { if ($2 in slices) fail("job " $2 " is sliced twice")
    if ($3 !~ /^[1-9][0-9]*$/ || $3 + 0 > 64) fail("slices " $2 " is \x27" $3 "\x27, not a count from 1 to 64")
    slices[$2] = $3 + 0 }
  next }
$1 == "pack" || $1 == "slices" { next }
$1 == "" || $1 ~ /^#/ { next }
{
  shard = $1; tier = $2; run = $3; node = $4; skip = $5
  known[shard] = 1; names = names " " shard " "
  if (tier != "pr" && tier != "nightly") fail("shard " shard "\x27s tier is \x27" tier "\x27, not pr or nightly")
  job = (shard in packOf) ? packOf[shard] : shard
  jobs[job] = 1
  if (want != "  ") { if (index(want, " " shard " ") == 0 && index(want, " " job " ") == 0) next }
  else if (prime != "true" && tier != "pr") next
  if ((run skip) ~ /["\\;]/) fail("shard " shard " has a quote, backslash or semicolon in its regexes")
  if (!(job in rows)) { order[++n] = job; rows[job] = ""; nodes[job] = "false" }
  rows[job] = rows[job] (rows[job] == "" ? "" : ";") run " " skip
  if (node == "node") nodes[job] = "true"
}
END {
  if (bad) exit 1
  for (s in packOf) if (!(s in known)) fail("pack " packOf[s] " names " s ", which is no shard")
  for (j in slices) if (!(j in jobs)) fail("slices names " j ", which is no shard or pack")
  split(want, ws, " ")
  for (i in ws) if (ws[i] != "" && index(names, " " ws[i] " ") == 0) fail("no shard or job " ws[i] " in the table")
  if (n == 0) fail("no shard selected")
  out = ""
  for (i = 1; i <= n; i++) {
    job = order[i]; k = (job in slices) ? slices[job] : 1
    for (s = 1; s <= k; s++)
      out = out (out == "" ? "" : ",") "{\"shard\":\"" job "\",\"slice\":\"" s "/" k "\",\"rows\":\"" rows[job] "\",\"node\":" nodes[job] "}"
  }
  print "{\"include\":[" out "]}"
}' "$table" "$table"
