#!/usr/bin/env bash
# Every tool schema Nexus advertises, checked by the validators the harnesses use, so a schema one harness refuses is
# caught before it ships (docs/ci-tiers.md, "Tool schemas"; Emma, 2026-12-01, could not run at all for a lookahead in
# nexus_sprint's pattern). Dumps every tool each driver lists with every binding on (the rpc driver's listings and the
# bus tool's server: drivers/rpc/tool_schemas.py dump; the Claude driver's MCP server: drivers/claude/test/dump-tools.ts),
# then checks each schema:
#
#   tools/schemacheck     the JSON Schema 2020-12 metaschema, the Go MCP SDK's read and resolve rules, every pattern
#                         under RE2 (Go's regexp), the keyword subset every harness shown it accepts, names, required
#   tools/schemacheck/ecma.mjs        every pattern as ECMAScript (u)
#   drivers/rpc/tool_schemas.py patterns   every pattern under Python's re
#
#   bash .github/tool-schemas.sh [--selftest]
#
# Needs PYTHON (a Python with drivers/rpc installed; default python3), node with drivers/claude built (npm run build),
# and a C++ toolchain (cmake builds tools/schemacheck). --selftest plants, in a copy of the rpc dump, a pattern only one engine refuses
# (the lookahead of 2026-11-30, a Python named group, a \p class) and requires each check to refuse its own plant and
# the clean dump to pass. Nothing is started or reached: the listings are data. Run from the repository's root.
set -euo pipefail

python=${PYTHON:-python3}
out=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/tool-schemas.XXXXXX")
trap 'rm -rf "$out"' EXIT

if [ ! -f drivers/claude/dist/test/dump-tools.js ]; then
  echo "::error::drivers/claude is not built (npm ci && npm run build there): no Claude tool listing to check"
  exit 1
fi
"$python" -I drivers/rpc/tool_schemas.py dump > "$out/rpc.json"
node drivers/claude/dist/test/dump-tools.js > "$out/claude.json"
cmake -S tools/schemacheck -B "$out/build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$out/build" --target schemacheck --parallel

check() {
  "$out/build/schemacheck" "$@" && node tools/schemacheck/ecma.mjs "$@" && "$python" -I drivers/rpc/tool_schemas.py patterns "$@"
}

if [ "${1:-}" != --selftest ]; then
  check "$out/rpc.json" "$out/claude.json"
  exit
fi

bad=0
# Each plant, and the one check that alone must refuse it.
for plant in lookahead:schemacheck ecma:ecma python:python; do
  kind=${plant%%:*}
  "$python" -I drivers/rpc/tool_schemas.py plant "$out/rpc.json" "$out/$kind.json" "$kind"
  case ${plant#*:} in
    schemacheck) cmd=("$out/build/schemacheck" "$out/$kind.json") ;;
    ecma) cmd=(node tools/schemacheck/ecma.mjs "$out/$kind.json") ;;
    python) cmd=("$python" -I drivers/rpc/tool_schemas.py patterns "$out/$kind.json") ;;
  esac
  if "${cmd[@]}" > "$out/said" 2>&1; then
    echo "::error title=tool-schemas self-test::the ${plant#*:} check took the planted $kind pattern"
    bad=1
  else
    echo "the ${plant#*:} check refused the planted $kind pattern, as it should: $(grep -m1 nexus_sprint "$out/said")"
  fi
done
if ! check "$out/rpc.json" "$out/claude.json" > "$out/said" 2>&1; then
  cat "$out/said"
  echo "::error title=tool-schemas self-test::the clean dumps were refused"
  bad=1
fi
exit "$bad"
