#!/usr/bin/env bash
# Checks models/V2-BINDINGS.tsv, the v2 verdict on each v1 spec module in models/ (card c-models, 2026-12-15):
#   - every spec module in models/ has exactly one row, and every row names a module that is there
#     (a spec module: a top-level .tla that is not an MC instance; XTrace.tla goes with X.tla when X.tla is there);
#   - each verdict is owed, obsolete, ported or untriaged;
#   - owed and ported rows name a carrier and at least one v2 home, obsolete rows at least one v2 model;
#   - every v2 home and v2 model path exists in the tree;
#   - models/ holds no TLC trace dump (X_TTrace_<n>.tla or .bin: TLC's -dumpTrace output, never a model).
# So a spec main brings in by a later sync fails here until someone decides what v2 does with it.
#
#   bash models/v2-bindings-check.sh [repo-root]        check the tree (default: this script's checkout)
#   bash models/v2-bindings-check.sh --self-test        the check must fail on each planted break, in a scratch copy
set -euo pipefail
export LC_ALL=C

check() {
  local root=$1 ledger=$1/models/V2-BINDINGS.tsv bad=0
  [ -f "$ledger" ] || { echo "v2-bindings: no $ledger"; return 1; }

  local dumps
  dumps=$(cd "$root/models" && find . -name '*_TTrace_[0-9]*' | sort)
  if [ -n "$dumps" ]; then
    echo "v2-bindings: TLC trace dumps in models/ (not models; delete them):"; echo "$dumps" | sed 's/^/  /'; bad=1
  fi

  # The spec modules of models/.
  local stems specs
  stems=$(cd "$root/models" && ls -1 ./*.tla 2>/dev/null | sed 's#^\./##; s/\.tla$//' | grep -v '^MC' | grep -v '_TTrace_' | sort -u || true)
  specs=$(printf '%s\n' "$stems" | awk '{ s[NR] = $0; have[$0] = 1 }
    END { for (i = 1; i <= NR; i++) { b = s[i]; if (sub(/Trace$/, "", b) && (b in have)) print b; else print s[i] } }' |
    sort -u)

  local rows
  rows=$(grep -v '^#' "$ledger" | grep -v '^$' || true)
  local dup
  dup=$(printf '%s\n' "$rows" | cut -f1 | sort | uniq -d)
  [ -z "$dup" ] || { echo "v2-bindings: modules with more than one row: $(echo $dup)"; bad=1; }

  local missing
  missing=$(comm -23 <(printf '%s\n' "$specs") <(printf '%s\n' "$rows" | cut -f1 | sort -u))
  [ -z "$missing" ] || { echo "v2-bindings: spec modules with no row (decide owed, obsolete or ported): $(echo $missing)"; bad=1; }
  local gone
  gone=$(comm -13 <(printf '%s\n' "$specs") <(printf '%s\n' "$rows" | cut -f1 | sort -u))
  [ -z "$gone" ] || { echo "v2-bindings: rows for modules not in models/: $(echo $gone)"; bad=1; }

  local module trace verdict home model carrier note n=0 p
  while IFS=$'\t' read -r module trace verdict home model carrier note; do
    n=$((n + 1))
    [ -n "$note" ] || { echo "v2-bindings: $module: a row has seven tab-separated fields"; bad=1; continue; }
    case "$verdict" in
      owed|ported)
        [ "$home" != "-" ] || { echo "v2-bindings: $module: $verdict names no v2 home"; bad=1; }
        [ "$carrier" != "-" ] || { echo "v2-bindings: $module: $verdict names no carrier"; bad=1; } ;;
      obsolete)
        [ "$model" != "-" ] || { echo "v2-bindings: $module: obsolete names no v2 model of the replacement"; bad=1; } ;;
      untriaged) ;;
      *) echo "v2-bindings: $module: verdict '$verdict' is not owed, obsolete, ported or untriaged"; bad=1; continue ;;
    esac
    for p in $home $model; do
      [ "$p" = "-" ] || [ -e "$root/$p" ] || { echo "v2-bindings: $module: $p does not exist"; bad=1; }
    done
    if [ "$verdict" = ported ]; then
      case " $model " in *"/models/"*) ;; *) echo "v2-bindings: $module: ported names no v2 spec under a layer's models/"; bad=1 ;; esac
    fi
  done <<<"$rows"

  [ "$bad" = 0 ] && echo "v2-bindings: $n rows, every spec module in models/ decided or listed untriaged"
  return "$bad"
}

self_test() {
  local here src t fails=0
  here=$(cd "$(dirname "$0")/.." && pwd)
  src=$(mktemp -d)
  trap 'rm -rf "$src"' RETURN
  mkdir -p "$src/models"
  # A scratch copy of models/ and of every path the ledger names, so the planted breaks never touch the checkout.
  cp -R "$here/models/." "$src/models/"
  for p in $(grep -v '^#' "$here/models/V2-BINDINGS.tsv" | cut -f4,5 | tr '\t ' '\n\n' | grep -v '^-$' | sort -u); do
    mkdir -p "$src/$(dirname "$p")"; [ -e "$src/$p" ] || touch "$src/$p"
  done
  check "$src" >/dev/null || { echo "self-test: the unbroken copy fails"; return 1; }

  plant() { # name, then a command run in the scratch copy; the check must then fail
    local name=$1; shift
    t=$(mktemp -d); cp -R "$src/." "$t/"
    (cd "$t" && eval "$*")
    if check "$t" >/dev/null 2>&1; then echo "self-test: $name: the check passed a broken tree"; fails=1
    else echo "self-test: $name: refused"; fi
    rm -rf "$t"
  }
  plant "new spec with no row" 'printf "%s\n" "---- MODULE Planted ----" "====" > models/Planted.tla'
  plant "trace dump" ': > models/EndedWork_TTrace_1.tla'
  plant "trace dump in witnesses" ': > models/witnesses/WX_TTrace_2.bin'
  plant "unknown verdict" 'perl -i -pe "s/^Attention\t([^\t]*)\towed/Attention\t\1\tmaybe/" models/V2-BINDINGS.tsv'
  plant "owed with no home" 'perl -i -pe "s/^Attention\t([^\t]*)\towed\t[^\t]*/Attention\t\1\towed\t-/" models/V2-BINDINGS.tsv'
  plant "obsolete with no model" 'perl -i -pe "s/^Link\t([^\t]*)\tobsolete\t-\t[^\t]*/Link\t\1\tobsolete\t-\t-/" models/V2-BINDINGS.tsv'
  plant "home that is not there" 'rm -f app/sync/server_sync.cpp'
  plant "row for a module gone" 'rm -f models/UploadOrder.tla'
  plant "two rows for one module" 'grep "^Attention	" models/V2-BINDINGS.tsv > row.tmp && cat row.tmp >> models/V2-BINDINGS.tsv'
  return "$fails"
}

case "${1-}" in
  --self-test) self_test ;;
  *) check "${1:-$(cd "$(dirname "$0")/.." && pwd)}" ;;
esac
