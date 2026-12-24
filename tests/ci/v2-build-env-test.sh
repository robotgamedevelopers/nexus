#!/usr/bin/env bash
# v2-build-env.sh keeps a build directory that trusts no source time another job set (ci.yml's runners job).
#
# The case of 2026-12-24 (run 51630137296, app-edges (linux-gcc) on amd-3-1): every job of a runner shares its one
# checkout. app-edges built one branch; a fleet-build job then ran on v2 and gave the sources the times its own directory
# had seen them with, older than app-edges' objects; app-edges next built v2, found a changed header older than those
# objects, and kept them. Here A is app-edges' directory (made by v2-build-env.sh) and B the fleet-build job's.
#
# No real time decides what is built: `date` is a stand-in that gives the planted time, and the build is a stand-in that copies
# header.h to out when header.h is newer, as ninja decides, stamping out with the time it is given.
set -uo pipefail
github=$(cd "$(dirname "$0")/../../.github" && pwd)
work=$(mktemp -d "$PWD/.v2-build-env-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
bad=0
fail() { echo "::error title=v2-build-env.sh self-test::$*"; bad=1; }

mkdir -p "$work/bin" "$work/home"
printf '#!/bin/sh\nexit 0\n' > "$work/bin/cmake"
printf '#!/bin/sh\nexit 0\n' > "$work/bin/ccache"
printf '#!/bin/sh\n[ "$*" = "+%%Y%%m%%d%%H%%M.%%S" ] || { echo "date stand-in: asked for $*" >&2; exit 1; }\necho "$PLANTED_NOW"\n' > "$work/bin/date"
chmod +x "$work"/bin/*

checkout() {  # the checkout moves to content $1, written at time $2
  printf '%s\n' "$1" > "$work/case/repo/header.h"
  touch -t "$2" "$work/case/repo/header.h"
  git -C "$work/case/repo" add -A
  git -C "$work/case/repo" -c user.name=t -c user.email=t@example.invalid commit -q -m "$1"
}
own_b() {  # a fleet-build job's source times, at time $1
  (cd "$work/case/repo" && bash "$github/source-times.sh" own "$work/case/B/.nexus-ci-times" "$1") > /dev/null || fail "own B $1 failed"
}
job_a() {  # a job of A at time $1, with the scripts of directory $2: its environment, then its build
  local env out
  env=$(cd "$work/case/repo" && PATH="$work/bin:$PATH" PLANTED_NOW=$1 HOME="$work/home" RUNNER_ENVIRONMENT=self-hosted \
    RUNNER_NAME=planted RUNNER_WORKSPACE="$work/case" GITHUB_WORKSPACE="$work/case/repo" GITHUB_ENV='' \
    bash "$2/v2-build-env.sh" A 2> "$work/log") || { fail "v2-build-env.sh failed: $(cat "$work/log")"; return; }
  # Its stdout is eval'd: exports and nothing else.
  if printf '%s\n' "$env" | grep -vq '^export '; then fail "stdout holds a line that is no export: $env"; fi
  out=$(eval "$env"; echo "$V2_BUILD")/out
  if [ ! -e "$out" ] || [ "$work/case/repo/header.h" -nt "$out" ]; then
    cp "$work/case/repo/header.h" "$out"
    touch -t "$1" "$out"
    echo built >> "$work/case/builds"
  fi
  holds=$(cat "$out")
}
incident() {  # the steps of the incident, with the scripts of directory $1; leaves what A holds in $holds
  rm -rf "$work/case"
  mkdir -p "$work/case/repo" "$work/case/B"
  git -C "$work/case/repo" init -q
  checkout v2 202601010000.00
  own_b 202601010100.00                 # B sees v2 first
  checkout branch 202601010200.00
  job_a 202601010300.00 "$1"            # A builds the other branch
  checkout v2 202601010400.00
  own_b 202601010500.00                 # B's next job gives v2's header the time B first saw it at: 01:00
  job_a 202601010600.00 "$1"            # A builds v2
}

incident "$github"
if [ "$holds" = v2 ]; then echo "a changed header another job gave an old time: rebuilt, as planted"
else fail "A holds '$holds' after building v2: a stale object was kept"; fi

# Nothing changed since: nothing is rebuilt, whatever times another job set.
before=$(wc -l < "$work/case/builds")
own_b 202601010700.00
job_a 202601010800.00 "$github"
if [ "$(wc -l < "$work/case/builds")" = "$before" ]; then echo "nothing changed: no rebuild, as planted"
else fail "nothing changed, and A built again"; fi

# A branch whose script keeps no source times builds in the same directory between two jobs of this one: its object is
# newer than the time the record holds for v2's header, so the record must not be trusted.
incident "$github"
checkout branch 202601010700.00
sed -e '/source-times\.sh" own/d' -e 's/\$foreign" = 1/$foreign" = never/' "$github/v2-build-env.sh" > "$work/older.sh"
mkdir -p "$work/older" && cp -R "$github/." "$work/older" && cp "$work/older.sh" "$work/older/v2-build-env.sh"
sleep 1                                 # the marker files' own times are real; one file system second apart
job_a 202601010800.00 "$work/older"
if [ "$holds" != branch ]; then fail "the older script's job did not build the branch: A holds '$holds'"; fi
checkout v2 202601010900.00
own_b 202601011000.00
job_a 202601011100.00 "$github"
if [ "$holds" = v2 ]; then echo "after a job that keeps no source times: rebuilt, as planted"
else fail "after a job that keeps no source times, A holds '$holds': its object was kept"; fi

# Reversed witness: the script without its source times leaves the stale object, as on the runner.
cp -R "$github" "$work/without"
sed '/source-times\.sh" own/d' "$github/v2-build-env.sh" > "$work/without/v2-build-env.sh"
if cmp -s "$github/v2-build-env.sh" "$work/without/v2-build-env.sh"; then fail "v2-build-env.sh does not call source-times.sh own"; fi
incident "$work/without"
if [ "$holds" = branch ]; then echo "without source-times.sh own: the stale object is kept, as on the runner (the witness)"
else fail "the witness: A holds '$holds'; the case no longer reproduces the stale build"; fi

# The Windows side cannot run here; it must make the same call.
grep -q '^& \$bash .github/source-times\.sh own' "$github/windows-source-times.ps1" || fail "windows-source-times.ps1 does not call source-times.sh own"
for f in v2-build-dir.ps1 workflows/game-views.yml; do
  grep -Eq '^ *& .*windows-source-times\.ps1"? -Dir' "$github/$f" || fail "$f does not call windows-source-times.ps1"
done

exit "$bad"
