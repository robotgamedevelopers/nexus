#!/usr/bin/env bash
# The model tests a job of .github/model-jobs.sh runs, as one ctest -R regex of their exact names: the union of its
# rows, each `<run> <skip>` (ctest -R and -E over -L '^model$', `-` for none), separated by `;`, and of those, with a
# slice `<i>/<n>`, every n-th name from the i-th in name order (so a shard's seeds and faults, which sort side by side,
# fall in different slices).
#
#   bash .github/model-select.sh <build-dir> '<run> <skip>;<run> <skip>...' [<i>/<n>]
#
# Prints the regex; fails when the rows, or the slice, select no test, and on a slice that is not i/n with 1 <= i <= n.
set -euo pipefail
dir=$1
slice=${3:-1/1}
if ! [[ "$slice" =~ ^([1-9][0-9]*)/([1-9][0-9]*)$ ]] || (( BASH_REMATCH[1] > BASH_REMATCH[2] )); then
  echo "::error::the slice '$slice' is not <i>/<n> with 1 <= i <= n" >&2; exit 1
fi
i=${BASH_REMATCH[1]}; n=${BASH_REMATCH[2]}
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
set -f
picked=$(printf '%s\n' $names | LC_ALL=C sort -u | awk -v i="$i" -v n="$n" '(NR - i) % n == 0 && NR >= i')
if [ -z "$picked" ]; then echo "::error::slice $slice of these rows selects no model test" >&2; exit 1; fi
printf '^(%s)$\n' "$(printf '%s\n' $picked | paste -sd'|' -)"
