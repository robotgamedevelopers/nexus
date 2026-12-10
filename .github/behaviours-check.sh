#!/usr/bin/env bash
# The guard on the behaviours a person sees (tests/behaviours.txt, cmake/behaviours.cmake, docs/ci-tiers.md
# "Behaviours"). The owner, 2026-12-04: "Features must not just disappear like this."
#
#   .github/behaviours-check.sh                    the tree: every row's id is marked in a test (`behaviour: <id>` in a
#                                                  comment on the line that holds it), and every mark names a row.
#   .github/behaviours-check.sh --diff <base>      a pull request: fails when, since its merge base with <base>, a row
#                                                  is removed or changed, or a marked line changes or goes, unless the
#                                                  pull request's body (the file named by --body, or $PR_BODY) has a
#                                                  line `Owner: "<his words>"` that names that id. A marked line moved
#                                                  unchanged (the same text, the same mark) is no change.
#   .github/behaviours-check.sh --selftest         both, and cmake/behaviours.cmake, against planted cases
#                                                  (tests/ci/behaviours).
#
# Run from the repository's root. Exits 1 with one ::error line per finding. Needs git, awk and (for --selftest) cmake.
set -uo pipefail
# One collation for sort, comm and join on every runner.
export LC_ALL=C

table=tests/behaviours.txt
# Where a mark is not a mark: the table, the guard and its planted cases, and the documents that describe the mark.
excludes=(":(exclude)$table" ":(exclude).github/behaviours-check.sh" ":(exclude)cmake/behaviours.cmake"
          ":(exclude)tests/ci/behaviours" ":(exclude)*.md")
mark_re='(//|#|--|;)[[:space:]]*behaviour:[[:space:]]*[a-z0-9]+(-[a-z0-9]+)*'

# The rows of a table on stdin, one per line: `<id> <the row's fields, single-spaced>`, comments and blanks dropped.
rows() { awk '{ sub(/#.*/, ""); $1 = $1; if (NF) print $1 " " $0 }'; }

# The id in each marked line on stdin, one per line.
mark_ids() { grep -oE "$mark_re" | sed -E 's/.*behaviour:[[:space:]]*//'; }

tree_check() {
  local bad=0 ids marks id
  if [ ! -f "$table" ]; then
    echo "::error title=behaviours::$table is missing"
    return 1
  fi
  ids=$(rows < "$table" | awk '{ print $1 }' | sort)
  marks=$(git grep -hE "$mark_re" -- . "${excludes[@]}" | mark_ids | sort -u)
  for id in $(printf '%s\n' "$ids" | uniq -d); do
    echo "::error title=behaviours::$table: the id $id has a second row"
    bad=1
  done
  for id in $(comm -23 <(printf '%s\n' "$ids" | sort -u) <(printf '%s\n' "$marks")); do
    echo "::error title=behaviours::$table: $id is marked in no test: put \`behaviour: $id\` in a comment on the line of its test that holds the behaviour"
    bad=1
  done
  for id in $(comm -13 <(printf '%s\n' "$ids" | sort -u) <(printf '%s\n' "$marks")); do
    echo "::error title=behaviours::the mark \`behaviour: $id\` ($(git grep -lE "behaviour:[[:space:]]*$id([^a-z0-9-]|\$)" -- . "${excludes[@]}" | head -1)) names no row of $table"
    bad=1
  done
  if [ "$bad" = 0 ]; then
    echo "behaviours: $(printf '%s\n' "$ids" | grep -c .) rows, each marked in a test, and every mark names a row"
  fi
  return "$bad"
}

# The ids the owner's words cover, from the body on stdin: each `Owner:` line with his words in double quotes, and
# every id-like word on it outside the quotes.
owner_ids() {
  tr -d '\r' | grep -E '^[[:space:]>*-]*Owner:.*"[^"]+"' | sed -E 's/"[^"]*"//g; s/^[^:]*://' |
    grep -oE '[a-z0-9]+(-[a-z0-9]+)*' | sort -u
}

diff_check() {
  local base=$1 body=$2 bad=0 merge before after touched owned id
  merge=$(git merge-base "$base" HEAD) || { echo "::error title=behaviours::no merge base with $base"; return 1; }
  before=$(git show "$merge:$table" 2>/dev/null | rows | sort)
  after=$( (cat "$table" 2>/dev/null || true) | rows | sort)
  touched=$(
    # Rows removed or changed.
    join -v1 <(printf '%s\n' "$before" | awk 'NF') <(printf '%s\n' "$after" | awk 'NF') | awk '{ print $1 " row" }'
    printf '%s\n' "$before" | awk 'NF' | while read -r id rest; do
      now=$(printf '%s\n' "$after" | awk -v id="$id" '$1 == id { $1 = ""; sub(/^ /, ""); print }')
      if [ -n "$now" ] && [ "$now" != "$rest" ]; then echo "$id row-changed"; fi
    done
    # Marked lines removed or changed: a removed marked line whose text, trimmed, is not added back elsewhere.
    git diff -U0 --no-color --no-ext-diff "$merge" -- . "${excludes[@]}" | awk -v re="$mark_re" '
      /^(---|\+\+\+) / { next }
      /^-/ && $0 ~ re { line = substr($0, 2); gsub(/^[ \t]+|[ \t]+$/, "", line); removed[line]++ }
      /^\+/ && $0 ~ re { line = substr($0, 2); gsub(/^[ \t]+|[ \t]+$/, "", line); added[line]++ }
      END { for (line in removed) if (removed[line] > added[line]) print line }' | while IFS= read -r line; do
        printf '%s\n' "$line" | mark_ids | sed 's/$/ mark/'
      done
  )
  touched=$(printf '%s\n' "$touched" | awk 'NF')
  if [ -z "$touched" ]; then
    echo "behaviours: no row removed or changed and no marked line changed since $(git rev-parse --short "$merge")"
    return 0
  fi
  owned=$(printf '%s\n' "$body" | owner_ids)
  while read -r id what; do
    # A mark whose id the base table never had guards nothing yet.
    if [ "$what" = mark ] && ! printf '%s\n' "$before" | awk -v id="$id" '$1 == id { found = 1 } END { exit !found }'; then
      continue
    fi
    if printf '%s\n' "$owned" | grep -qxF "$id"; then
      echo "behaviours: $id ($what) changed with the owner's words in the pull request"
      continue
    fi
    case "$what" in
      row) why="its row was removed from $table" ;;
      row-changed) why="its row in $table changed" ;;
      *) why="a line marked \`behaviour: $id\` changed or went" ;;
    esac
    echo "::error title=behaviours::$id: $why. A person-visible behaviour changes only by the owner's word: add a line \`Owner: \"<his words>\" ($id)\` to the pull request's body, and say plainly what the person loses (AGENTS.md)."
    bad=1
  done < <(printf '%s\n' "$touched" | sort -u)
  return "$bad"
}

selftest() {
  local here bad=0 repo
  here=$(pwd)
  work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/behaviours.XXXXXX")
  trap 'rm -rf "$work"' EXIT
  planted="$here/tests/ci/behaviours"

  # The diff and the tree: a planted repository, its base commit, and one change per case on a branch of its own.
  repo="$work/repo"
  mkdir -p "$repo/tests"
  cp "$planted/repo/behaviours.txt" "$repo/tests/behaviours.txt"
  cp "$planted/repo/test_planted.cpp" "$repo/tests/test_planted.cpp"
  git -C "$repo" init -q -b main
  git -C "$repo" -c user.name=planted -c user.email=planted@example.invalid add -A
  git -C "$repo" -c user.name=planted -c user.email=planted@example.invalid commit -q -m base
  # case <name> <want: pass|fail> <body> <edit command, run in the repository>
  run_case() {
    local name=$1 want=$2 body=$3 edit=$4 got reason
    git -C "$repo" checkout -q -B "case" main
    (cd "$repo" && eval "$edit")
    git -C "$repo" -c user.name=planted -c user.email=planted@example.invalid commit -q -a -m "$name" --allow-empty
    if (cd "$repo" && bash "$here/.github/behaviours-check.sh" --diff main --body <(printf '%s\n' "$body") > "$work/out" 2>&1 &&
        bash "$here/.github/behaviours-check.sh" > "$work/out.tree" 2>&1); then got=pass; else got=fail; fi
    if [ "$got" = "$want" ]; then
      reason=$(cat "$work/out" "$work/out.tree" | grep -m1 -o '::error title=behaviours::.\{0,90\}' | sed 's/::error title=behaviours:://')
      echo "behaviours-check, $name: $got, as planted${reason:+ ($reason)}"
    else
      echo "::error title=behaviours self-test::$name: $got, not $want"
      cat "$work/out" "$work/out.tree"
      bad=1
    fi
  }
  local owner='Owner: "make the overlay opaque" (overlay-opacity)'
  run_case "an unrelated change" pass "" "echo '// more' >> tests/test_planted.cpp"
  run_case "a row dropped" fail "" "sed -i.bak '/^overlay-opacity/d' tests/behaviours.txt && rm tests/behaviours.txt.bak && sed -i.bak '/behaviour: overlay-opacity/d' tests/test_planted.cpp && rm tests/test_planted.cpp.bak"
  run_case "a row dropped, with the owner's words" pass "$owner" "sed -i.bak '/^overlay-opacity/d' tests/behaviours.txt && rm tests/behaviours.txt.bak && sed -i.bak '/behaviour: overlay-opacity/d' tests/test_planted.cpp && rm tests/test_planted.cpp.bak"
  run_case "a row's test changed" fail "" "sed -i.bak 's/^overlay-opacity  *stock_window_unit/overlay-opacity other_unit/' tests/behaviours.txt && rm tests/behaviours.txt.bak"
  run_case "a marked line flipped" fail "" "sed -i.bak 's/0.9, \"opacity\"/1.0, \"opacity\"/' tests/test_planted.cpp && rm tests/test_planted.cpp.bak"
  run_case "a marked line flipped, with the owner's words" pass "$owner" "sed -i.bak 's/0.9, \"opacity\"/1.0, \"opacity\"/' tests/test_planted.cpp && rm tests/test_planted.cpp.bak"
  run_case "a marked line flipped, the owner's words naming another id" fail 'Owner: "keep the bold" (person-bold)' "sed -i.bak 's/0.9, \"opacity\"/1.0, \"opacity\"/' tests/test_planted.cpp && rm tests/test_planted.cpp.bak"
  run_case "a marked line flipped, an Owner line with no quoted words" fail 'Owner: overlay-opacity' "sed -i.bak 's/0.9, \"opacity\"/1.0, \"opacity\"/' tests/test_planted.cpp && rm tests/test_planted.cpp.bak"
  run_case "a marked line's mark taken off" fail "" "sed -i.bak 's|  // behaviour: overlay-opacity||' tests/test_planted.cpp && rm tests/test_planted.cpp.bak && sed -i.bak '/^overlay-opacity/d' tests/behaviours.txt && rm tests/behaviours.txt.bak"
  run_case "a marked line moved unchanged" pass "" "awk '/behaviour: overlay-opacity/ { held = \$0; next } { print } /^}/ && held { print \"    \" held; held = \"\" }' tests/test_planted.cpp > t && mv t tests/test_planted.cpp"
  run_case "the test file deleted" fail "" "git rm -q tests/test_planted.cpp"
  run_case "a new row with its mark" pass "" "echo 'new-thing  other_unit  ALWAYS' >> tests/behaviours.txt && echo '    check(true);  // behaviour: new-thing' >> tests/test_planted.cpp"
  run_case "a row with no mark" fail "" "echo 'unmarked  other_unit  ALWAYS' >> tests/behaviours.txt"
  run_case "a mark naming no row" fail "" "echo '    check(true);  // behaviour: no-such-row' >> tests/test_planted.cpp"

  # cmake/behaviours.cmake: the configure against planted tests and tables.
  for table in good missing nightly twin-nightly twice bad-id short; do
    want=fails
    [ "$table" = good ] && want=passes
    if cmake -S "$planted/cmake" -B "$work/cmake-$table" "-DNEXUS_TIERS_TABLE=$planted/cmake/tiers.txt" \
        "-DNEXUS_BEHAVIOURS_TABLE=$planted/cmake/tables/$table.txt" > "$work/out" 2>&1; then got=passes; else got=fails; fi
    if [ "$got" = "$want" ]; then
      echo "behaviours.cmake, the $table table: the configure $got, as planted ($(grep -m1 -o 'tests/behaviours.txt.*\|Behaviours: .*' "$work/out" | head -1))"
    else
      echo "::error title=behaviours self-test::the $table table's configure $got; it should be that it $want"
      cat "$work/out"
      bad=1
    fi
  done
  return "$bad"
}

case "${1:-}" in
  "") tree_check ;;
  --diff)
    base=${2:?--diff needs the base ref}
    body=${PR_BODY:-}
    if [ "${3:-}" = --body ]; then body=$(cat "${4:?--body needs a file}"); fi
    diff_check "$base" "$body" ;;
  --selftest) selftest ;;
  *) echo "usage: .github/behaviours-check.sh [--diff <base> [--body FILE] | --selftest]" >&2; exit 2 ;;
esac
