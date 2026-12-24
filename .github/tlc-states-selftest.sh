#!/usr/bin/env bash
# tlc-states.sh against a planted run that is cut: its shell is killed while a child ignores TERM and goes on writing
# states. clean must end the child, remove the states and leave everything else. Exits 1 if a case comes out otherwise.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tool="$here/tlc-states.sh"
dir=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/tlc-states.XXXXXX")
trap 'bash "$tool" clean "$dir/b" "$dir/group" > /dev/null 2>&1; rm -rf "$dir"' EXIT
bad=0
check() { if [ "$1" = 0 ]; then echo "tlc-states.sh: $2"; else echo "::error title=tlc-states.sh self-test::not so: $2"; bad=1; fi; }
until_true() { for _ in $(seq 1 100); do "$@" && return 0; sleep 0.1; done; return 1; }

bash "$tool" run "$dir/group" bash -c 'exit 7'; [ $? = 7 ]; check $? "run returns the command's exit status"
rm -f "$dir/group"

mkdir -p "$dir/b/app/work/one" "$dir/b/src/states"; touch "$dir/b/app/work/one/trace.tla" "$dir/b/src/states/kept"
cat > "$dir/writer.sh" <<'W'
trap '' TERM
while :; do mkdir -p "$1/states/run"; echo x >> "$1/states/run/MC.st"; sleep 0.02; done
W
bash "$tool" run "$dir/group" bash -c 'bash "$1" "$2"; true' checks "$dir/writer.sh" "$dir/b/app/work/one" &
outer=$!
until_true test -s "$dir/b/app/work/one/states/run/MC.st"; check $? "the planted check writes states"
kill -KILL "$outer" 2>/dev/null; wait "$outer" 2>/dev/null
group=$(cat "$dir/group")
kill -0 -- "-$group" 2>/dev/null; check $? "the check goes on after its step's shell is killed"
bash "$tool" clean "$dir/b" "$dir/group"; check $? "clean ends well"
! kill -0 -- "-$group" 2>/dev/null; check $? "clean ended the check"
[ ! -e "$dir/b/app/work/one/states" ]; check $? "its states are gone"
[ -e "$dir/b/app/work/one/trace.tla" ] && [ -e "$dir/b/src/states/kept" ]; check $? "nothing else is"
bash "$tool" clean "$dir/none"; check $? "clean with no build directory and no group is no error"
exit "$bad"
