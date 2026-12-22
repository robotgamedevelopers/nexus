#!/bin/sh
# One run of the Prax window tracer on the bench Mac (THROWAWAY). From the working folder that holds src/, build-v1/ and
# build-v2/:   sh src/tracer/prax_window/run/run.sh NAME repo|stream [WxH@S] [extra NAME=value environment ...]
#
# It makes a fresh state directory with one AI over a stand-in vendor CLI (repo: the fixture v2's desktop tests run,
# unchanged; stream: the tracer's streaming copy of it), starts v2's launcher inside the logged-in desktop session as a
# LaunchAgent of its own (the window needs the GUI session; an ssh session has none), waits for the tracer to say DONE,
# and removes the agent. It uses no sudo, installs nothing, and touches nothing outside its run directory.
set -eu
here=$(pwd)
name=$1
fixture=$2
size=${3:-}
[ $# -ge 3 ] && shift 3 || shift 2
run="$here/runs/$name"
state="$run/state"
label="ai.robotgamedevelopers.rowan.window-tracer-gpu"
plist="$run/$label.plist"
python=/usr/bin/python3
nexus="$here/build-v2/Nexus.app/Contents/MacOS/Nexus"
dylib="$here/build-v1/tracer/prax_window/prax_window_tracer.dylib"
wait_s=${TRACER_WAIT_S:-150}

rm -rf "$run"
mkdir -p "$state/nexus-config" "$state/accounts/claude-fixture" "$run/out"

case "$fixture" in
repo)
    ai=claude-seat
    prompt="claude first turn"      # the one prompt the repository's fixture answers
    source="$here/src/app/tests/desktop_dual_claude_fixture.py"
    ;;
stream)
    ai=claude-seat
    prompt=${TRACER_PROMPT:-"Please stream a reply with Markdown, emoji 🚀 and 日本語."}
    source="$here/src/tracer/prax_window/run/fake_claude_stream.py"
    ;;
*)
    echo "usage: run.sh NAME repo|stream [WxH@S]" >&2
    exit 2
    ;;
esac
# As app/tests/engine_desktop_dual_provider_test.cpp installs it: the fixture with an absolute, isolated interpreter.
{ printf '#!%s -I\n' "$python"; tail -n +2 "$source"; } > "$state/nexus-config/claude-fixture.py"
chmod 700 "$state/nexus-config/claude-fixture.py"
printf '%s' '{"version":3,"owner":"pat","accounts":[{"name":"claude-fixture","provider":"claude","billing":"subscription"}]}' > "$state/nexus-config/accounts.json"
printf '{"version":2,"ais":[{"name":"%s","accounts":["claude-fixture"],"admin":true}]}' "$ai" > "$state/nexus-config/ais.json"
printf '{"version":1,"binaries":{"claude":"%s"}}' "$state/nexus-config/claude-fixture.py" > "$state/nexus-config/driver-launch.json"

# TRACER_STOCK=1: v2's own window (no --window-dylib), for a baseline of memory and startup; it says no DONE, so the
# run ends at the wait.
window_module="        <string>--window-dylib</string><string>$dylib</string>"
[ "${TRACER_STOCK:-}" = 1 ] && window_module=""
extra=""
for pair in "$@"; do
    extra="$extra        <key>${pair%%=*}</key><string>${pair#*=}</string>
"
done
cat > "$plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key><string>$label</string>
    <key>ProgramArguments</key>
    <array>
        <string>$nexus</string>
        <string>--no-overlay</string>
        <string>--state-dir</string><string>$state</string>
$window_module
    </array>
    <key>EnvironmentVariables</key>
    <dict>
        <key>NEXUS_TRACER_OUT</key><string>$run/out</string>
        <key>NEXUS_TRACER_PROMPT</key><string>$prompt</string>
        <key>NEXUS_TRACER_SIZE</key><string>$size</string>
$extra    </dict>
    <key>StandardOutPath</key><string>$run/stdout.log</string>
    <key>StandardErrorPath</key><string>$run/stderr.log</string>
    <key>RunAtLoad</key><true/>
    <key>KeepAlive</key><false/>
    <key>ProcessType</key><string>Interactive</string>
    <key>LimitLoadToSessionType</key><string>Aqua</string>
</dict>
</plist>
PLIST

uid=$(id -u)
# A run of mine left behind (a run that was interrupted) is removed first; nobody else has this label.
launchctl bootout "gui/$uid/$label" 2>/dev/null || true
started=$(date +%s)
perl -MTime::HiRes -e 'printf("launch epoch-ms %d\n", Time::HiRes::time() * 1000)' > "$run/launch.txt"
launchctl bootstrap "gui/$uid" "$plist"
echo "run $name: started in gui/$uid; waiting up to ${wait_s}s for $run/out/DONE"
ended=timeout
while [ $(( $(date +%s) - started )) -lt "$wait_s" ]; do
    if [ -f "$run/out/DONE" ]; then ended=done; break; fi
    # Not in the first seconds: straight after the bootstrap the agent can still be "spawn scheduled", not yet running
    # (three runs in a row ended "exited after 0s" that way, with the app in fact starting).
    if [ $(( $(date +%s) - started )) -ge 3 ] &&
        ! launchctl print "gui/$uid/$label" 2>/dev/null | grep -q "state = running"; then ended=exited; break; fi
    sleep 1
done
echo "run $name: $ended after $(( $(date +%s) - started ))s"
# The three processes' memory as the system counts it, while they are still up (resident KB).
ps -axo pid=,ppid=,rss=,command= | grep -F "$state" | grep -v grep > "$run/processes.txt" || true
launchctl print "gui/$uid/$label" > "$run/launchctl-print.txt" 2>&1 || true
launchctl bootout "gui/$uid/$label" 2>/dev/null || true
sleep 2
# Nothing of this run may be left: each process whose command line names this run's state directory, by its own pid.
left=$(ps -axo pid=,command= | grep -F "$state" | grep -v grep | awk '{print $1}')
for pid in $left; do
    echo "run $name: process $pid outlived the agent: $(ps -o command= -p "$pid" 2>/dev/null | cut -c1-120); ending it"
    kill "$pid" 2>/dev/null || true
done
[ -n "$left" ] && sleep 1
ps -axo pid=,command= | grep -F "$state" | grep -v grep | sed "s/^/run $name: STILL RUNNING: /" || true
ls -l "$run/out"
echo "--- stderr (first lines)"
head -40 "$run/stderr.log" 2>/dev/null || true
