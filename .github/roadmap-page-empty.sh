#!/usr/bin/env bash
# The roadmap page (docs/ROADMAP.md) is committed without its tables: every pair of nova-work markers stands empty, so a
# pull request that changes docs/roadmap.sexp never changes the page, and parallel roadmap edits never force a rebase
# and a re-render. ci.yml's roadmap job runs this on the page, after running it on a planted page with a table in it,
# which it must refuse; roadmap-publish renders the tables on each push to main and publishes the page on the branch
# roadmap. Usage: .github/roadmap-page-empty.sh <page>. Exit 0 when every marker pair is empty, 1 when one is not.
set -euo pipefail
page=${1:?usage: roadmap-page-empty.sh <page>}
[ -f "$page" ] || { echo "::error::$page: no such page"; exit 1; }
awk -v page="$page" '
  /<!-- nova-work:[^:]+:start -->/ { inside = 1; area = $0; sub(/.*nova-work:/, "", area); sub(/:start.*/, "", area); next }
  /<!-- nova-work:[^:]+:end -->/   { inside = 0; next }
  inside { bad[area] = 1 }
  END {
    n = 0
    for (a in bad) { printf "::error::%s: the %s table is committed; its markers must stand empty (git checkout %s, or remove the lines between them)\n", page, a, page; n++ }
    if (n == 0) print page ": every nova-work marker pair stands empty"
    exit (n > 0)
  }
' "$page"
