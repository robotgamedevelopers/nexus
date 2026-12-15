#!/bin/sh
# Prove cases.json is v1's behaviour: run it through main's own nexus-reserve (tools/reserve at 01058c7a) with a fake
# clock. Linux bench only (the run cases need the packaged wall's Landlock check; a stand-in nexus-sandbox answers it
# and runs the command unconfined, which is fine for the fixture's printf commands). Usage:
#   verify.sh <checkout at or after main 01058c7a> [scratch dir]
set -eu
src=$(cd "$1" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
scratch=${2:-$(mktemp -d)}
rm -rf "$scratch/tools"
mkdir -p "$scratch/tools" "$scratch/bin"
cp -R "$src/tools/reserve" "$src/tools/capabilities" "$scratch/tools/"
# The one change: operate's clock (main.go: transition(r, owner, leases, capacity, time.Now())).
grep -q 'transition(r, owner, leases, capacity, time.Now())' "$scratch/tools/reserve/main.go"
sed -i.orig 's/transition(r, owner, leases, capacity, time.Now())/transition(r, owner, leases, capacity, reserveNow())/' \
    "$scratch/tools/reserve/main.go"
cp "$here/parity_fixture_test.go" "$scratch/tools/reserve/"
cat > "$scratch/bin/nexus-sandbox" <<'WALL'
#!/bin/sh
if [ "${1:-}" = check ]; then echo "backend=landlock abi=6"; exit 0; fi
while [ $# -gt 0 ] && [ "$1" != "--" ]; do shift; done
shift
exec "$@"
WALL
chmod 755 "$scratch/bin/nexus-sandbox"
cd "$scratch/tools/reserve"
go test -c -o "$scratch/bin/reserve.test" .
RESERVE_FIXTURE="$here/../cases.json" "$scratch/bin/reserve.test" -test.run TestV1ParityFixture -test.v
