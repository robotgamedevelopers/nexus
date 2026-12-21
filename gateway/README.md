# Nexus travel link

Use the v2 **text-client** with a paired v2 server when you only need a prompt and the finished reply. Studio runs the driver and stores the conversation. The travelling machine can disconnect. This is a terminal path for one existing session and one paired client. It is separate from the desktop's local IPC connection. The older `ssp-client` command runs a test scenario that changes fixture data.

**Upgrade both endpoints together.** Link protocol 2 adds four bytes to each packet. The relay still forwards opaque packets. An older engine cannot read the new format. Keep the epoch file and its adjacent `.highwater` record together. When one record goes back in time the other preserves the latest counters. After a full directory restore, provision a fresh pairing before reconnecting. A restored pair of records cannot establish the latest receive state.

## Routes

The engine prefers direct SSP over UDP, including UDP carried by an existing tailnet. When a configured direct path fails to receive a valid packet for 1.5 seconds at startup or 8 seconds after connection, the engine tries the local gateway on the next transmission. A local send error can trigger it sooner. While relayed, the engine also tries direct delivery every 30 seconds when an address is available. A fresh authenticated response selects the working path. Direct probes reuse the address resolved at startup.

Each gateway endpoint dials outward to the same relay. Studio stays available. The window gateway waits for local traffic and closes its relay connections after 30 seconds of local silence while continuing to listen locally. No public listener is needed at home. The relay forwards opaque SSP datagrams between two pinned client certificates. It sees timing and sizes. It has no SSP key and accepts no destination from the network.

* Three independent TLS connections per endpoint are attempted by default. Use `-lanes 1` to cap an endpoint at one, or set a limit up to four. The two endpoints can have different limits.
* Each connection tries WebSocket over TLS first. If the upgrade is unavailable, HTTPS POST exchanges carry both directions over one persistent connection. An HTTP 401 or 403 stops this fallback. An empty poll waits up to 750 ms. A network must permit the relay and mutual TLS.
* Available connections draw packets from a shared bounded queue. A stalled lane can delay packets it already took. Other lanes can continue. SSP handles loss, ordering, and retransmission. Packets expire after five seconds. A full queue accepts a new packet if its oldest packet has expired. Otherwise it drops the arrival. There is no multi-hop routing.

Packet framing uses `readPacket` and `unpack` from [RocketNet's gateway](https://github.com/mas-bandwidth/rocketnet/blob/ded779ec83e02f2d5d9a9606c8fc7c4ee846918f/proxy/gateway.go) under AGPLv3. The outbound Studio endpoint replaces RocketNet's fixed UDP game destination.

## Prepare before travelling

Build the matching `nexus-engine` on each host and run `go build -o nexus-gateway .` in this directory with Go 1.26. Use a dedicated relay with a hostname that matches its server certificate. Provision a CA bundle, distinct Studio and window client certificates and their own private keys through the existing trusted installation process. Keep private keys owner-only. The relay needs both public client leaf certificates. Give each endpoint only its own key. The names below are examples.

On the relay, run

```sh
./nexus-gateway -mode relay -relay :443 -ca clients.pem \
  -cert relay.pem -key relay.key -studio-cert studio.pem -window-cert window.pem
```

Use a **separate v2 test state directory** on Studio with a configured roster, driver launch configuration and active local session. Never open a running server's store in a second process. Substitute the intended session ID, Studio's own tailnet address and the correct source root. These commands run for the specified duration. Allow enough time for the trip.

```sh
nexus-engine ssp-server --state-dir "$studio_state" --repo-root "$source" \
  --bind "$studio_ip" --port 40200 --ready-file "$private_dir/pair" \
  --text-session 1 --max-ms 43200000
```

In another terminal on Studio, run

```sh
./nexus-gateway -mode studio -relay relay.example.org:443 -ca servers.pem \
  -cert studio.pem -key studio.key -server "$studio_ip:40200"
```

Transfer the 0600 pairing file privately to the travelling machine before departure. It contains the SSP key. Keep it off the relay and out of logs. Preserve the client state directory and epoch files between invocations. Use one client process at a time. On the travelling machine, run

```sh
./nexus-gateway -mode window -relay relay.example.org:443 -ca servers.pem \
  -cert window.pem -key window.key -gateway-port 40210
```

The window helper and engine use loopback ports 40210 and 40211. In a second terminal, run the following and type one plain text prompt on standard input.

```sh
nexus-engine text-client --state-dir "$client_state" --repo-root "$source" \
  --connect-file "$private_dir/pair" --host "$studio_ip" \
  --gateway-port 40210 --text-session 1
```

On macOS, the bundled executable also accepts `text-client` as its first argument. Replace `nexus-engine` in the text-client command with `/Applications/Nexus.app/Contents/MacOS/Nexus` if installed there, and omit `--repo-root` when using bundled scripts. This runs in the terminal. The separate gateway process is still required for relay fallback.

Run the same command with `--read-latest` to fetch the latest completed reply without submitting anything. An acceptance means the server recorded the command. If the reply is still pending, the latest finished turn can be an earlier one. A timeout before acceptance can leave delivery uncertain. Check the session before repeating a prompt. The client waits ten minutes by default, configurable with `--max-ms`.

## Paired Mac desktop

Use a dedicated v2 test store with a configured local driver and an existing session. Run one server and one paired window. The desktop pair can read the projected desktop across sessions. Only the session chosen by the server can accept prompts. Give this pair only to the person who can see the entire desktop. The desktop listener has a separate pairing key and does not serve the demo MCP and shutdown endpoints.

On Studio, choose a specific local tailnet address for `studio_ip`. Use absolute state paths outside the running Nexus installation.

```sh
nexus-engine desktop-server --state-dir "$studio_state" --repo-root "$source" \
  --bind "$studio_ip" --port 40200 --ready-file "$private_dir/desktop-pair" \
  --desktop-session 1 --max-ms 43200000
```

Transfer the private pairing file as above. Use a separate, persistent client directory for this pair. It holds the connection records, drafts, pending commands and tab selection. On the Mac, run

```sh
/Applications/Nexus.app/Contents/MacOS/Nexus --remote-window \
  --state-dir "$desktop_client_state" --connect-file "$private_dir/desktop-pair" \
  --host "$studio_ip" --fold-peer-talk
```

Add `--gateway-port 40210` when the two gateway helpers above are running with the Studio endpoint directed to the desktop listener. A development build can use `--repo-root "$source"` on the Mac. For a one-frame check use `--headless --once`. For an interruption test leave the window open. The desktop carries more data than the completed-reply text path.

## What crosses the link

The dedicated text listener syncs the last completed person turn's AI text and a small amount of turn and protocol state. It omits prompt echoes, partial replies, other sessions, peer turns, and image files. Long replies still cost bytes. Use a current v2 session. Older transcripts without origin markers may not distinguish peer turns reliably.

On a regular matched v2 desktop and server, `--fold-peer-talk` opts into folding when hide mode is active. The server filters the window's copy before snapshot and update encoding. Folding preserves the existing exception for a settled question intended to remain visible. Ordinary hide mode removes bus prompts and keeps replies. A window showing the full conversation can still retrieve it. Visibility controls bandwidth. Access control remains separate.

When a window changes to a narrower view the server drops queued superseded transcript updates and sends a replacement snapshot. Frames already handed to the network can still arrive. The window discards old updates during the change. The server skips identical projected transcripts across alternating sessions while they fit in its bounded cache.

## Verify locally

From the repository root, a Unix development host with the pinned Go toolchain can exercise the remote window without touching the host Tailscale service. The second test starts two temporary Tailscale nodes with local control, DERP and STUN. Only the test executable links the test hooks.

```sh
cmake -S . -B build-v2 -DNEXUS_TRAVEL_TAILNET=ON
cmake --build build-v2 --target app_engine_desktop_remote_window_test remote_tailnet_test
ctest --test-dir build-v2 --no-tests=error --output-on-failure \
  -R '^(app_engine_desktop_remote_window_test|remote_tailnet_test)$'
```


Run both outage trials from this directory with Go 1.26, the gateway dependencies already cached and a matching production `nexus-engine` build. Adjust the absolute engine path if needed. Without `NEXUS_TEST_ENGINE`, Go skips both trials.

```sh
export NEXUS_TEST_ENGINE="$PWD/../build/nexus-engine"
GOTOOLCHAIN=local GOPROXY=off go test -race -count=1 -v -run '^TestEngine$' .
```

Each trial launches `ssp-server` and `text-client` from that binary with isolated state and a synthetic provider. All traffic stays on loopback. The provider finishes while the route is down.

* **DirectUDP** drops traffic in both directions for at least nine seconds, then forwards the next client packet from a different UDP port. This simulates a tailnet route disappearing and returning without changing any interfaces or using the gateway.
* **HTTPS** blocks direct UDP and denies the travelling endpoint's WebSocket upgrade. It interrupts that endpoint's single HTTPS lane for at least 2.5 seconds. The test runs the gateway and relay code in process with temporary certificates.

Both trials require the original client process to print the completed reply. A second invocation retrieves it with `--read-latest`. The provider must have received exactly one prompt.

For the full gateway suite, keep the engine path set and run

```sh
GOTOOLCHAIN=local GOPROXY=off go vet ./...
GOTOOLCHAIN=local GOPROXY=off go test -race -count=1 -v .
```
