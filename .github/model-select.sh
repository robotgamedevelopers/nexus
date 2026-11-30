#!/usr/bin/env bash
# The model tests a job of .github/model-jobs.sh runs, as one ctest -R regex of their exact names: the union of its
# rows, each `<run> <skip>` (ctest -R and -E over -L '^model$', `-` for none), separated by `;`.
#
#   bash .github/model-select.sh <build-dir> '<run> <skip>;<run> <skip>...'
#
# Prints the regex; fails when the rows select no test.
set -euo pipefail
dir=$1
names=""
IFS=';' read -r -a rows <<< "$2"
for row in "${rows[@]}"; do
  read -r run skip <<< "$row"
  args=(-L '^model$')
  [ "$run" != - ] && args+=(-R "$run")
  [ "$skip" != - ] && args+=(-E "$skip")
  got=$(ctest --test-dir "$dir" -N "${args[@]}" | sed -n 's/^ *Test *#[0-9]*: \(.*\)$/\1/p')
  if [ -z "$got" ]; then echo "::error::the row '$row' selects no model test" >&2; exit 1; fi
  names="$names $got"
done
printf '^(%s)$\n' "$(printf '%s\n' $names | sort -u | paste -sd'|' -)"
