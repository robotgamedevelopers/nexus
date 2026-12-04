#!/usr/bin/env bash
# cmake/tiers.cmake against its planted cases (tests/ci/tiers): the good table puts each test in exactly one tier, as
# planted, and a table naming a missing test, a tier that is neither, two rows for one test, or a short row each fails
# the configure. tier_pr_build makes what the tier_pr tests need and nothing the nightly's alone need, test-targets.txt
# names what every test runs, and a test whose program is a build-tree file no target makes fails the configure.
# tier_pr_build_window makes what the window's tier_pr tests need but for the nexus program, and
# tier_pr_build_window_program makes the nexus program they run. Exits 1 if any case comes out
# otherwise. Run from the repository's root.
set -uo pipefail
here=$(pwd)
work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/tiers.XXXXXX")
trap 'rm -rf "$work"' EXIT
bad=0
names() { ctest --test-dir "$work/good" -N "$@" | sed -n 's/^ *Test *#[0-9]*: //p' | sort | tr '\n' ' '; }
if cmake -S "$here/tests/ci/tiers" -B "$work/good" "-DNEXUS_TIERS_TABLE=$here/tests/ci/tiers/tables/good.txt" > "$work/out" 2>&1; then
  pr=$(names -L '^tier_pr$')
  nightly=$(names -L '^tier_nightly$')
  all=$(names)
  both=$(names -L '^tier_pr$' -L '^tier_nightly$')
  for check in "tier_pr|$pr|fast_unit happy_path window_shot window_unit " \
               "tier_nightly|$nightly|functional_one no_label slow_unit " \
               "every test|$all|fast_unit functional_one happy_path no_label slow_unit window_shot window_unit " \
               "both tiers|$both|"; do
    IFS='|' read -r what got want <<< "$check"
    if [ "$got" = "$want" ]; then
      echo "tiers.cmake, the good table, $what: ${got:-none}, as planted"
    else
      echo "::error title=tiers.cmake self-test::the good table's $what came out '${got}', not '${want}'"
      bad=1
    fi
  done
  if cmake --build "$work/good" --target tier_pr_build > "$work/out" 2>&1 && [ -f "$work/good/pr_tool.made" ] &&
      [ ! -e "$work/good/nightly_tool.made" ]; then
    echo "tiers.cmake, tier_pr_build: made the tier_pr test's pr_tool and not the nightly's nightly_tool, as planted"
  else
    echo "::error title=tiers.cmake self-test::tier_pr_build did not make pr_tool alone"
    cat "$work/out"
    bad=1
  fi
  # The window's: the job that builds tier_pr_build_window builds no nexus program, which links the whole server
  # (tier_pr_build above made every tier_pr target, so their marks go first).
  rm -f "$work/good/window_tool.made" "$work/good/nexus.made"
  if cmake --build "$work/good" --target tier_pr_build_window > "$work/out" 2>&1 && [ -f "$work/good/window_tool.made" ] &&
      [ ! -e "$work/good/nexus.made" ]; then
    echo "tiers.cmake, tier_pr_build_window: made window_tool and not the nexus program, as planted"
  else
    echo "::error title=tiers.cmake self-test::tier_pr_build_window did not make window_tool alone (nexus.made: $([ -e "$work/good/nexus.made" ] && echo made || echo none))"
    cat "$work/out"
    bad=1
  fi
  if cmake --build "$work/good" --target tier_pr_build_window_program > "$work/out" 2>&1 && [ -f "$work/good/nexus.made" ]; then
    echo "tiers.cmake, tier_pr_build_window_program: made the nexus program, as planted"
  else
    echo "::error title=tiers.cmake self-test::tier_pr_build_window_program did not make the nexus program"
    cat "$work/out"
    bad=1
  fi
  # test-targets.txt names every test with the targets it runs, whatever its tier (.github/build-tests.sh reads it).
  got=$(sort "$work/good/test-targets.txt" | tr '\n' '|')
  want="fast_unit|functional_one nightly_tool|happy_path pr_tool|no_label|slow_unit|window_shot nexus|window_unit window_tool|"
  if [ "$got" = "$want" ]; then
    echo "tiers.cmake, test-targets.txt: every test with the targets it runs, as planted"
  else
    echo "::error title=tiers.cmake self-test::test-targets.txt came out '$got', not '$want'"
    bad=1
  fi
else
  echo "::error title=tiers.cmake self-test::the good table failed the configure"
  cat "$work/out"
  bad=1
fi
for table in missing bad-tier twice short; do
  if cmake -S "$here/tests/ci/tiers" -B "$work/$table" "-DNEXUS_TIERS_TABLE=$here/tests/ci/tiers/tables/$table.txt" > "$work/out" 2>&1; then
    echo "::error title=tiers.cmake self-test::the $table table configured; it should fail"
    bad=1
  else
    echo "tiers.cmake, the $table table: the configure fails, as planted ($(grep -m1 -o 'tests/tiers.txt.*\|.*already has a tier.*' "$work/out" | head -1))"
  fi
done
if cmake -S "$here/tests/ci/tiers" -B "$work/unbuilt" "-DNEXUS_TIERS_TABLE=$here/tests/ci/tiers/tables/good.txt" \
    -DPLANTED_UNBUILT=ON > "$work/out" 2>&1; then
  echo "::error title=tiers.cmake self-test::a tier_pr test running a file no target makes configured; it should fail"
  bad=1
else
  echo "tiers.cmake, a tier_pr test running a file no target makes: the configure fails, as planted ($(grep -m1 -o 'unbuilt_unit is a test.*' "$work/out" | head -1))"
fi
exit "$bad"
