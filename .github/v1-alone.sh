#!/usr/bin/env bash
# The v1 tree alone. ci.yml builds and checks the v1 tree (NEXUS_V1_LEGACY=ON), and its pull_request trigger carries a
# paths-ignore list: a pull request that changes only the directories named there starts none of ci.yml, because no job
# of it reads them (docs/ci-tiers.md, "A pull request that changes only v2's trees"). That is a claim, and this is what
# proves it: every job of ci.yml that builds or tests the v1 tree first removes exactly those directories from its
# checkout. If v1 ever comes to read one of them in a way that fails when it is absent, those jobs fail, on the very
# pull request that made it so (it changes a v1 file, so ci.yml runs on it). A read that tolerates absence (a glob, a
# walk, an if-exists) is not caught here and is found by reading; ci.yml's comment at the list names the one there is.
#
# One list, in the workflow: this reads it from there, so the list that skips the workflow and the list removed here
# cannot differ. Each item must be a directory followed by /** (app/**, tests/behaviour/**). Anything else is refused:
# a pattern this cannot remove is a claim nothing proves. So are an empty or missing list, a directory the checkout
# does not have, and .github (where this lives).
#
#   bash .github/v1-alone.sh                    in a job: removes the directories from $GITHUB_WORKSPACE and names each.
#                                               After .github/actions/fleet-build where a job uses it: that action sets
#                                               the time of every tracked file, so each must still be there.
#   bash .github/v1-alone.sh --list [WORKFLOW]  prints the directories, one per line, and removes nothing
#   bash .github/v1-alone.sh --selftest         its planted cases (tests/ci/v1-alone): two good lists and each refusal,
#                                               a removal in a made-up workspace (and its refusals: a missing
#                                               directory, a linked one, outside a job), and this repository's own list
# It removes only inside a GitHub Actions job (GITHUB_ACTIONS=true), never in a working clone.
set -uo pipefail

# The directories of WORKFLOW's on.pull_request.paths-ignore, one per line; 1 with ::error lines when there is no such
# list, it is empty, or an item is not DIR/**.
list_dirs() {
  local workflow=$1 items item dir bad=0 n=0
  if [ ! -f "$workflow" ]; then
    echo "::error::v1-alone.sh: no $workflow" >&2
    return 1
  fi
  items=$(awk '
    /^on:[[:space:]]*$/ { on = 1; next }
    on && /^[^[:space:]#]/ { on = 0; pr = 0; list = 0 }
    on && /^  pull_request:[[:space:]]*$/ { pr = 1; list = 0; next }
    list && /^[[:space:]]*(#.*)?$/ { next }
    list && /^      - / {
      sub(/^      - /, ""); sub(/[[:space:]]+#.*$/, ""); sub(/[[:space:]]+$/, "")
      if ($0 ~ /^".*"$/ || $0 ~ /^'"'"'.*'"'"'$/) $0 = substr($0, 2, length($0) - 2)
      print; next
    }
    list { list = 0 }
    pr && /^  [^[:space:]#]/ { pr = 0 }
    pr && /^    paths-ignore:[[:space:]]*$/ { list = 1; next }
  ' "$workflow")
  while IFS= read -r item; do
    [ -n "$item" ] || continue
    n=$((n + 1))
    # A directory, each part starting with a letter or digit (so no .github, no .., nothing absolute), then /**.
    if printf '%s\n' "$item" | grep -Eq '^[A-Za-z0-9][A-Za-z0-9._-]*(/[A-Za-z0-9][A-Za-z0-9._-]*)*/\*\*$'; then
      dir=${item%/\*\*}
      printf '%s\n' "$dir"
    else
      echo "::error file=$workflow::v1-alone.sh: paths-ignore names '$item', which is not a directory followed by /**: the v1 jobs remove each listed directory to prove they do not read it, and this one cannot be removed" >&2
      bad=1
    fi
  done <<EOF
$items
EOF
  if [ "$n" = 0 ]; then
    echo "::error file=$workflow::v1-alone.sh: on.pull_request has no paths-ignore list this can read (block form, one '- DIR/**' item per line at six spaces), or it is empty: nothing to remove, so nothing is proved" >&2
    return 1
  fi
  return "$bad"
}

# Removes the listed directories from the job's checkout.
remove_dirs() {
  local dirs dir missing=0
  if [ "${GITHUB_ACTIONS:-}" != true ] || [ -z "${GITHUB_WORKSPACE:-}" ]; then
    echo "::error::v1-alone.sh removes directories only inside a GitHub Actions job (GITHUB_ACTIONS=true and GITHUB_WORKSPACE set); use --list to read the list" >&2
    return 1
  fi
  cd "$GITHUB_WORKSPACE" || return 1
  if [ ! -e .git ] || [ ! -f CMakeLists.txt ]; then
    echo "::error::v1-alone.sh: $GITHUB_WORKSPACE is not a checkout of this repository (no .git or no CMakeLists.txt)" >&2
    return 1
  fi
  dirs=$(list_dirs .github/workflows/ci.yml) || return 1
  # Every listed directory must be here before any is removed: a list that names what the branch does not have is stale.
  while IFS= read -r dir; do
    if [ ! -d "$dir" ] || [ -L "$dir" ]; then
      echo "::error file=.github/workflows/ci.yml::v1-alone.sh: paths-ignore names $dir/**, and this checkout has no such directory" >&2
      missing=1
    fi
  done <<EOF
$dirs
EOF
  [ "$missing" = 0 ] || return 1
  while IFS= read -r dir; do
    rm -rf -- "$dir" || return 1
    echo "v1-alone.sh: removed $dir"
  done <<EOF
$dirs
EOF
  echo "v1-alone.sh: the v1 tree is alone in $GITHUB_WORKSPACE; what this job builds and tests from here reads none of the above"
}

selftest() {
  local planted=tests/ci/v1-alone bad=0 out want case tmp
  for case in good good-quoted; do
    want=$(cat "$planted/$case/expect.txt")
    if out=$(list_dirs "$planted/$case/ci.yml" 2>&1) && [ "$out" = "$want" ]; then
      echo "v1-alone.sh, $case: lists $(printf '%s' "$out" | tr '\n' ' '), as planted"
    else
      echo "::error title=v1-alone.sh self-test::the $case case did not list what expect.txt says"; echo "$out"; bad=1
    fi
  done
  for case in no-list empty file-glob bare-dir dotdot dot-github absolute push-only; do
    if out=$(list_dirs "$planted/$case/ci.yml" 2>&1); then
      echo "::error title=v1-alone.sh self-test::the $case case passed; it should be refused"; echo "$out"; bad=1
    else
      echo "v1-alone.sh, $case: refused, as planted ($(printf '%s\n' "$out" | grep -m1 -o 'v1-alone.sh: .*' | cut -c1-110))"
    fi
  done
  # A removal, in a made-up workspace: the listed directories go, their neighbours stay.
  tmp=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/v1-alone.XXXXXX") || return 1
  # removed at the end; and at exit, should a step above the end stop the script (a global: the trap runs outside this function)
  v1_alone_tmp=$tmp
  trap '[ -z "${v1_alone_tmp:-}" ] || rm -rf "$v1_alone_tmp"' EXIT
  mkdir -p "$tmp/ws/.git" "$tmp/ws/.github/workflows" "$tmp/ws/app/x" "$tmp/ws/core" "$tmp/ws/scripts" \
    "$tmp/ws/tests/behaviour/a" "$tmp/ws/tests/fixtures/v1-parity/b" "$tmp/ws/tests/fixtures/kept" "$tmp/ws/src"
  : > "$tmp/ws/CMakeLists.txt"
  : > "$tmp/ws/src/kept.cpp"
  : > "$tmp/ws/tests/fixtures/kept/kept.txt"
  cp "$planted/good/ci.yml" "$tmp/ws/.github/workflows/ci.yml"
  if out=$(GITHUB_ACTIONS=true GITHUB_WORKSPACE="$tmp/ws" bash "$0" 2>&1) \
    && [ ! -e "$tmp/ws/app" ] && [ ! -e "$tmp/ws/core" ] && [ ! -e "$tmp/ws/scripts" ] \
    && [ ! -e "$tmp/ws/tests/behaviour" ] && [ ! -e "$tmp/ws/tests/fixtures/v1-parity" ] \
    && [ -f "$tmp/ws/src/kept.cpp" ] && [ -f "$tmp/ws/tests/fixtures/kept/kept.txt" ] && [ -f "$tmp/ws/CMakeLists.txt" ]; then
    echo "v1-alone.sh, removal: the five listed directories are gone and their neighbours are kept, as planted"
  else
    echo "::error title=v1-alone.sh self-test::the removal in a made-up workspace went wrong"; echo "$out"; bad=1
  fi
  # A listed directory that is not there: refused, and nothing removed.
  mkdir -p "$tmp/ws/app" "$tmp/ws/core" "$tmp/ws/scripts" "$tmp/ws/tests/behaviour"
  if out=$(GITHUB_ACTIONS=true GITHUB_WORKSPACE="$tmp/ws" bash "$0" 2>&1); then
    echo "::error title=v1-alone.sh self-test::a listed directory was missing and the removal went ahead"; echo "$out"; bad=1
  elif [ -d "$tmp/ws/app" ] && [ -d "$tmp/ws/core" ]; then
    echo "v1-alone.sh, missing directory: refused with nothing removed, as planted"
  else
    echo "::error title=v1-alone.sh self-test::a listed directory was missing, and others were removed all the same"; bad=1
  fi
  # Outside a job: refused, and nothing removed.
  mkdir -p "$tmp/ws/tests/fixtures/v1-parity"
  if out=$(env -u GITHUB_ACTIONS GITHUB_WORKSPACE="$tmp/ws" bash "$0" 2>&1); then
    echo "::error title=v1-alone.sh self-test::it removed directories outside a GitHub Actions job"; echo "$out"; bad=1
  elif [ -d "$tmp/ws/app" ]; then
    echo "v1-alone.sh, outside a job: refused with nothing removed, as planted"
  else
    echo "::error title=v1-alone.sh self-test::outside a job it refused, and removed a directory all the same"; bad=1
  fi
  # A listed directory that is a link: refused, and nothing removed (the link's target is not this job's to remove).
  rm -rf "$tmp/ws/tests/behaviour"
  mkdir -p "$tmp/elsewhere"
  ln -s "$tmp/elsewhere" "$tmp/ws/tests/behaviour"
  if out=$(GITHUB_ACTIONS=true GITHUB_WORKSPACE="$tmp/ws" bash "$0" 2>&1); then
    echo "::error title=v1-alone.sh self-test::a listed directory was a link and the removal went ahead"; echo "$out"; bad=1
  elif [ -d "$tmp/ws/app" ] && [ -L "$tmp/ws/tests/behaviour" ] && [ -d "$tmp/elsewhere" ]; then
    echo "v1-alone.sh, a listed directory that is a link: refused with nothing removed, as planted"
  else
    echo "::error title=v1-alone.sh self-test::a listed directory was a link, and something was removed all the same"; bad=1
  fi
  rm -rf "$tmp"
  # This repository's own list: it parses, and every directory it names is here.
  if out=$(list_dirs .github/workflows/ci.yml 2>&1); then
    while IFS= read -r case; do
      if [ ! -d "$case" ]; then
        echo "::error file=.github/workflows/ci.yml::v1-alone.sh: paths-ignore names $case/**, and the repository has no such directory"; bad=1
      fi
    done <<EOF
$out
EOF
    echo "v1-alone.sh, ci.yml: a pull request that changes only $(printf '%s' "$out" | tr '\n' ' ') starts no job of ci.yml"
  else
    echo "::error title=v1-alone.sh self-test::ci.yml's own paths-ignore list was refused"; echo "$out"; bad=1
  fi
  return "$bad"
}

case "${1-}" in
  --selftest) selftest ;;
  --list) list_dirs "${2:-.github/workflows/ci.yml}" ;;
  '') remove_dirs ;;
  *) echo "usage: bash .github/v1-alone.sh [--list [WORKFLOW] | --selftest]" >&2; exit 2 ;;
esac
