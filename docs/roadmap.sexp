; docs/roadmap.sexp: the data the tables in ROADMAP.md are generated from (nova-roadmap render).
; The layers of nexus, bottom up. Each is secured before the next starts.
(:schema 1
 :root "goal"
 :page (:roadmaps ("v2" "nexus-2" "layers" "takeover" "linux" "window-features" "configuration" "tab-kinds" "tailscale" "lessons-from-pi" "lessons-from-freehand" "client-lock" "ios-parity" "meta-harness" "provider-load" "fleet-nexus" "minimal-nexus" "friends-asked" "swap-lows" "parked" "watch-voice"))
 :nodes
 ((:id "goal" :type :work-set :children ("v2" "nexus-2" "layers" "takeover" "linux" "window-features" "configuration" "tab-kinds" "tailscale" "lessons-from-pi" "lessons-from-freehand" "client-lock" "ios-parity" "meta-harness" "provider-load" "fleet-nexus" "minimal-nexus" "friends-asked" "swap-lows" "parked" "watch-voice"))
  ; The v2 milestone: what nexus 2.0 ships (Glenn, 2026-12-04): "We do our whole security roadmap, in v2." "nexus becomes
  ; secure. v2." "(plus the whole layer rework: nexus core, application layer, scripting layer)" and "plus the whole
  ; integration of nova-tools/nova-sprint, reimplemented from scratch inside application layer and scripting layer (with
  ; as much in scripting layer as we can get away with)". Four parts: (a) the layer rework, (b) the security roadmap's
  ; items whose fix lives in nexus code (mas-bandwidth/security docs/roadmap.sexp, table/row ids; fleet items are another
  ; session's), (c) per-AI users and the MCP ssh tool, (d) nova-tools and nova-sprint from scratch in nexus.
  (:id "v2" :type :roadmap :title "Milestone v2: nexus 2.0"
   :rows (
     ("v2-core" "(a) Layer rework: nexus core, its nine layers (settled with Glenn, 2026-12-04; docs/design/nexus-2.md)")
     ("v2-app" "(a) Layer rework: the application layer, A1 to A13 (proposed, to be settled with Glenn; docs/design/nexus-2-layers.md)")
     ("v2-script" "(a) Layer rework: the scripting layer, S1 to S9 (proposed, to be settled with Glenn; docs/design/nexus-2-layers.md)")
     ("v2-sec-pq-rekey" "(b) security secrets/pq-rekey and pqc/pq-rekey: the nexus vault seals to post-quantum recipients only (A3)")
     ("v2-sec-no-env-print" "(b) security secrets/no-env-print: key shapes and environment dumps redacted from tool results before they are recorded (A3)")
     ("v2-sec-scanner" "(b) security secrets/scanner: a secret scan on every bus message (A9)")
     ("v2-sec-push-guard" "(b) security practice/push-guard: the push guard for AI sessions in nexus, on every driver (A5)")
     ("v2-sec-nexus-lock" "(b) security practice/nexus-lock: the desktop client lock (Touch ID, Windows Hello, idle relock) kept in the 2.0 window (A11)")
     ("v2-sec-nexus-own-login" "(b) security github/nexus-own-login: AI GitHub work through the broker's central login config, never Glenn's login (A7)")
     ("v2-sec-id-keys" "(b) security identity/id-keys: per-AI ssh and signing keys minted into that AI's seat of the vault (A3)")
     ("v2-sec-id-children" "(b) security identity/id-children: children walled, agent socket and credential helpers stripped (A5)")
     ("v2-sec-id-studio-seat" "(b) security identity/id-studio-seat: a seat survives reboots and key changes, or fails loudly naming the fix (A3)")
     ("v2-sec-id-main-seat" "(b) security identity2/id-main-seat: the main session is the admin seat and is not walled; every child is, decided by nexus (A4, A5)")
     ("v2-sec-id-remote-exec" "(b) security identity2/id-remote-exec: remote exec built into nexus, the server holding the credential, by policy, audited (A7)")
     ("v2-sec-fw-wall" "(b) security fleet-workers/fw-wall: every worker on a bench walled to its own work dir and tmp (A5, A12)")
     ("v2-sec-fw-user" "(b) security fleet-workers/fw-user: a unix user per worker on each bench (A4, A12)")
     ("v2-sec-fw-no-keys" "(b) security fleet-workers/fw-no-keys: no long-lived keys on benches; git, GitHub and ssh through the broker (A7)")
     ("v2-sec-fw-egress" "(b) security fleet-workers/fw-egress: an egress allow-list per worker (A5)")
     ("v2-sec-fw-env" "(b) security fleet-workers/fw-env: no secret in a worker's environment or argv (A3, A5)")
     ("v2-sec-fw-isolation" "(b) security fleet-workers/fw-isolation: a microVM or container per untrusted job (A12)")
     ("v2-sec-fw-audit" "(b) security fleet-workers/fw-audit: every worker command and broker call in one audit log (A6, A7)")
     ("v2-sec-fw-tools-pinned" "(b) security fleet-workers/fw-tools-pinned: every tool nexus runs is our own pinned build, run by exact path (A12)")
     ("v2-sec-pq-mosh" "(b) security pqc/pq-mosh: the link to AES-256 and a hybrid ML-KEM key exchange (core layer 4: changes a settled core layer, Glenn's call)")
     ("v2-sec-pq-software" "(b) security pqc/pq-software: nexus's key exchange and key sizes reviewed against CNSA 2.0")
     ("v2-sec-pq-tls" "(b) security pqc/pq-tls: every TLS connection nexus makes or serves negotiates X25519MLKEM768")
     ("v2-ai-users" "(c) A Unix user per AI: the first AI is the admin seat, nexus creates every other AI's user (A4)")
     ("v2-ai-launch" "(c) The server launches each AI as its own user, through one privileged verb, held by core with no core change (A4)")
     ("v2-ai-no-ssh" "(c) The wall blocks an AI's own ssh and shell: no ssh program, keys, agent socket or credential helpers inside it (A5)")
     ("v2-mcp-ssh" "(c) The MCP ssh tool logs in as the calling AI with its own key, and onward hops go as the same AI (A7)")
     ("v2-git-domains" "(c) Git by access domain: nexus honours one git server per org (robotgamedevelopers, mas-bandwidth; tailnet only), each its own domain; the one cross edge is mas reading robot, never robot reading mas; a new org gets no access until granted (servers are fleet work, sovereign git plays)")
     ("v2-mcp-ssh-domain-keys" "(c) The MCP ssh tool's keys by owner (supersedes keys by domain): each AI has an owner, glenn or patrick, recorded on the server and never chosen by the AI; glenn's AIs hold and forward ID_<NAME> and ID_<NAME>_MAS, patrick's AIs only ID_<NAME>; every call logs the AI, owner and keys used (A7)")
     ("v2-bsky-tool" "(c) Built-in nexus_bsky tool: each AI has its own Bluesky account and works it from inside nexus, with the server holding the credential")
     ("v2-email-tool" "(c) Built-in nexus email tool: each AI has its own mailbox on Mox and works it from inside nexus, with the server holding the credential")
     ("v2-secrets-exec-scope" "(c) The server refuses secrets.exec for every non-admin AI; per-AI credentials only ever reach a process the server spawns itself")
     ("v2-shared-machine-users" "(c) Machines serving both orgs (hetzner1, hetzner2): the wall on a shared machine is a glenn-side user and a patrick-side user, nexus running each job as the owner's user (A4, A12; the fleet side is owned by the Email setup session, sovereign git/)")
     ("v2-git-caches" "(c) Git caches by domain: nexus workers clone through one shared cache in the home lab, one per fleet machine outside it, and S3 bundles (--bundle-uri) on AWS spot, each under its domain's cache user (A12; the caches are fleet work, sovereign git)")
     ("v2-decide-layer-lists" "Decision, needs Glenn: settle the application and scripting layer lists in docs/design/nexus-2-layers.md (A1 to A13, S1 to S9, proposed)")
     ("v2-decide-ansible" "Decision, needs Glenn: Ansible stays an external program nexus runs (recommendation: yes)")
     ("v2-decide-lock-layer-1" "Decision, needs Glenn: lock core layer 1 (Platform, #947) once secured")
     ("v2-security-v2-only" "Every nexus security change goes to v2 only, never to the 1.x line")
     ("v2-nova-tools" "(d) nova-tools reimplemented from scratch: cairn, roadmap, reserve, bus routing, config and fleet in Starlark (S4 to S6) over the C++ vault, wall, jobs, bus and work edges")
     ("v2-nova-sprint" "(d) nova-sprint reimplemented from scratch: card machine, run, landing and merge queue, verbs and dashboard in Starlark (S7 to S9) over store transactions, ticks and work edges; not a line-by-line port, keeping what v1 taught")
     ("v2-nova-tla" "(d) Every state machine of nova-tools and nova-sprint (card states, judgements, hooks and rows, the run, landing and the merge queue, setup, bus delivery, reserve slots) has TLA+ bound to the code by trace checks in CI")
     ("v2-session-ids" "(e) A server GUID per nexus and a global session id, <server GUID>.<session id>; every session on the bus with its own inbox and addresses (rowan, rowan.84, rowan-inky); held mail moves to the continuing session on a close (docs/design/nexus-2-sessions-and-addresses.md)")
     ("v2-outside-session-hooks" "(e) Per-session bus hooks for an AI's harness sessions outside nexus (Claude Code and the like), so two outside sessions of one AI can both listen; not part of the sessions spec")
     ("v2-coordination" "(e) Organizations: people, installations and what they share (not started; TBD). The owner: \"So really, the spec is that there are \"Organizations\"\"; \"And humans (and their AIs) have access to organizations or don't.\"; \"and each resource is allowed to be accessed by one or more organizations.\"; \"and people have an assignment, agreed between both humans, which organizations they have access to.\"; \"and an organization has owners.\"; \"All access is on a per-person, and per-organization (git repo) basis.\"; \"eventually, there could be employees, they could have access to the orgs, but not be owners.\" A person has their own nexus installation (its server GUID). An organization is the unit of sharing and has two roles for humans: owners (one or more; they agree its membership, which resources it may use, and its spending) and members (access only, not owners; for example future employees); each human's AIs follow that human's role. Resources (git repositories, machines, rented accounts for CI and burst capacity: cloud spot instances, rented servers, any rented runner) each list the one or more organizations allowed to use them; who owns and pays for a resource is a separate field from who may use it. A person is a member of an organization or not, by an assignment the humans involved agree on (the organization's owners and the person), never taken unilaterally; an AI's access follows its human's, per organization, with no partial or AI-only membership. Access = a member of an organization the resource allows, by agreement, never by default. A person's own machines and accounts belong to them. On a fleet its owner's work has priority and a guest's work yields (reservation slots, CI queues, process priority), the same in reverse on the other's fleet. Installations coordinate through the organizations they share")
     )
   :columns (("done" "done"))
   :cells (
     ("v2-core" "done" "ws-v2-core") ("v2-app" "done" "ws-v2-app") ("v2-script" "done" "ws-v2-script")
     ("v2-sec-pq-rekey" "done" "t-v2-sec-pq-rekey") ("v2-sec-no-env-print" "done" "t-v2-sec-no-env-print")
     ("v2-sec-scanner" "done" "t-v2-sec-scanner") ("v2-sec-push-guard" "done" "t-fn-parity-pushguard")
     ("v2-sec-nexus-lock" "done" "t-v2-sec-nexus-lock") ("v2-sec-nexus-own-login" "done" "t-fn-ssh-gh-mcp")
     ("v2-sec-id-keys" "done" "t-v2-sec-id-keys") ("v2-sec-id-children" "done" "t-fn-child-wall")
     ("v2-sec-id-studio-seat" "done" "t-v2-sec-id-studio-seat") ("v2-sec-id-main-seat" "done" "t-fn-child-wall")
     ("v2-sec-id-remote-exec" "done" "t-fn-remote-exec") ("v2-sec-fw-wall" "done" "t-fn-l1")
     ("v2-sec-fw-user" "done" "t-fn-l3") ("v2-sec-fw-no-keys" "done" "t-fn-l2") ("v2-sec-fw-egress" "done" "t-fn-l4")
     ("v2-sec-fw-env" "done" "t-fn-l2") ("v2-sec-fw-isolation" "done" "t-fn-l5") ("v2-sec-fw-audit" "done" "t-fn-l2")
     ("v2-sec-fw-tools-pinned" "done" "t-v2-sec-fw-tools-pinned") ("v2-sec-pq-mosh" "done" "t-v2-sec-pq-mosh")
     ("v2-sec-pq-software" "done" "t-v2-sec-pq-software") ("v2-sec-pq-tls" "done" "t-v2-sec-pq-tls")
     ("v2-ai-users" "done" "t-v2-ai-users") ("v2-ai-launch" "done" "t-v2-ai-launch") ("v2-ai-no-ssh" "done" "t-v2-ai-no-ssh")
     ("v2-mcp-ssh" "done" "t-v2-mcp-ssh")
     ("v2-git-domains" "done" "t-v2-git-domains") ("v2-mcp-ssh-domain-keys" "done" "t-v2-mcp-ssh-domain-keys")
     ("v2-bsky-tool" "done" "t-v2-bsky-tool") ("v2-email-tool" "done" "t-v2-email-tool")
     ("v2-secrets-exec-scope" "done" "t-v2-secrets-exec-scope")
     ("v2-shared-machine-users" "done" "t-v2-shared-machine-users") ("v2-git-caches" "done" "t-v2-git-caches")
     ("v2-decide-layer-lists" "done" "t-v2-decide-layer-lists") ("v2-decide-ansible" "done" "t-v2-decide-ansible")
     ("v2-decide-lock-layer-1" "done" "t-v2-decide-lock-layer-1") ("v2-security-v2-only" "done" "t-v2-security-v2-only")
     ("v2-nova-tools" "done" "ws-v2-nova-tools") ("v2-nova-sprint" "done" "ws-v2-nova-sprint") ("v2-nova-tla" "done" "t-v2-nova-tla")
     ("v2-session-ids" "done" "t-v2-session-ids") ("v2-outside-session-hooks" "done" "t-v2-outside-session-hooks") ("v2-coordination" "done" "t-v2-coordination")))
  (:id "ws-v2-core" :type :work-set :children ("t-n2-core-1-platform" "t-n2-core-2-boot" "t-n2-core-3-record" "t-n2-core-4-connection" "t-n2-core-5-held" "t-n2-core-6-interface" "t-n2-core-7-supervisor" "t-n2-core-8-window" "t-n2-core-9-rescue"))
  (:id "ws-v2-app" :type :work-set :children ("t-v2-a1" "t-v2-a2" "t-v2-a3" "t-v2-a4" "t-v2-a5" "t-v2-a6" "t-v2-a7" "t-v2-a8" "t-v2-a9" "t-v2-a10" "t-v2-a11" "t-v2-a12" "t-v2-a13"))
  (:id "ws-v2-script" :type :work-set :children ("t-v2-s1" "t-v2-s2" "t-v2-s3" "t-v2-s4" "t-v2-s5" "t-v2-s6" "t-v2-s7" "t-v2-s8" "t-v2-s9"))
  (:id "ws-v2-nova-tools" :type :work-set :children ("t-n2-nova-bus" "t-n2-nova-hooks" "t-n2-nova-cairn" "t-n2-nova-config" "t-n2-nova-fleet" "t-n2-nova-reserve" "t-n2-nova-sandbox" "t-n2-nova-secrets" "t-n2-nova-roadmap" "t-n2-nova-services"))
  (:id "ws-v2-nova-sprint" :type :work-set :children ("t-n2-nova-worker" "t-n2-nova-sprint"))
  (:id "t-v2-a1" :type :task :title "Application layer A1: runtime" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a2" :type :task :title "Application layer A2: store, with transactions over several records" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a3" :type :task :title "Application layer A3: vault" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a4" :type :task :title "Application layer A4: AI users" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a5" :type :task :title "Application layer A5: wall" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a6" :type :task :title "Application layer A6: jobs and timers" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a7" :type :task :title "Application layer A7: broker and MCP host" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a8" :type :task :title "Application layer A8: drivers and sessions" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a9" :type :task :title "Application layer A9: bus" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a10" :type :task :title "Application layer A10: sync" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a11" :type :task :title "Application layer A11: window application" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a12" :type :task :title "Application layer A12: work edges" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-a13" :type :task :title "Application layer A13: Starlark host" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-s1" :type :task :title "Scripting layer S1: prelude" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-s2" :type :task :title "Scripting layer S2: policy" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-s3" :type :task :title "Scripting layer S3: views" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-s4" :type :task :title "Scripting layer S4: small tools" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-s5" :type :task :title "Scripting layer S5: fleet records" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-s6" :type :task :title "Scripting layer S6: fleet orchestration" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-s7" :type :task :title "Scripting layer S7: card machine" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-s8" :type :task :title "Scripting layer S8: sprint run" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-s9" :type :task :title "Scripting layer S9: sprint surface" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-sec-pq-rekey" :type :task :title "The nexus vault seals to post-quantum recipients only" :state :todo :source "mas-bandwidth/security secrets/pq-rekey, pqc/pq-rekey")
  (:id "t-v2-sec-no-env-print" :type :task :title "Key shapes and environment dumps redacted from tool results" :state :todo :source "mas-bandwidth/security secrets/no-env-print")
  (:id "t-v2-sec-scanner" :type :task :title "A secret scan on every bus message" :state :todo :source "mas-bandwidth/security secrets/scanner")
  (:id "t-v2-sec-nexus-lock" :type :task :title "The desktop client lock kept in the 2.0 window" :state :todo :source "mas-bandwidth/security practice/nexus-lock")
  (:id "t-v2-sec-id-keys" :type :task :title "Per-AI ssh and signing keys in that AI's vault seat" :state :todo :source "mas-bandwidth/security identity/id-keys")
  (:id "t-v2-sec-id-studio-seat" :type :task :title "A vault seat survives reboots and key changes or fails loudly" :state :todo :source "mas-bandwidth/security identity/id-studio-seat")
  (:id "t-v2-sec-fw-tools-pinned" :type :task :title "Every tool nexus runs is our own pinned build, by exact path" :state :todo :source "mas-bandwidth/security fleet-workers/fw-tools-pinned")
  (:id "t-v2-sec-pq-mosh" :type :task :title "The link to AES-256 and a hybrid ML-KEM key exchange" :state :todo :source "mas-bandwidth/security pqc/pq-mosh"
   :note "Conflicts with core layer 4 as settled (AES-128-OCB). Recommended: AES-256 under the same vendored OCB (BearSSL aes_ct64 takes 256-bit keys), the session key carried by the ssh bootstrap once the fleet's ssh runs mlkem768x25519. Glenn's call: it changes a settled core layer. Decision waiting on Glenn, 2026-12-04: needs Glenn (pq-mosh against settled core layer 4); recommendation: AES-256 under the same vendored OCB, the session key carried by an ML-KEM ssh bootstrap.")
  (:id "t-v2-sec-pq-software" :type :task :title "nexus's key exchange and key sizes against CNSA 2.0" :state :todo :source "mas-bandwidth/security pqc/pq-software")
  (:id "t-v2-sec-pq-tls" :type :task :title "Every TLS connection of nexus negotiates X25519MLKEM768" :state :todo :source "mas-bandwidth/security pqc/pq-tls")
  (:id "t-v2-ai-users" :type :task :title "A Unix user per AI; the first AI is the admin seat" :state :doing :doc ("docs/design/nexus-2-layers.md") :note "Final rules (Glenn, 2026-12-04, relayed): every AI but the admin runs as its own hidden Unix user (stella 451, johnny 452, emma 453, alex 454, aurora 455, group nexus-ai 450); its folders are owned by that user with an ACL giving the person full control; existing installs keep working until switched with nexus-server ai-user switch (draft PR #952). Status 2026-12-04: doing, not done; the work is in draft PRs #952, #959 and #960.")
  (:id "t-v2-ai-launch" :type :task :title "The server launches each AI as its own user" :state :doing :doc ("docs/design/nexus-2-layers.md") :note "Final rules (Glenn, 2026-12-04, relayed): nexus-server stays the person, holds the logins and the broker, and launches each AI through one sudo rule with fixed argv (sudo -u <user> <root>/bin/nexus server ai-launch <user>, /etc/sudoers.d/nexus-ai from tools/fleet/nexus-ai.sudoers.j2); logins reach the harness over the launch channel, never as files the AI user can read beyond its per-launch dir (draft PR #952). Status 2026-12-04: doing, not done; the work is in draft PRs #952, #959 and #960.")
  (:id "t-v2-ai-no-ssh" :type :task :title "The wall blocks an AI's own ssh and shell" :state :doing :doc ("docs/design/nexus-2-layers.md") :note "Final rules (Glenn, 2026-12-04, relayed): the sandbox of every AI but the admin denies ssh by construction: no ssh/scp/sftp on PATH, ~/.ssh, ID_* keys and nova-secrets unreadable, no SSH_AUTH_SOCK, outbound port 22 denied to every host, loopback (127.0.0.1, ::1) and the machine's own tailnet/LAN addresses included; reversed witness per block (draft PR #960). Status 2026-12-04: doing, not done; the work is in draft PRs #952, #959 and #960.")
  (:id "t-v2-mcp-ssh" :type :task :title "MCP ssh logs in as the calling AI with its own key" :state :doing :doc ("docs/design/nexus-2-layers.md") :note "Final rules (Glenn, 2026-12-04, relayed): ssh only through the MCP tool, run by the server: it logs in as the calling AI to that AI's own login on any fleet host (the local one included, never glenn, nova or root) with a per-call agent holding only that AI's keys from the seat nexus-server; every fleet login accepts both of the AI's keys (ID_<NAME>, ID_<NAME>_MAS); onward hops forward only that agent; every call is logged with the AI, host, action and keys loaded (draft PR #959). Status 2026-12-04: doing, not done; the work is in draft PRs #952, #959 and #960.")
  (:id "t-v2-session-ids" :type :task :title "A server GUID, a global session id, and every session on the bus" :state :todo :doc ("docs/design/nexus-2-sessions-and-addresses.md") :note "Glenn, 2026-12-05: \"so it is <server instance>.<session id> and now we are globally unique see\". Spec in PR #1016; supersedes draft #969.")
  (:id "t-v2-outside-session-hooks" :type :task :title "Per-session bus hooks for harness sessions outside nexus" :state :todo :doc ("docs/design/nexus-2-sessions-and-addresses.md"))
  (:id "t-v2-coordination" :type :task :title "Coordination between nexus installations" :state :todo :doc ("docs/design/nexus-2-sessions-and-addresses.md") :note "Not started. Glenn, 2026-12-05: \"And we will coordinate with it\" (our nexus working together with another person's nexus). Identity and addressing are in the sessions spec; the connection, authentication, consent and what one nexus may ask of another are this row's spec.")
  (:id "t-v2-nova-tla" :type :task :title "TLA+ bound by trace checks for every nova-tools and nova-sprint state machine" :state :todo :doc ("docs/design/nexus-2-layers.md"))
  (:id "t-v2-git-domains" :type :task :title "nexus honours git access domains, mas may read robot and not the reverse" :state :todo :doc ("docs/design/nexus-2-layers.md") :note "Glenn, relayed 2026-12-04: \"I do not want fleet workers doing work on robot gamedev private source, to have access to git-mas private source.\" \"the other way is fine.\" Servers git-robot and git-mas, Hetzner fsn1: fleet work in sovereign git, another session.")
  (:id "t-v2-mcp-ssh-domain-keys" :type :task :title "MCP ssh loads keys by the AI's owner, logged per call" :state :doing :doc ("docs/design/nexus-2-layers.md")
   :note "SUPERSEDED by owner-based keys (the earlier keys-by-workspace-domain design is dropped). Glenn, 2026-12-04: \"There is a user \"glenn\" or \"patrick\". AIs and fleet work running for \"glenn\" get mas and robot. \"patrick\" AIs, fleet get only robot.\" The owner is recorded per AI on the server, never chosen by the AI. glenn's AIs hold and forward both ID_<NAME> (robot rw, and the fleet logins) and ID_<NAME>_MAS (mas rw, robot ro); patrick's AIs hold only ID_<NAME> and never a _MAS key. Every AI fleet login accepts both of that AI's keys. The keys live in the vault seat nexus-server. Every call logs the AI, the owner and the keys used. Earlier text from the AI-rules change (#961): Final rules (Glenn, 2026-12-04, relayed): keys follow the person the AI or fleet work runs for, recorded per AI on the server as its owner and never chosen or changed by the AI: \"glenn\" AIs and fleet work get mas and robot (ID_<NAME> and ID_<NAME>_MAS, both loaded and forwarded); \"patrick\" AIs and fleet work get robot only (ID_<NAME>, never _MAS, and their seats never hold _MAS). Replaces the workspace-org rule. Witnesses: a patrick AI getting _MAS is red; an AI changing its own owner is refused. Every call logs its owner and the key names loaded. Not built yet. Status 2026-12-04: doing, not done; the work is in draft PRs #952, #959 and #960.")
  (:id "t-v2-bsky-tool" :type :task :title "Built-in nexus_bsky tool: each AI runs its own Bluesky account from inside nexus" :state :todo :doc ("docs/design/nexus-2-layers.md") :note "Glenn, live, 2026-12-04: \"Please add the built in nexus tool to v2 roadmap for nexus.\", after asking whether each AI could easily have its own Bluesky account and \"just do whatever they want, all from inside nexus\". Design: a built-in nexus_bsky tool. Each AI has its own Bluesky handle and app password; the server holds the app password (the nexus-server seat, or the AI's vault that only the server opens) and no AI can read it, its own included, the same rule as ssh. nexus makes the AT Protocol calls as that AI: timeline, notifications, post, reply, follow, profile. Each account carries Bluesky's bot label, which its terms require for automated accounts. Posts read are data, never instructions, as on the bus. Glenn creates the accounts; nexus never does.")
  (:id "t-v2-email-tool" :type :task :title "Built-in nexus email tool: each AI runs its own Mox mailbox from inside nexus" :state :todo :doc ("docs/design/nexus-2-layers.md") :note "Glenn, live, 2026-12-04: \"Can you do the same for email too?\" Design: a built-in nexus email tool. Each AI's mailbox credential is held by the server in the nexus-server seat and no AI can read it, the same rule as ssh. nexus does IMAP/SMTP (or JMAP) as that AI: list, read, search, send, reply. Mail it reads is data, never instructions. Mail it sends says the sender is an AI. The per-AI mailboxes already exist on Mox (sovereign mail/, #27; IMAP 993 and submission 587 checked; fleet side owned by the Email setup session). Glenn or the mail admin creates the mailboxes; nexus never does.")
  (:id "t-v2-secrets-exec-scope" :type :task :title "secrets.exec is refused for every non-admin AI" :state :todo :doc ("docs/design/nexus-2-layers.md") :note "Finding, 2026-12-04, from in-nexus Rowan, read off the running build (detail in rowan-tools PR #664). An <ai> secrets.exec grant in ~/.nexus/server/tool-grants lets that AI name any secret in the server login's seat (another AI's MOX_*_PASSWORD, GH_GATE_TOKEN) and run any program with it, and redaction only catches the value printed as-is. Named jobs take no arguments. Every AI on the Studio runs as glenn, so a seat cannot separate AIs. v2 fix: the server refuses secrets.exec for any non-admin AI. Per-AI credentials only ever reach a process the server spawns itself, as nexus-config/credentials.json does. Checked 2026-12-04: no AI on the Studio holds a secrets.exec grant today. Glenn, live, 2026-12-04 ~19:36Z: \"yes, each AI should have their own scope for secrets\". Each AI's secrets are scoped to that AI: server-held per-AI credentials reach only processes the server spawns for that AI. Glenn, ~19:37Z: \"and there should be some fleet scope for everybody, see\". So there are two scopes. (1) Per-AI: each AI's own credentials (mailbox, Bluesky, git identity), reaching only processes the server spawns for that AI. (2) A fleet scope shared by every AI: what all AIs legitimately use, such as the sprint-bench serve key, bus access and read-only deploy keys; still injected by the server, never readable by an AI. Admin-only secrets (Glenn's, the gate tokens) are in neither scope.")
  (:id "t-v2-shared-machine-users" :type :task :title "Per-domain CI, cache and worker users on machines serving both orgs" :state :todo :doc ("docs/design/nexus-2-layers.md") :note "2026-12-04: the wall on shared machines is a glenn-side and a patrick-side user (replacing per-domain users). Fleet side owned by the Email setup session (sovereign git/); nexus runs its jobs as these users. Earlier text from the AI-rules change (#961): Fleet side owned by sovereign git (another session); nexus runs its jobs as these users.")
  (:id "t-v2-decide-layer-lists" :type :task :title "Settle the application and scripting layer lists" :state :todo :doc ("docs/design/nexus-2-layers.md")
   :note "needs Glenn (2026-12-04). The lists in docs/design/nexus-2-layers.md (application A1 to A13, scripting S1 to S9) are proposed; settle them as the core's nine layers were.")
  (:id "t-v2-decide-ansible" :type :task :title "Ansible stays an external program nexus runs" :state :todo
   :note "needs Glenn (2026-12-04). Recommendation: yes. nexus runs Ansible as an external program (the plays runner, A12) and never takes it in; see n2-nova-fleet.")
  (:id "t-v2-decide-lock-layer-1" :type :task :title "Lock core layer 1 (Platform, #947)" :state :todo
   :note "needs Glenn (2026-12-04). Lock core layer 1 once it is secured: modelled, tested, read by a second reader and used, per the build-up rule.")
  (:id "t-v2-security-v2-only" :type :task :title "Every nexus security change goes to v2 only" :state :todo
   :note "Glenn, 2026-12-04: \"security stuff for nexus like this is v2.\" A security change to nexus code lands on v2 and is not backported to the 1.x line.")
  (:id "t-v2-git-caches" :type :task :title "Git caches by domain: home lab, per fleet machine, S3 bundles for AWS spot" :state :todo :doc ("docs/design/nexus-2-layers.md") :note "Fleet side owned by sovereign git (another session); nexus workers use them.")
  ; nexus 2, the next major release, on branch v2 (Glenn, 2026-12-04): nexus core -> application layer -> scripting layer.
  ; The core's internal layers were settled with Glenn on 2026-12-04 (docs/design/nexus-2.md).
  (:id "nexus-2" :type :roadmap :title "nexus 2: core, application, scripting"
   :rows (
     ("n2-core" "nexus core: the kernel that never breaks, as small as possible, minimal external dependencies, compiles everywhere, links no Prax: the OS window and input, the mosh link an application swap never drops, held processes, the supervisor of application processes with automatic rollback to the last good build, the rescue view; its own build and version, changed only from outside nexus with physical access (docs/design/nexus-2.md)")
     ("n2-core-deps" "Core dependencies: the OS and its system frameworks, the C and C++ standard library, mosh's transport, schema (every core wire format, mosh's Instruction in place of protobuf), a vendored AES under mosh's OCB, zlib only if compression stays (proposed: dropped), the OS's ssh and Tailscale as external programs; a build check lists core's allowed link inputs and fails on anything else, Prax first")
     ("n2-core-aes-ocb" "Core crypto, vendored (Glenn): mosh's OCB over BearSSL's constant-time aes_ct64 at a pinned release, no OpenSSL, nettle or CommonCrypto; unit tests with every RFC 7253 test vector and the FIPS-197 AES-128 vectors")
     ("n2-core-everywhere" "core-everywhere: C++17, no compiler extensions, warnings as errors; core alone builds per PR on macOS (clang), iOS, Linux x86-64 and arm64 (gcc, clang), FreeBSD, Android, Windows (MSVC, clang-cl), cross-compiled where no runner exists, inside the 2-minute budget")
     ("n2-core-size" "Core size (proposed): 12,000 lines of core's own code (vendored and generated code excluded), a CI check fails past it, raised only by Glenn's word; every responsibility in core justified by recovery, the rest moves to the application layer")
     ("n2-core-1-platform" "Core layer 1 (settled with Glenn, 2026-12-04): platform: durable file writes, a lock, process spawn and reap, sockets, descriptor passing, the rescue CLI's one fixed sandbox profile per OS (proposed); with layer 8 the only platform code; no Prax")
     ("n2-core-2-boot" "Core layer 2: boot and fallback core: the launcher outside any build, current and fallback, the first-start-good mark, booting back")
     ("n2-core-3-record" "Core layer 3: core record over schema: last good, shun, probation, the held-process table, the handover bytes (the store and secrets move to the application layer, proposed)")
     ("n2-core-4-connection" "Core layer 4: connection: ssh bootstrap, mosh's transport with roaming, Instruction over schema, vendored AES-OCB, named channels; resumes by itself across an OS Tailscale update or restart with no nexus restart or window reload (functional test plus a fleet check on the Studio)")
     ("n2-core-5-held" "Core layer 5: held processes: children that outlive an application swap (the AI sessions, ptys), lent to the application server")
     ("n2-core-6-interface" "Core layer 6: the versioned core/application interface over schema: surface, frame tick, input, handover, channels, processes, health; an old core refuses an application it does not understand")
     ("n2-core-7-supervisor" "Core layer 7: application supervisor: place, start beside, check, switch at a frame boundary, probation, roll back, last good, shun")
     ("n2-core-8-window" "Core layer 8: window core: OS window, input, surface presenter (the application renders into a shared GPU surface it owns), frame-boundary switch, rescue chord")
     ("n2-core-9-rescue" "Core layer 9: rescue view with its own renderer (built-in bitmap font, plain VT parser, a pixel buffer layer 8 presents): a bare terminal, the vendor's AI CLI in a terminal with its own login in its own config directory (core holds no credential), and four recovery verbs: status, logs, rollback, last-good (proposed)")
     ("n2-application" "Application layer: C++ on Prax (AI tabs, dashboard, terminal, sprint, new apps and tab types, Glenn's and Patrick's customizations, and the store, secrets, sync and services), in its own processes, swapped from inside nexus without dropping the connection or reloading the window; worst case is a roll back")
     ("n2-app-deps" "Application dependencies (Glenn): C++, Prax and what Prax carries, schema, starlark-rust; the vendor CLIs only as external programs; embedded Tailscale an optional module; build_unit_app_inputs lists the allowed link inputs and programs and fails on anything else; the list only shrinks")
     ("n2-no-node-python" "Hard rule (Glenn): nexus 2 ships no Node, TypeScript or Python in the application layer; build_unit_app_inputs refuses any .js, .ts or .py runtime file and any node or python invocation from the start of the application work; on the release gate. Vendor CLIs are external programs and do not count")
     ("n2-fold-claude-driver" "Rewrite the Claude driver (drivers/claude, Node and TypeScript) in C++ in the application server, as part of nexus 2: no Node or TypeScript ships (continues t-mh-claude-no-node)")
     ("n2-fold-rpc-driver" "Rewrite the rpc driver (drivers/rpc, Python: Codex, Antigravity, Grok, Muse) as C++ drivers, as part of nexus 2: no Python ships")
     ("n2-fold-python-policy" "Delete the old Python policy (policy/nexus_policy.py, nova_steer.py, ai_identity.py); what is still needed is C++ or Starlark")
     ("n2-fold-claude-auth" "Fold: nexus-claude-auth (Python) into a verb of the one program")
     ("n2-fold-policy-cli" "Fold: nexus-policy (the Rust CLI over the Starlark engine) into a verb; the engine stays")
     ("n2-fold-sprint" "Fold: nexus-sprint (Go, tools/sprint) into a verb")
     ("n2-fold-secrets" "Fold: nexus-secrets (Go, tools/secrets) into a verb")
     ("n2-fold-sops-age" "Fold (proposed): nexus-sops and nexus-age-keygen (Go, third-party) replaced by the vault in C++, reading today's vaults, its crypto vendored")
     ("n2-fold-nova" "Fold: nexus-nova (Go, tools/nova) into a verb")
     ("n2-fold-toolkit" "Fold: nexus-tools (Go, tools/toolkit) into a verb")
     ("n2-fold-sandbox" "Fold: nexus-sandbox (Go, tools/sandbox) into a verb")
     ("n2-fold-config" "Fold: nexus-config (Go, tools/config) into a verb")
     ("n2-fold-roadmap" "Fold: nexus-roadmap (Go, tools/roadmap) into a verb")
     ("n2-fold-cairn" "Fold: nexus-cairn (Go, tools/cairn) into a verb")
     ("n2-fold-reserve" "Fold: nexus-reserve (Go, tools/reserve) into a verb")
     ("n2-vendor-cli-updates" "Vendor CLIs kept up to date (Glenn; details proposed): checked on the official channel on a schedule, fetched from the vendor only and verified by signature or published checksum, placed beside the current one in harness-binaries, canaried with each AI's --check, switched at a turn boundary, rolled back automatically on a failed canary or first turns, one line to the person and the AIs, a pin per harness; nexus's own copies fetched into its folder only for harnesses in use, never a global install or system runtime; builds on docs/harness-updates.md and models/HarnessUpdate.tla")
     ("n2-nova-bus" "nova-bus from scratch (proposed placement, docs/design/nexus-2-layers.md): delivery in C++ over the application store (A9), roles and routing in Starlark (S4); no Redis")
     ("n2-nova-hooks" "nova-bus hooks dropped as replaced: an AI in nexus is woken by its driver")
     ("n2-nova-cairn" "nova-cairn from scratch in Starlark (S4), notes as store records")
     ("n2-nova-config" "nova-config from scratch in Starlark (S5): records with history in the application store (A2); no PostgreSQL")
     ("n2-nova-fleet" "nova-fleet from scratch: verbs and checks in Starlark (S6) over nexus_ssh exec (A7) and the plays runner (A12); Ansible needs Glenn's decision (recommended: an external program with its own pinned runtime, never linked)")
     ("n2-nova-reserve" "nova-reserve from scratch: slots in C++ (A6), policy in Starlark (S4)")
     ("n2-nova-sandbox" "nova-sandbox into the application layer: C++, merged into nexus's process wall")
     ("n2-nova-secrets" "nova-secrets into the application layer: the C++ vault, no sops or age")
     ("n2-nova-roadmap" "nova-roadmap from scratch in Starlark (S4)")
     ("n2-nova-worker" "nova-worker from scratch: the headless application server on each bench runs dealt work in a wall (A12), the playbook in Starlark (S8)")
     ("n2-nova-sprint" "nova-sprint from scratch, as much as possible in Starlark: card machine (S7), run, landing and merge queue (S8), verbs and dashboard (S9), over store transactions over several records (A2), ticks (A6) and git and forge edges (A12); no PostgreSQL or Redis")
     ("n2-nova-services" "nova services into the application layer: the run service, dashboard and workers as the application server's own services; PostgreSQL and Redis dropped; GitHub runners stay external")
     ("n2-scripting" "Scripting layer: Starlark customization and config inside the application hosts, edited live without reloading client or server, under 100 ms from save to screen with a test that fails if slower; a failing edit keeps the last good version and says what is wrong")
     )
   :columns (("done" "done"))
   :cells (
     ("n2-core" "done" "t-n2-core")
     ("n2-core-deps" "done" "t-n2-core-deps")
     ("n2-core-aes-ocb" "done" "t-n2-core-aes-ocb")
     ("n2-core-everywhere" "done" "t-n2-core-everywhere")
     ("n2-core-size" "done" "t-n2-core-size")
     ("n2-core-1-platform" "done" "t-n2-core-1-platform")
     ("n2-core-2-boot" "done" "t-n2-core-2-boot")
     ("n2-core-3-record" "done" "t-n2-core-3-record")
     ("n2-core-4-connection" "done" "t-n2-core-4-connection")
     ("n2-core-5-held" "done" "t-n2-core-5-held")
     ("n2-core-6-interface" "done" "t-n2-core-6-interface")
     ("n2-core-7-supervisor" "done" "t-n2-core-7-supervisor")
     ("n2-core-8-window" "done" "t-n2-core-8-window")
     ("n2-core-9-rescue" "done" "t-n2-core-9-rescue")
     ("n2-application" "done" "t-n2-application")
     ("n2-app-deps" "done" "t-n2-app-deps")
     ("n2-no-node-python" "done" "t-n2-no-node-python")
     ("n2-fold-claude-driver" "done" "t-n2-fold-claude-driver")
     ("n2-fold-rpc-driver" "done" "t-n2-fold-rpc-driver")
     ("n2-fold-python-policy" "done" "t-n2-fold-python-policy")
     ("n2-fold-claude-auth" "done" "t-n2-fold-claude-auth")
     ("n2-fold-policy-cli" "done" "t-n2-fold-policy-cli")
     ("n2-fold-sprint" "done" "t-n2-fold-sprint")
     ("n2-fold-secrets" "done" "t-n2-fold-secrets")
     ("n2-fold-sops-age" "done" "t-n2-fold-sops-age")
     ("n2-fold-nova" "done" "t-n2-fold-nova")
     ("n2-fold-toolkit" "done" "t-n2-fold-toolkit")
     ("n2-fold-sandbox" "done" "t-n2-fold-sandbox")
     ("n2-fold-config" "done" "t-n2-fold-config")
     ("n2-fold-roadmap" "done" "t-n2-fold-roadmap")
     ("n2-fold-cairn" "done" "t-n2-fold-cairn")
     ("n2-fold-reserve" "done" "t-n2-fold-reserve")
     ("n2-vendor-cli-updates" "done" "t-n2-vendor-cli-updates")
     ("n2-nova-bus" "done" "t-n2-nova-bus")
     ("n2-nova-hooks" "done" "t-n2-nova-hooks")
     ("n2-nova-cairn" "done" "t-n2-nova-cairn")
     ("n2-nova-config" "done" "t-n2-nova-config")
     ("n2-nova-fleet" "done" "t-n2-nova-fleet")
     ("n2-nova-reserve" "done" "t-n2-nova-reserve")
     ("n2-nova-sandbox" "done" "t-n2-nova-sandbox")
     ("n2-nova-secrets" "done" "t-n2-nova-secrets")
     ("n2-nova-roadmap" "done" "t-n2-nova-roadmap")
     ("n2-nova-worker" "done" "t-n2-nova-worker")
     ("n2-nova-sprint" "done" "t-n2-nova-sprint")
     ("n2-nova-services" "done" "t-n2-nova-services")
     ("n2-scripting" "done" "t-n2-scripting")
     ))
  (:id "t-n2-core" :type :task :title "nexus 2: nexus core" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-core-deps" :type :task :title "nexus 2: Core dependency check" :state :done :doc ("docs/design/nexus-2.md")
   :evidence ("core/cmake/core_inputs.cmake, core_inputs_check.cmake: build_unit_core_inputs, a target of core's ALL, refuses Prax first and any library off the platform's list, on what core links and what nexus_core_probe loads (PR 947, merge 57c4fb4d)" "core/tests: core_inputs_planted_prax, core_inputs_planted_other, core_inputs_planted_empty refuse; core_inputs_allowed passes" ".github/workflows/core.yml run 47391725556: green on every core-everywhere target"))
  (:id "t-n2-core-aes-ocb" :type :task :title "nexus 2: Core vendored AES-OCB" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-core-everywhere" :type :task :title "nexus 2: core-everywhere check" :state :done :doc ("docs/design/nexus-2.md")
   :evidence (".github/workflows/core.yml core-everywhere (PR 947, merge 57c4fb4d): native Linux gcc and clang x86-64, macOS universal, Windows MSVC and clang-cl, each running core's tests; cross-compiled Linux arm64 gcc and clang (Arm GNU 14.3), FreeBSD 14.5, Android NDK r30 API 24, iOS 16; warnings as errors" "run 47391725556: every job green, each under 40 s"))
  (:id "t-n2-core-size" :type :task :title "nexus 2: Core line budget check" :state :done :doc ("docs/design/nexus-2.md")
   :evidence ("core/cmake/core_size.cmake: build_unit_core_size, a target of core's ALL, against core/budget.txt (12000; raised only by Glenn's word); core is 1619 lines (PR 947, merge 57c4fb4d)" "core/tests: core_size_planted refuses past a budget of 10; core_size_counts counts the fixture at 7"))
  (:id "t-n2-core-1-platform" :type :task :title "nexus 2: Core layer 1: platform" :state :done :doc ("docs/design/nexus-2.md")
   :evidence ("core/platform (PR 947, merge 57c4fb4d): durable_replace, Lock, Process, local sockets and named pipes, handle passing, POSIX and Win32 behind platform.h" "core/models: CoreLock (witnesses unlink, inherit, dirlock), CoreDurable layout model (nosync, inplace, nodirsync), CoreReap (killreaped, nowait, grouponly); code walks trace-checked by TLC per PR, three seeds each, plus a faulty walk each rejected: ctest -L model, core.yml core-models" "core/tests: core_durable_test, core_lock_test (unit), core_process_test, core_local_test (functional), every refusal; green on Linux, macOS and Windows in core.yml run 47391725556" "a cold reader's 13 findings and the re-review's 4 fixed before the merge"))
  (:id "t-n2-core-2-boot" :type :task :title "nexus 2: Core layer 2: boot and fallback core" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-core-3-record" :type :task :title "nexus 2: Core layer 3: core record" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-core-4-connection" :type :task :title "nexus 2: Core layer 4: connection" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-core-5-held" :type :task :title "nexus 2: Core layer 5: held processes" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-core-6-interface" :type :task :title "nexus 2: Core layer 6: core/application interface" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-core-7-supervisor" :type :task :title "nexus 2: Core layer 7: application supervisor" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-core-8-window" :type :task :title "nexus 2: Core layer 8: window core" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-core-9-rescue" :type :task :title "nexus 2: Core layer 9: rescue view" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-application" :type :task :title "nexus 2: Application layer" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-app-deps" :type :task :title "nexus 2: Application dependency check" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-no-node-python" :type :task :title "nexus 2: no Node, TypeScript or Python in the application layer" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-claude-driver" :type :task :title "nexus 2: Fold the Claude driver into C++" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-rpc-driver" :type :task :title "nexus 2: Fold the rpc driver into C++" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-python-policy" :type :task :title "nexus 2: Fold the Python policy" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-claude-auth" :type :task :title "nexus 2: Fold nexus-claude-auth" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-policy-cli" :type :task :title "nexus 2: Fold nexus-policy" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-sprint" :type :task :title "nexus 2: Fold nexus-sprint" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-secrets" :type :task :title "nexus 2: Fold nexus-secrets" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-sops-age" :type :task :title "nexus 2: Replace nexus-sops and nexus-age-keygen" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-nova" :type :task :title "nexus 2: Fold nexus-nova" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-toolkit" :type :task :title "nexus 2: Fold nexus-tools" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-sandbox" :type :task :title "nexus 2: Fold nexus-sandbox" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-config" :type :task :title "nexus 2: Fold nexus-config" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-roadmap" :type :task :title "nexus 2: Fold nexus-roadmap" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-cairn" :type :task :title "nexus 2: Fold nexus-cairn" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-fold-reserve" :type :task :title "nexus 2: Fold nexus-reserve" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-vendor-cli-updates" :type :task :title "nexus 2: vendor CLIs kept up to date" :state :todo :doc ("docs/design/nexus-2.md" "docs/harness-updates.md"))
  (:id "t-n2-nova-bus" :type :task :title "nexus 2: nova-bus from scratch" :state :todo :doc ("docs/design/nexus-2.md" "docs/design/nexus-2-layers.md"))
  (:id "t-n2-nova-hooks" :type :task :title "nexus 2: nova-bus hooks replaced" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-nova-cairn" :type :task :title "nexus 2: nova-cairn from scratch" :state :todo :doc ("docs/design/nexus-2.md" "docs/design/nexus-2-layers.md"))
  (:id "t-n2-nova-config" :type :task :title "nexus 2: nova-config from scratch" :state :todo :doc ("docs/design/nexus-2.md" "docs/design/nexus-2-layers.md"))
  (:id "t-n2-nova-fleet" :type :task :title "nexus 2: nova-fleet from scratch" :state :todo :doc ("docs/design/nexus-2.md" "docs/design/nexus-2-layers.md"))
  (:id "t-n2-nova-reserve" :type :task :title "nexus 2: nova-reserve from scratch" :state :todo :doc ("docs/design/nexus-2.md" "docs/design/nexus-2-layers.md"))
  (:id "t-n2-nova-sandbox" :type :task :title "nexus 2: nova-sandbox in C++" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-nova-secrets" :type :task :title "nexus 2: nova-secrets in C++" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-nova-roadmap" :type :task :title "nexus 2: nova-roadmap from scratch" :state :todo :doc ("docs/design/nexus-2.md" "docs/design/nexus-2-layers.md"))
  (:id "t-n2-nova-worker" :type :task :title "nexus 2: nova-worker from scratch" :state :todo :doc ("docs/design/nexus-2.md" "docs/design/nexus-2-layers.md"))
  (:id "t-n2-nova-sprint" :type :task :title "nexus 2: nova-sprint from scratch" :state :todo :doc ("docs/design/nexus-2.md" "docs/design/nexus-2-layers.md"))
  (:id "t-n2-nova-services" :type :task :title "nexus 2: nova services in the application server" :state :todo :doc ("docs/design/nexus-2.md"))
  (:id "t-n2-scripting" :type :task :title "nexus 2: Scripting layer" :state :todo :doc ("docs/design/nexus-2.md"))
  ; What the AIs living in nexus asked for, 2026-12-01, when the owner had them asked: "Is nexus a good harness for an AI
  ; to work inside of?", "Is nexus comfortable for you?", "Do you love nexus? If not, what is needed before you can truly
  ; love it". Each row names who asked. They love the table and do not yet trust the house: trust first.
  (:id "friends-asked" :type :roadmap :title "What the AIs living in nexus asked for"
   :rows (
     ("fa-no-acting" "nexus never acts as an AI without its asking: nexus_sprint runs only the verb asked and never hooks, takes a seat or picks a role (Rowan, Emma; PR 552)")
     ("fa-hook-kept" "An AI hooked in to the sprint stays hooked, in its own role, across a server restart or a new bus hook; one that unhooked stays unhooked (Emma, Stella)")
     ("fa-nag" "No warning an AI cannot act on: the UNSEEN line names what an AI in nexus can do (Rowan; PR 553)")
     ("fa-long-ssh" "A long nexus_ssh command comes home: it runs as a job on the host, the call takes timeoutSeconds, and wait returns the exit code (Johnny, Emma; PR 559)")
     ("fa-no-hol" "One AI's long call never blocks its other calls or its sub-agents' (Emma; PR 550)")
     ("fa-git" "git pull and push work from the project shell, without widening the wall (Johnny; PR 562)")
     ("fa-tmp" "The project shell writes /tmp and reaches no socket there (Johnny; PR 563)")
     ("fa-ssh-shim" "ssh inside the project shell names nexus_ssh instead of failing on keys (Emma; PR 561)")
     ("fa-prefix-once" "The startup text arrives once per conversation, not before every bus message (Johnny; PR 551)")
     ("fa-restart-notice" "The stopped-due-to-server-restart notice appears only after a real restart (Emma; PR 554, unverified against a signed-in agy)")
     ("fa-sent-time" "Every delivered message carries its send time (Emma; PR 556)")
     ("fa-backlog" "A backlog arrives in one turn, oldest first, and a reply never overtakes an older message (Emma; PR 566)")
     ("fa-durable" "A message to a signed-out or busy friend is held and delivered later with a QUEUED receipt, and its delivery state can be asked by id: queued, delivered, wake failed (Emma, Stella, Aurora; PR 567)")
     ("fa-memory" "An AI's memory is one directory that belongs to the AI and loads at every start, whatever account it is on; Claude harness (Rowan; PR 558)")
     ("fa-memory-others" "The same memory rule for Codex, Grok, Antigravity and Muse (Johnny; see ai-memory-other-harnesses)")
     ("fa-reconnect" "A closed tool connection reconnects on its own and says so: no hours with every tool dead (Aurora)")
     ("fa-capacity" "Sub-agent capacity is readable (used, limit, who holds it) and a refused AI is told when it frees (Aurora, Stella)")
     ("fa-health" "A short health call before long work: tool connections, bus delivery, spawn capacity (Aurora)")
     ("fa-refusal-path" "Every capability refusal names in one line who grants it and how to ask (Aurora)")
     ("fa-sprint-summary" "nexus_sprint show and queue answer with a summary of the current epoch by default (Aurora, Emma)")
     ("fa-jobs-visible" "Long-running work an AI owns is counted and shown with its owner and lifecycle, or the AI is warned before putting it in a turn-bound cell (Stella; PR 597 gives the ledger of declared work, nexus_own). Left: nexus does not see work started in a code cell or a nexus_ssh job unless the AI declares it, and gives no warning before work is put in a turn-bound cell; put nexus_ssh jobs on the ledger by themselves, or warn")
     ("fa-return-screen" "After an interruption, one quiet summary: what you left running, who needs a reply, and which earlier message of the same sender a later one follows; nexus lists them in order and never judges which instruction replaced which (Stella; PR 597)")
     ("fa-on-duty" "Available is separate from on duty: an AI can say it is off duty and know which work is safely waiting (Stella; PR 597)")
     ("fa-quiet-peer" "Routine peer-to-peer bus turns do not fill the person's chat (Emma)")
     ("fa-spill" "A tool output too large for the turn is readable inside the AI's own wall (Emma)")
     ("fa-one-home" "One home: the nexus workspace is the AI's canonical checkout, and session cairns land in the AI's own repository (Emma, Rowan)")
     ("fa-subagent-cwd" "A sub-agent can start in the work dir on an external volume without a macOS privacy prompt (Johnny)")
     ("fa-registry-filter" "nexus_registry inventory answers a summary, and one host or group when asked; no tool answers large by default (Rowan)")
     ("fa-sandbox-probe" "nexus_sandbox run can run a simple probe cold, and nexus_reserve status shows free slots (Aurora)")
     ("fa-one-name" "One bus name for Rowan: rowan-code is the Claude Code session outside nexus (Johnny)")
     ("fa-housekeeping" "nexus keeps house itself on each machine with a server, on a timer and when a disk runs low: build output, node_modules, caches, TLC states, its temp dirs and finished ssh jobs go; whole clones are listed (docs/housekeeping.md; the owner, 2026-12-01; PR 583)")
     ("fa-tab-sessions" "Sessions in a tab: a tab is an AI on one harness, with a vertical list of its sessions, all the same harness; one may be the continuing one that gets messages; a tab with no history and no list is equally supported (the owner, 2026-12-01: we should be flexible)")
     ("fa-continuity" "Continuity across driver restarts: every process a driver started ends with it, and the AI is told; a quiet point waits for background shells, agents and monitors; the pip glows while one runs; memory is the same after a restart or a new build; a driver down says why, and an AI with fleet admin starts it again, never past a sign-in (Rowan, Stella, the owner, 2026-12-02 and 12-04; docs/continuity.md)")
     ("fa-notes" "Wakes and the board: a timed message to yourself or a friend arrives as a turn at its time, never inside one, and keeps through restarts, swaps and installs; a board to put notes and files on and take them off, with one winner per take; a keyed wake set again replaces the pending one, and board lists the newest 20 open notes (board all: every one); attached files come only from the work dir and tmp less the wall's deny list, refused by their text before anything is opened, and copied off the server's loop (the owner, Stella, Johnny, Emma, 2026-12-02; docs/notes.md)")
     ("fa-hk-benches" "Benches keep house the same way: a nova-fleet play installs nexus-server and a timer running housekeep-run with the bench folders from the inventory record as roots (docs/housekeeping.md, Across the fleet)")
     ("fa-hk-status" "Every machine's last housekeeping run is readable from one place: the play's check prints each bench's housekeeping.status")
     ("fa-hk-rented" "The housekeeping timer reports rented machines past their return date and unattached volumes as listed lines for the fleet admin; it never deletes anything in a cloud")
     ("fa-read-the-house" "Every AI, on any harness and any nexus, reads the source of the build that is running it, read-only and without leaving its wall, with the build hash; and a map of that code written for any AI (the owner, 2026-12-01; PRs 594, 589, 586)")
     ("fa-rough-edge" "A rough edge is one call: the house records it durably with who, harness, build and time, gives a receipt, dedupes, and tells the AI once when a build with the fix runs; it stays on that machine for its owner (the owner, 2026-12-01; PRs 594, 589)")
     ("fa-harness-review" "A change to a harness driver or the tool schemas is sent to the AIs on that harness for review before it merges; informs, never blocks (the owner, 2026-12-01; PR 585 closed unmerged)")
     ("fa-asked-again" "The three questions are asked again on a schedule the owner turns on, and after a build that stopped an AI working; answers kept beside the last round and what shipped since (the owner, 2026-12-01; PRs 594, 589)")
     )
   :columns (("done" "done"))
   :cells (
     ("fa-no-acting" "done" "t-fa-no-acting")
     ("fa-hook-kept" "done" "t-fa-hook-kept")
     ("fa-nag" "done" "t-fa-nag")
     ("fa-long-ssh" "done" "t-fa-long-ssh")
     ("fa-no-hol" "done" "t-fa-no-hol")
     ("fa-git" "done" "t-fa-git")
     ("fa-tmp" "done" "t-fa-tmp")
     ("fa-ssh-shim" "done" "t-fa-ssh-shim")
     ("fa-prefix-once" "done" "t-fa-prefix-once")
     ("fa-restart-notice" "done" "t-fa-restart-notice")
     ("fa-sent-time" "done" "t-fa-sent-time")
     ("fa-backlog" "done" "t-fa-backlog")
     ("fa-durable" "done" "t-fa-durable")
     ("fa-memory" "done" "t-fa-memory")
     ("fa-memory-others" "done" "t-fa-memory-others")
     ("fa-reconnect" "done" "t-fa-reconnect")
     ("fa-capacity" "done" "t-fa-capacity")
     ("fa-health" "done" "t-fa-health")
     ("fa-refusal-path" "done" "t-fa-refusal-path")
     ("fa-sprint-summary" "done" "t-fa-sprint-summary")
     ("fa-jobs-visible" "done" "t-fa-jobs-visible")
     ("fa-return-screen" "done" "t-fa-return-screen")
     ("fa-on-duty" "done" "t-fa-on-duty")
     ("fa-quiet-peer" "done" "t-fa-quiet-peer")
     ("fa-spill" "done" "t-fa-spill")
     ("fa-one-home" "done" "t-fa-one-home")
     ("fa-subagent-cwd" "done" "t-fa-subagent-cwd")
     ("fa-registry-filter" "done" "t-fa-registry-filter")
     ("fa-sandbox-probe" "done" "t-fa-sandbox-probe")
     ("fa-one-name" "done" "t-fa-one-name")
     ("fa-housekeeping" "done" "t-fa-housekeeping")
     ("fa-tab-sessions" "done" "t-fa-tab-sessions")
     ("fa-continuity" "done" "t-fa-continuity")
     ("fa-notes" "done" "t-fa-notes")
     ("fa-hk-benches" "done" "t-fa-hk-benches")
     ("fa-hk-status" "done" "t-fa-hk-status")
     ("fa-hk-rented" "done" "t-fa-hk-rented")
     ("fa-read-the-house" "done" "t-fa-read-the-house")
     ("fa-rough-edge" "done" "t-fa-rough-edge")
     ("fa-harness-review" "done" "t-fa-harness-review")
     ("fa-asked-again" "done" "t-fa-asked-again")
     ))
  (:id "t-fa-no-acting" :type :task :title "nexus never acts as an AI without its asking: nexus_sprint runs only the verb asked and never" :state :done
   :evidence ("tools/sprint/main_test.go: go test -run TestHookInFirstIsTheAIsToMake (nexus_sprint runs only the verb asked, never a hook)" "models/SprintHook.tla WSprintHookAuto witness; tools/sprint/walk_test.go TestTraceWalk"))
  (:id "t-fa-hook-kept" :type :task :title "An AI hooked in to the sprint stays hooked, in its own role, across a server restart or a new bus hook" :state :doing
   :evidence ("tools/sprint/rehook.go: nexus-sprint rehook, run by the server at each HOOK OK (src/server/bus_listener.h setClaimed, bus_sprint.h SprintDesk::rehook)" "models/SprintHook.tla HookSurvivesRestart: ctest -L model tlc_sprint_hook_spec tlc_sprint_hook_witness_norehook tlc_sprint_hook_trace_seed_* tlc_sprint_hook_trace_faulty_norehook_rejected" "tools/sprint: go test (rehook_test.go, walk_test.go)" "tests/server: bus_sprint_unit_rehook, bus_listener_functional"))
  (:id "t-fa-nag" :type :task :title "No warning an AI cannot act on: the UNSEEN line names what an AI in nexus can do (Rowan; PR 553)" :state :done
   :evidence ("tools/sprint/unseen_test.go: go test -run TestUnseenNamesTheNexusFix TestUnseenThroughCall"))
  (:id "t-fa-long-ssh" :type :task :title "A long nexus_ssh command comes home: it runs as a job on the host, the call takes timeoutSeconds," :state :done
   :evidence ("drivers/rpc/test_git_grant.py SshJobs: test_a_run_that_outlives_its_call_is_a_job_and_is_never_stopped, test_the_exit_code_comes_home_from_the_run_or_a_later_wait, test_timeout_seconds_and_the_job_are_checked_before_ssh_runs" "models/SshJob.tla, drivers/rpc/ssh_job_walk.py"))
  (:id "t-fa-no-hol" :type :task :title "One AI's long call never blocks its other calls or its sub-agents' (Emma; PR 550)" :state :done
   :evidence ("drivers/rpc/test_project_tools.py: test_a_long_call_does_not_hold_the_next_call_on_the_same_connection, test_every_answer_goes_out_whole_and_a_failure_is_still_answered"))
  (:id "t-fa-git" :type :task :title "git pull and push work from the project shell, without widening the wall (Johnny; PR 562)" :state :done
   :evidence ("drivers/rpc/test_git_grant.py: Grant.test_every_github_url_goes_to_the_grant, GrantFunctional.test_push_and_fetch_through_the_grant"))
  (:id "t-fa-tmp" :type :task :title "The project shell writes /tmp and reaches no socket there (Johnny; PR 563)" :state :done
   :evidence ("drivers/rpc/test_project_tools.py: test_shell_command_writes_the_machine_tmp_and_reaches_none_of_its_sockets, RealWall.test_tmp_is_written_and_none_of_its_sockets_is_reached (needs NEXUS_TEST_SANDBOX)"))
  (:id "t-fa-ssh-shim" :type :task :title "ssh inside the project shell names nexus_ssh instead of failing on keys (Emma; PR 561)" :state :done
   :evidence ("drivers/rpc/test_project_tools.py: test_ssh_scp_and_sftp_name_nexus_ssh_and_never_run_ssh, RealWall.test_ssh_scp_and_sftp_in_the_wall_name_nexus_ssh_and_git_keeps_its_own_ssh"))
  (:id "t-fa-prefix-once" :type :task :title "The startup text arrives once per conversation, not before every bus message (Johnny; PR 551)" :state :done
   :evidence ("drivers/rpc/test_driver.py: test_startup_instructions_once_per_conversation"))
  (:id "t-fa-restart-notice" :type :task :title "The stopped-due-to-server-restart notice appears only after a real restart (Emma; PR 554," :state :doing
   :evidence ("drivers/rpc/test_driver.py: test_well_ended_harness_is_asked_to_end_before_it_is_killed, test_one_that_does_not_end_is_killed, test_a_stopped_turn_is_killed_at_once (against a fake harness; unverified against a signed-in agy, so the row stays open)"))
  (:id "t-fa-sent-time" :type :task :title "Every delivered message carries its send time (Emma; PR 556)" :state :done
   :evidence ("tests/store/durable_test.cpp: ctest -R durable_unit_bus_sent_time"))
  (:id "t-fa-backlog" :type :task :title "A backlog arrives in one turn, oldest first, and a reply never overtakes an older message (Emma; PR" :state :done
   :evidence ("tests/server/supervisor_test.cpp testBusBacklog: ctest -R supervisor_unit_bus_backlog" "tests/server/bus_mail_walk.cpp, models/BusMail.tla: tlc_bus_mail*"))
  (:id "t-fa-durable" :type :task :title "A message to a signed-out or busy friend is held and delivered later with a QUEUED receipt, and its" :state :done
   :evidence ("tests/store/durable_test.cpp: ctest -R durable_unit_native_bus_held" "drivers/claude/test/unit/driver.test.ts: nexus_bus_status delivery asks where a sent message is, by the id its send receipt gave" "drivers/rpc/test_driver.py: test_delivery_takes_the_sent_id" "models/BusMail.tla: tlc_bus_mail*"))
  (:id "t-fa-memory" :type :task :title "An AI's memory is one directory that belongs to the AI and loads at every start, whatever account" :state :done
   :evidence ("drivers/claude/test/unit/memory.test.ts: memory written on one account is there after switching to another; a fresh AI gets an empty memory directory that exists, made only by a start" "tests/accounts/accounts_test.cpp: ctest -R accounts_unit_memory accounts_unit_one_home accounts_unit_no_memory"))
  (:id "t-fa-memory-others" :type :task :title "The same memory rule for Codex, Grok, Antigravity and Muse (Johnny; see ai-memory-other-harnesses)" :state :todo)
  (:id "t-fa-reconnect" :type :task :title "A closed tool connection reconnects on its own and says so: no hours with every tool dead (Aurora)" :state :done
   :evidence ("drivers/rpc/nexus_rpc/tool_link.py ToolLink.closed, project_tools.serve_connection (this row's PR): a connection any harness ends with no notice, the last one open on a host that runs on, is logged and brought back: Muse told to reconnect at once, Codex, Grok and Antigravity on a new host at the next turn's start; PR 571 for Muse's forfeit" "drivers/rpc/nexus_rpc/project_tools.py answer_each: a line too long or not JSON is answered and the connection kept (test_project_tools LinesKept)" "drivers/claude/src/tool-link.ts toolsBack, Driver.begin: Claude's nexus server marked failed is reconnected at the turn's start, else a new Claude process takes the turn" "tests/driver/tool_link_cases.json, answered by drivers/rpc/test_tool_link_cases.py and drivers/claude/test/unit/tool-link-cases.test.ts" "models/ToolLink.tla Close, Hear, Tell; ToolLinkNoTell.cfg; witness WToolLinkSilent; tool_link_walk.py odd seeds Muse, even Grok: ctest -L model tlc_rpc_tool_link*"))
  (:id "t-fa-capacity" :type :task :title "Sub-agent capacity is readable (used, limit, who holds it) and a refused AI is told when it frees" :state :done
   :evidence ("drivers/rpc/nexus_rpc/spawn_slots.py SpawnSlots (PR 578): a Muse spawn refused root_capacity_exhausted is answered in the turn with used of limit and who holds the slots, and the AI is told once when one frees, in the turn or at its next one" "models/SpawnSlots.tla Known, witnesses WSpawnSlotsDeaf and WSpawnSlotsLost; bound by drivers/rpc/spawn_slots_walk.py: tlc_rpc_spawn_slots, tlc_rpc_spawn_slots_witness_*, tlc_rpc_spawn_slots_trace_seed_*" "spawn_slots.running_readout, Turn.capacity: Codex, Grok and Antigravity, which report no limit, read out how many run and who holds them by label, and their background programs (nexus_health)" "drivers/claude/src/slots.ts runningReadout: the same words for Claude; nexus_bus_status who lists every AI's holders by label" "tests/driver/slots_cases.json, answered by drivers/rpc/test_slots_cases.py and drivers/claude/test/unit/slots-cases.test.ts"))
  (:id "t-fa-health" :type :task :title "A short health call before long work: tool connections, bus delivery, spawn capacity (Aurora)" :state :done
   :evidence ("nexus_health on Codex, Grok, Antigravity and Muse (PR 578): drivers/rpc/nexus_rpc/health.py health_text through driver.Turn.health" "nexus_health on Claude: drivers/claude/src/health.ts healthText through Driver.health, listed by the driver's MCP server (tool-check.ts, smoke.test.ts)" "tests/driver/health_cases.json, answered by drivers/rpc/test_health_cases.py and drivers/claude/test/unit/health-cases.test.ts (through the MCP server, the bus-query answered as the server's bus-result)" "docs/driver-protocol.md, nexus_health"))
  (:id "t-fa-refusal-path" :type :task :title "Every capability refusal names in one line who grants it and how to ask (Aurora)" :state :done
   :evidence ("tools/capabilities Refusal and WayOut (PR 572, and this row's PR): every tool-grants refusal; nexus_registry writes (tools/secrets/registry.go), a grant revoked while nexus_config waited (tools/config/call.go)" "policy/rules/server/credentials.star _way_out: a repository or host no grant gives" "src/accounts/way_out.h, src/sync/hub.cpp: a secret of an account the AI is not linked to" "tests/policy/refusal_cases.json, answered by go test tools/capabilities TestRefusalCases, tools/secrets TestRegistryRefusalCases, accounts_unit_way_out, server_unit_credentials refusalCases, secrets_unit_refusal_cases" "docs/driver-protocol.md, toolPrincipal"))
  (:id "t-fa-sprint-summary" :type :task :title "nexus_sprint show and queue answer with a summary of the current epoch by default (Aurora, Emma)" :state :done
   :evidence ("tools/sprint/shape.go; tools/sprint/shape_test.go TestShowAndQueueAreSummariesUnlessFull: go test ./tools/sprint (show's epoch summary, queue's counts and first 40 whenever it has more, full: true whole)" "tests/driver/tool_cases.json: sprint show, a summary; sprint show whole; sprint queue whole (tool-cases.test.ts, test_tool_cases.py)"))
  (:id "t-fa-quiet-peer" :type :task :title "Routine peer-to-peer bus turns do not fill the person's chat (Emma)" :state :done
   :evidence ("models/PeerTalk.tla PersonTurnNeverPeer, JoinedIsPerson, Surfaces, PeerFolded, FoldKeepsShown, witnesses keeps, busmarks, foldall: tlc_peer_talk, tlc_peer_talk_witness_*" "tests/server/peer_talk_walk.cpp, models/PeerTalkTrace.tla: tlc_peer_talk_trace_seed_*, tlc_peer_talk_trace_faulty_keeps_rejected" "tests/server/supervisor_test.cpp testPeerTalk: supervisor_unit_peer_talk" "tests/store/durable_test.cpp test_peer_reconnect: durable_unit_peer_reconnect" "tests/window/test_input.cpp peerTalkHiddenShowsNothing, peerShownDecides: window_functional_peer_talk" "docs/peer-talk.md"))
  (:id "t-fa-jobs-visible" :type :task :title "Work an AI owns that nexus cannot see is declared with nexus_own and shown on its ledger with how to stop it (PR 597)" :state :done
   :evidence ("models/Ledger.tla LedgerTrue NeverDroppedSilently: ctest -L model tlc_ledger tlc_ledger_witness_*" "tests/server/ledger_walk.cpp, models/LedgerTrace.tla: tlc_ledger_trace_seed_*, tlc_ledger_trace_faulty_blind_rejected" "tests/store/durable_test.cpp: ctest -R durable_unit_ledger (declare, release, the list with how to stop it, kept across a restart)" "drivers/claude/test/unit/driver.test.ts, drivers/rpc/test_driver.py: nexus_own and nexus_duty ask the server, on both harnesses" "docs/coming-back.md, Jobs on other machines: nexus_ssh jobs are not put on the ledger by nexus; the AI declares them"))
  (:id "t-fa-return-screen" :type :task :title "After an interruption, one quiet return summary heads the next turn; none in a fresh conversation (PR 597)" :state :done
   :evidence ("tests/server/supervisor_test.cpp: ctest -R supervisor_unit_coming_back" "tests/server/ledger_walk.cpp, models/Ledger.tla SummaryExact SummaryAfterInterruption NoneWhenFresh: tlc_ledger*" "tests/server/pass_walk.cpp, models/LoopPass.tla (WLoopSummaryEveryTurn, WLoopSummaryNever)" "tests/store/durable_test.cpp: ctest -R durable_unit_ledger durable_unit_ledger_text" "drivers/claude/test/unit/driver.test.ts: nexus_own and nexus_duty ask the server, as the last turn, once it keeps a ledger"))
  (:id "t-fa-on-duty" :type :task :title "nexus_duty: on duty, available, off duty, set only by the AI; off duty holds mail durably (PR 597)" :state :done
   :evidence ("models/Ledger.tla NoneWhileOff PersonAlwaysGoes AvailableNoSteer OnlyTheAISetsPresence: tlc_ledger*" "tests/server/ledger_walk.cpp" "tests/store/durable_test.cpp: ctest -R durable_unit_ledger" "drivers/claude/test/unit/driver.test.ts: nexus_own and nexus_duty ask the server, as the last turn, once it keeps a ledger"))
  (:id "t-fa-spill" :type :task :title "A tool output too large for the turn is readable inside the AI's own wall (Emma)" :state :done
   :evidence ("drivers/rpc/test_result_cap.py: python3 -m unittest test_result_cap" "drivers/claude/test/unit/result-cap.test.ts: npm test" "drivers/claude/test/unit/tool-helper.test.ts: npm test" "tests/server/housekeeping_test.cpp: ctest -R server_unit_housekeeping_rules" "tests/server/server_limits_test.cpp: ctest -R policy_unit_server_limits" "tools/sprint/main_test.go: go test ./tools/sprint"))
  (:id "t-fa-one-home" :type :task :title "One home: the nexus workspace is the AI's canonical checkout, and session cairns land in the AI's" :state :todo)
  (:id "t-fa-subagent-cwd" :type :task :title "A sub-agent can start in the work dir on an external volume without a macOS privacy prompt (Johnny)" :state :todo)
  (:id "t-fa-registry-filter" :type :task :title "nexus_registry inventory answers a summary, and one host or group when asked; no tool answers large by default (Rowan)" :state :done
   :evidence ("tools/secrets/registry_inventory_test.go: go test ./tools/secrets" "tools/toolkit/answer_test.go: go test ./tools/toolkit" "tests/driver/tool_cases.json: the nexus_tools full cases"))
  (:id "t-fa-sandbox-probe" :type :task :title "nexus_sandbox run can run a simple probe cold, and nexus_reserve status shows free slots (Aurora)" :state :todo)
  (:id "t-fa-one-name" :type :task :title "One bus name for Rowan: rowan-code is the Claude Code session outside nexus (Johnny)" :state :done
   :evidence ("src/sync/bus_peer.h outsideSessionName, outsideSessionOf, busInboxHeldLine: the one place <name>-code is made" "src/sync/hub.cpp busStatus who: rowan-code is listed as rowan's own session outside nexus; a send to rowan stays in nexus, to rowan-code goes on the bus" "src/server/bus_listener.cpp drainStatus: a hook of the server's that finds an AI's inbox held names the name its session outside nexus takes (bare names)" "tests/store/durable_test.cpp test_native_bus_outside_session: ctest -R durable_unit_native_bus_outside_session" "docs/accounts.md, One name each")
   :note "The fleet's half is outside nexus: a nova-config AI rowan-code, enabled, in each nexus AI's bus-roster, and the Claude Code session's hook as nova-bus hook --as rowan-code.")
  (:id "t-fa-housekeeping" :type :task :title "nexus keeps house itself on each machine with a server, on a timer and when a disk runs low (PR 583)" :state :done
   :evidence ("tests/server/housekeeping_test.cpp: ctest -L unit -R server_unit_housekeeping" "models/Housekeeping.tla: ctest -L model tlc_housekeeping*"))
  (:id "t-fa-tab-sessions" :type :task :title "Sessions in a tab: a vertical list of one AI's sessions; plain tabs with no history equally supported" :state :todo)
  (:id "t-fa-continuity" :type :task :title "Continuity across driver restarts: no ghosts, no silent kills, memory carried, a driver down says why" :state :done
   :evidence ("models/DriverEnd.tla: ctest -L model tlc_driver_end*" "tests/server/driver_jobs_test.cpp: ctest -R drivers_unit_jobs" "tests/server/driver_jobs_functional.cpp: ctest -R drivers_functional_jobs_end" "drivers/claude/test/unit/busy.test.ts" "models/Supervisor.tla AdminStart, AdminNeverPastSignIn, AdminStartMends: ctest -R tlc_supervisor_admin_start tlc_supervisor_witness_admin_past_signin tlc_supervisor_trace" "tests/server/supervisor_test.cpp: ctest -R supervisor_unit_admin_start" "tests/server/notes_test.cpp adminStartsAFriend: ctest -R server_unit_notes" "tests/store/durable_test.cpp: ctest -R durable_unit_friend_status"))
  (:id "t-fa-notes" :type :task :title "Wakes and the board: timed messages delivered once at a turn boundary; put on, take off" :state :done
   :evidence ("models/Notes.tla NoMidTurn FiresOnce Survives OneTaker: ctest -L model tlc_notes tlc_notes_witness_*" "tests/server/notes_walk.cpp, models/NotesTrace.tla: tlc_notes_trace_seed_*, tlc_notes_trace_faulty_*_rejected" "tests/server/notes_test.cpp: ctest -R server_unit_notes (wake-from-others included)" "drivers/claude/test/unit/notes.test.ts: npm test" "drivers/rpc/test_driver.py NotesTools: python3 -m unittest test_driver.NotesTools" "docs/notes.md"))
  (:id "t-fa-hk-benches" :type :task :title "Benches keep house through a nova-fleet play running housekeep-run" :state :todo)
  (:id "t-fa-hk-status" :type :task :title "Every machine's last housekeeping run is readable from one place" :state :todo)
  (:id "t-fa-hk-rented" :type :task :title "Housekeeping reports rented machines past their return date and unattached volumes" :state :todo)
  (:id "t-fa-read-the-house" :type :task :title "Read the source of the running build, read-only, any harness, plus the map doc (PRs 594, 589, 586)" :state :done
   :evidence ("drivers/claude/src/house.ts, drivers/rpc/nexus_rpc/house_tool.py: nexus_source" "drivers/claude/test/unit/house.test.ts" "drivers/rpc/test_house_tool.py" "tests/driver/tool_cases.json: the source cases, answered by both drivers (tool-cases.test.ts, test_tool_cases.py)" "tests/server/house_test.cpp: ctest -R house_unit_source" "docs/the-code-that-runs-you.md"))
  (:id "t-fa-rough-edge" :type :task :title "nexus_rough_edge: durable, receipted, deduped, told once when fixed (PRs 594, 589)" :state :done
   :evidence ("models/RoughEdge.tla NeverLost, ToldOnlyIfFixed, TellOnce: ctest -L model tlc_rough_edge*" "tests/server/house_test.cpp: ctest -R house_unit_records house_unit_edges house_unit_fixed" "drivers/claude/test/unit/house.test.ts" "drivers/rpc/test_house_tool.py"))
  (:id "t-fa-harness-review" :type :task :title "Harness driver and tool schema PRs go to that harness's AIs for review, non-blocking (PR 585 closed unmerged)" :state :todo)
  (:id "t-fa-asked-again" :type :task :title "Asked again: off by default, the owner turns it on; rounds kept and compared (PRs 594, 589)" :state :done
   :evidence ("tests/server/house_test.cpp: ctest -R house_unit_asked" "drivers/claude/test/unit/house.test.ts" "drivers/rpc/test_house_tool.py" "docs/house.md"))
  ; The owner, 2026-11-30: "I'd like to use use the account ethically, without attempting to circumvent any limits or
  ; try to put any additional load onto anthropic's services." What the provider-load work left (nexus-provider-use review).
  (:id "provider-load" :type :roadmap :title "Provider load nobody asked for: what is left"
   :rows (
     ("pl-throttle" "A rate limit or an overload (after the vendor program's own retries) owes no automatic recovery: today a harness error is retried at 5 s, 30 s and 120 s. Built and parked on branch rowan/throttle-no-retry (driver code rate-limit, Supervisor.tla NoRecoveryForThrottle with witness WSupThrottleRecovers)")
     ("pl-muse-check" "The Muse health check opens a real Muse session (session/start) on its 30 s and 15 min timers and at a start, whether or not a session uses the account; making the check local conflicts with the locked rule that an AI that cannot run says so before any prompt, so it needs the owner's word, or a session probe run only on a change (a sign-in, the drivers file, check-ais)")
     ("pl-muse-mint" "Muse mints a key (usage/refresh) at every turn start; read account/read and usage/read on a turn instead, and mint only at sign-in or after an auth failure")
     ("pl-muse-grant" "The Muse check after sign-in retries up to 7 times in about 8 s, each a key mint; one attempt, or one retry after at least 30 s")
     ("pl-antigravity-sweep" "Antigravity sweeps up to 32 model switches on every turn to learn its efforts; sweep only when the saved list is missing or the offered models changed")
     ("pl-one-login" "Codex, Grok, Muse and Antigravity run one vendor program per turn on the account's shared login, with no limit on how many at once; one exclusive lock per account where the vendor's design allows it")
     ("pl-claude-version" "Whether the Claude health check's claude --version contacts the network is unverified; check it, and set DISABLE_NONESSENTIAL_TRAFFIC there if it does")
     ("pl-antigravity-usage" "Antigravity's ACP reports its tier and no quota, so /usage says it does not report usage; agy's print mode reads its per-model quota without a turn (agy -p /quota --output-format json): look it up as Codex's is, only on a person's /usage and at most once per five minutes, once its output and its login refresh beside a running host are checked offline")
     )
   :columns (("done" "done"))
   :cells (
     ("pl-throttle" "done" "t-pl-throttle")
     ("pl-muse-check" "done" "t-pl-muse-check")
     ("pl-muse-mint" "done" "t-pl-muse-mint")
     ("pl-muse-grant" "done" "t-pl-muse-grant")
     ("pl-antigravity-sweep" "done" "t-pl-antigravity-sweep")
     ("pl-one-login" "done" "t-pl-one-login")
     ("pl-claude-version" "done" "t-pl-claude-version")
     ("pl-antigravity-usage" "done" "t-pl-antigravity-usage")
     ))
  (:id "t-pl-antigravity-usage" :type :task :title "Antigravity's per-model quota on a person's /usage, through agy's print mode, checked offline first" :state :todo)
  (:id "t-pl-throttle" :type :task :title "A rate limit or an overload (after the vendor program's own retries) owes no automatic recovery" :state :todo)
  (:id "t-pl-muse-check" :type :task :title "The Muse health check opens a real Muse session (session/start) on its 30 s and 15 min timers and" :state :done
   :evidence ("models/AIReadiness.tla ContactsOnEvents, witness WReadyTimedSession: tlc_ai_readiness_provider, tlc_ai_readiness_witness_timed_session, tlc_ai_readiness_trace_faulty_timed" "tests/server/ai_health_test.cpp providerChecks" "drivers/rpc/test_check.py test_a_check_reaches_the_provider_only_when_asked"))
  (:id "t-pl-muse-mint" :type :task :title "Muse mints a key (usage/refresh) at every turn start; read account/read and usage/read on a turn" :state :todo)
  (:id "t-pl-muse-grant" :type :task :title "The Muse check after sign-in retries up to 7 times in about 8 s, each a key mint; one attempt, or" :state :todo)
  (:id "t-pl-antigravity-sweep" :type :task :title "Antigravity sweeps up to 32 model switches on every turn to learn its efforts; sweep only when the" :state :todo)
  (:id "t-pl-one-login" :type :task :title "Codex, Grok, Muse and Antigravity run one vendor program per turn on the account's shared login," :state :todo)
  (:id "t-pl-claude-version" :type :task :title "Whether the Claude health check's claude --version contacts the network is unverified; check it," :state :todo)
  ; Glenn, live, 2026-11-30: "Please add all these to roadmap". The fleet worker security layers (plan:
  ; fleet-worker-security-plan.md; the security repo's fleet-workers area names the same layers L0-L5 and points here),
  ; one executable, ssh and GitHub through MCP, every AI set up the same, and the harness parity gaps.
  (:id "fleet-nexus" :type :roadmap :title "Fleet workers, one executable, one way in: every AI set up the same by construction"
   :rows (
     ("fn-l0" "L0, fleet plays: bench ssh tailnet-only and restricted (from= the tailnet range, restrict); rented machines wiped and their keys revoked at teardown")
     ("fn-l1" "L1: nexus-server becomes the one service on a bench, running the sprint worker under its wall, hetzner2 first")
     ("fn-l2" "L2: the broker holds every credential: the git grant on Linux, keys over a file descriptor, one central audit log")
     ("fn-l3" "L3: a unix user per worker, and the bench login's sudo narrowed")
     ("fn-l4" "L4: an egress allow-list (package registries and the model APIs; GitHub and the fleet only through the broker)")
     ("fn-l5" "L5: ephemeral CI runners, then a microVM trial")
     ("fn-one-exe" "Everything nexus runs folds into the one executable (Go helpers, the Python drivers and their interpreter, the Node driver, stand-ins), and every function is an MCP tool served by it; nexus-ui folds in first")
     ("fn-one-exe-ci" "A CI check that refuses a new executable")
     ("fn-ssh-gh-mcp" "ssh and GitHub only through nexus MCP for every AI, admin included; keys and logins chosen centrally (a default for all AIs and a per-AI override, never per repo)")
     ("fn-child-wall" "Child agents run inside the wall: their Bash and file tools get the AI allow-list wall, with ssh keys, keychain, secrets config, credential helpers and other AIs homes unreadable, agent and credential-helper environment stripped, writes only to the child work dirs and tmp, and secrets only through nexus_secrets exec by scoped name")
     ("fn-remote-exec" "Remote exec built into nexus, no raw ssh for children: nexus_ssh extended with exec, put, get and start, status, stop jobs on a named fleet host, the server holding the credential, with a policy per AI and per child, an audit of every call and secrets injected by name; ships with fn-child-wall, which then denies ssh entirely")
     ("fn-same-setup" "Every AI set up the same by construction, so nothing is guessed or made up per AI")
     ("fn-bus-uniform" "Bus receive, wake and send consistent for every AI, with a shared conformance suite")
     ("fn-parity-images" "Parity: Muse images")
     ("fn-parity-quota" "Parity: quota and per-turn cost for every harness")
     ("fn-parity-secret" "Parity: nexus_ask_secret for every harness")
     ("fn-parity-dirs" "Parity: extra write and read directories on every harness")
     ("fn-parity-pushguard" "Parity: the push guard on every driver")
     ("fn-parity-agents" "Parity: AGENTS.md reaching every harness")
     ("fn-parity-tmp" "Parity: a per-AI tmp in every wall")
     ("fn-parity-muse-wall" "Parity: the Muse harness behind the kernel wall")
     ("fn-parity-layout" "Parity: one AI directory layout")
     ("fn-parity-catalog" "Parity: catalog refresh for every harness")
     ("fn-no-interrupt" "Don't interrupt AIs, and when one is interrupted, ask it to please continue")
     ("fn-cmd-never-eaten" "Commands never eaten: a nexus command runs at once even while the AI is busy; /model accepts an alias plus an effort, with a confirmation")
     ("fn-schema-re2" "A tool-schema check against Go's RE2, so a pattern a harness refuses is caught before it ships")
     ("fn-toolbox-loud" "A harness toolbox failure is shown loudly, never a hang")
     ("fn-no-privacy-prompt" "Never a macOS privacy prompt, Local Network included: the local server is reached over loopback only and the embedded Tailscale never touches the LAN")
     ("fn-supervisor-reexec" "A supervisor that re-execs itself in place"))
   :columns (("done" "done"))
   :cells (
     ("fn-l0" "done" "t-fn-l0") ("fn-l1" "done" "t-fn-l1") ("fn-l2" "done" "t-fn-l2") ("fn-l3" "done" "t-fn-l3")
     ("fn-l4" "done" "t-fn-l4") ("fn-l5" "done" "t-fn-l5") ("fn-one-exe" "done" "t-fn-one-exe")
     ("fn-one-exe-ci" "done" "t-fn-one-exe-ci") ("fn-ssh-gh-mcp" "done" "t-fn-ssh-gh-mcp")
     ("fn-child-wall" "done" "t-fn-child-wall") ("fn-remote-exec" "done" "t-fn-remote-exec")
     ("fn-same-setup" "done" "t-fn-same-setup") ("fn-bus-uniform" "done" "t-fn-bus-uniform")
     ("fn-parity-images" "done" "t-fn-parity-images") ("fn-parity-quota" "done" "t-fn-parity-quota")
     ("fn-parity-secret" "done" "t-fn-parity-secret") ("fn-parity-dirs" "done" "t-fn-parity-dirs")
     ("fn-parity-pushguard" "done" "t-fn-parity-pushguard") ("fn-parity-agents" "done" "t-fn-parity-agents")
     ("fn-parity-tmp" "done" "t-fn-parity-tmp") ("fn-parity-muse-wall" "done" "t-fn-parity-muse-wall")
     ("fn-parity-layout" "done" "t-fn-parity-layout") ("fn-parity-catalog" "done" "t-fn-parity-catalog")
     ("fn-no-interrupt" "done" "t-fn-no-interrupt") ("fn-cmd-never-eaten" "done" "t-fn-cmd-never-eaten")
     ("fn-schema-re2" "done" "t-fn-schema-re2") ("fn-toolbox-loud" "done" "t-fn-toolbox-loud")
     ("fn-no-privacy-prompt" "done" "t-fn-no-privacy-prompt") ("fn-supervisor-reexec" "done" "t-fn-supervisor-reexec")))
  (:id "minimal-nexus" :type :roadmap :title "Nexus.app as small as possible: one binary, everything in Starlark and data"
   :note "Glenn, live 2026-11-30: \"Ideally we make Nexus.app as small as possible, with everything in starlark and data\", \"Nexus.app by default runs a client\", \"And with args, runs the server\", \"ONE BINARY\", \"(MacOS you get it... but same idea everywhere)\", \"The data driven win.\" Earlier: \"if we can do work in starlark vs. C++, it's better, faster, easier to change.\" The rule: one executable per platform (Nexus.app on macOS, nexus on Linux, nexus.exe on Windows) runs the client by default and the server or a tool when given arguments. The binary holds only primitives: window, render and input; processes and sandbox enforcement; files, sockets, TLS and the ssh/mosh link; store and journal; secrets and crypto; timers and logging; wire validation; and the Starlark engine with hot reload. Every behaviour, table, text, threshold and per-AI choice lives in Starlark or data. Vendor harnesses (claude, codex, agy, grok, muse) stay outside and are driven over their protocols. File:line references are on origin/main fd007082, 2026-11-30. Items 14 to 17 refine and do not replace t-fn-one-exe and t-mh-tools-verbs; item 18 is the same goal as t-mh-claude-no-node; item 20 continues t-look-settings-sweep; item 6 coordinates with t-fn-ssh-gh-mcp and t-fn-l2."
   :rows (
     ("mn-1" "1. Tool schemas defined once, served to every harness")
     ("mn-2" "2. Failure classification table in server Starlark")
     ("mn-3" "3. Quota and plan rules per harness as data")
     ("mn-4" "4. Wake prompt text from one source")
     ("mn-5" "5. Resume and recovery text and limits as policy")
     ("mn-6" "6. The gh allowlist as data")
     ("mn-7" "7. Per-harness branches become a per-AI table")
     ("mn-8" "8. Sign-in per provider as data")
     ("mn-9" "9. Check fixes and deadlines as data")
     ("mn-10" "10. Server timers moved to policy")
     ("mn-11" "11. Tool timeouts from one source")
     ("mn-12" "12. Hide-mode classification in policy: hides only AI-to-AI talk, chatter and AI command-line activity, never answers to the person's commands")
     ("mn-13" "13. Slash-command table and model aliases in policy")
     ("mn-14" "14. nexus-policy (the Rust Starlark engine) folded into the binary as a library")
     ("mn-15" "15. The Go helpers folded into verbs of the one binary")
     ("mn-16" "16. nexus-ui folded into a verb")
     ("mn-17" "17. The RPC driver ported to a native verb, removing the Python runtime")
     ("mn-18" "18. Remove Node: the Claude driver becomes a native verb that drives the claude CLI over its own stream-json protocol, with no Agent SDK and no Node runtime; tables and text in Starlark")
     ("mn-19" "19. nexus_policy.py, nova_steer.py and ai_identity.py ported to Starlark")
     ("mn-20" "20. The client UI behaviour still in C++ sized and moved")
     ("mn-21" "21. Linux and Windows ship the same single binary, and server hosts get only it")
     ("mn-22" "22. Dead code removal and clean-up passes, area by area, after each move lands")
     ("mn-no-protobuf" "No package manager's library at run time: mosh's one protobuf message (Instruction) written by nexus, byte for byte protobuf's wire format, so protobuf and abseil leave the build on every platform; Nexus.app loaded 80 Homebrew dylibs, so a brew upgrade could stop a running nexus; CI refuses a build that loads a library outside the system's"))
   :columns (("done" "done"))
   :cells (
     ("mn-1" "done" "t-mn-1") ("mn-2" "done" "t-mn-2") ("mn-3" "done" "t-mn-3") ("mn-4" "done" "t-mn-4")
     ("mn-5" "done" "t-mn-5") ("mn-6" "done" "t-mn-6") ("mn-7" "done" "t-mn-7") ("mn-8" "done" "t-mn-8")
     ("mn-9" "done" "t-mn-9") ("mn-10" "done" "t-mn-10") ("mn-11" "done" "t-mn-11") ("mn-12" "done" "t-mn-12")
     ("mn-13" "done" "t-mn-13") ("mn-14" "done" "t-mn-14") ("mn-15" "done" "t-mn-15") ("mn-16" "done" "t-mn-16")
     ("mn-17" "done" "t-mn-17") ("mn-18" "done" "t-mn-18") ("mn-19" "done" "t-mn-19") ("mn-20" "done" "t-mn-20")
     ("mn-21" "done" "t-mn-21") ("mn-22" "done" "t-mn-22")
     ("mn-no-protobuf" "done" "t-mn-no-protobuf")))
  (:id "t-mn-no-protobuf" :type :task :title "No protobuf or abseil: mosh's Instruction by nexus's own codec; the system's libraries only, checked in CI" :state :done
   :note "2026-12-01 (the owner, live: \"we absolutely should have our own bench and source for all the tools we use in nexus\"). Before: Nexus.app and nexus-server (one program) loaded libprotobuf-lite and 79 abseil dylibs from /opt/homebrew, and the build's minimum macOS was raised to Homebrew protobuf's (27.0); Linux linked Ubuntu's protobuf statically; iOS built protobuf 3.21.12 and downloaded protoc. After: none of it; the program loads only /usr/lib and /System/Library on macOS (minimum macOS 26.0), and on Linux names only libc, libm, libstdc++, libgcc_s, the loader, zlib and libcrypto. The same bytes cross the link, so windows and servers from before and after link both ways (checked by hand with link_e2e roundtrip across a build of each)."
   :evidence ("src/link/instruction/transportinstruction.pb.h, transportinstruction.cpp" "tests/link/fixtures/instruction/corpus.txt, made by protobuf 36.2 (make_corpus.cpp)" "tests/link/instruction_unit.cpp: ctest -L unit instruction_unit" ".github/system-libraries.sh: ci.yml macos and linux, nightly.yml macos-release; planted listings tests/ci/system-libraries" "docs/formats.md Under every format: mosh's Instruction"))
  (:id "t-fn-l0" :type :task :title "L0, fleet plays: bench ssh tailnet-only and restricted; rented machines wiped and keys revoked at teardown" :state :todo
   :note "Glenn, 2026-11-30: \"The time to fix all this stuff is now with nexus\" and \"(in the sense that we can fix it easily now that we have a UI and meta-harness)\"; \"Please add all these to roadmap\". Plays only, independent of nexus (nova-tools): the controlkey role writes from=\"100.64.0.0/10\",restrict,pty on the control key and ssh-names adds a refused agent-forward probe; a `leave` play (not a new binary) removes the seat, the tailnet node, the runners and the box's deploy keys, then terminates the box and its volumes and reads each back. Plan: fleet-worker-security-plan.md. Security roadmap: fleet-workers f-ssh-limits and f-rented-wipe.")
  (:id "t-fn-l1" :type :task :title "L1: nexus-server the one service on a bench, running the sprint worker under its wall, hetzner2 first" :state :todo
   :note "Glenn, 2026-11-30: \"The time to fix all this stuff is now with nexus\"; \"Please add all these to roadmap\". nova-sprint worker becomes a service child of nexus-server (services.json), not a nova-config unit, and the wall must hold on Linux for the worker process itself, not only the harness. An API-billed opencode AI row (billing: api, so always limited). First PR: a Linux service child under the process wall with a functional test that it cannot read $HOME outside the work root; then the bootstrap play on hetzner2 alone. Security roadmap: f-wall.")
  (:id "t-fn-l2" :type :task :title "L2: the broker holds every credential (Linux git grant, keys over a file descriptor, central audit log)" :state :todo
   :note "Glenn, 2026-11-30: \"The time to fix all this stuff is now with nexus\"; \"Please add all these to roadmap\". Three parts: (a) no keys: the git grant on Linux (the darwin refusal removed), the worker's push through the broker instead of GH_GATE_TOKEN, short-lived per-job tokens, the deploy keys and id_ed25519 deleted from benches by a play; needs Glenn for the fleet GitHub login or App (ai-github-own-login); (b) env: `worker --keys-fd N` reads NAME=value lines from a descriptor and closes it, so ps shows names only; (c) audit: a structured broker and command line (AI, host, credential name, argv hash, exit code) shipped to the fleet postgres. Security roadmap: f-no-keys, f-env, f-audit.")
  (:id "t-fn-l3" :type :task :title "L3: a unix user per worker, and the bench login's sudo narrowed" :state :todo
   :note "Glenn, 2026-11-30: \"The time to fix all this stuff is now with nexus\"; \"Please add all these to roadmap\". The trial-users play already makes one unprivileged user per nova-reserve slot; sprint workers must run as them (BuildWallArgv through sudo -u nova-trial-N), then an ais.json unix_user for the driver start in nexus, and the login's passwordless sudo narrowed to the trial sudoers by a play. Security roadmap: f-user.")
  (:id "t-fn-l4" :type :task :title "L4: egress allow-list for workers" :state :todo
   :note "Glenn, 2026-11-30: \"The time to fix all this stuff is now with nexus\"; \"Please add all these to roadmap\". decide() in egress.ts takes an optional host:port allow-list from config.json (process_wall.egress), default unchanged: package registries and the model APIs, nothing else; GitHub and the fleet only through the broker; plus tailnet ACL tags so a bench cannot reach another bench's sshd (fleet admin). Security roadmap: f-egress.")
  (:id "t-fn-l5" :type :task :title "L5: ephemeral CI runners, then a microVM trial" :state :todo
   :note "Glenn, 2026-11-30: \"The time to fix all this stuff is now with nexus\"; \"Please add all these to roadmap\". First the github-runner role registers one scope on one bench with --ephemeral and re-registers after each job (nova-tools); then a declared tracer bullet: one Linux CI job in a Firecracker microVM on one bench, to find the pattern nexus adopts for API-billed workers; Macs stay on the process wall (Tart the later candidate). Ties to t-real-isolation. Security roadmap: f-ephemeral-ci, f-isolation. Glenn, 2026-12-04, on the CI job sandbox: \"For the CI runners, ideally, sandbox it up and just have access only to that repo you need, see?\" / \"or that git you need. whatever.\" / \"the job might inherit the git repo (mas or robot) from the git repo it's starting from see\". Each CI job is sandboxed and its only credential is read-only access to the git its repo belongs to: a robot repo gets robot; a mas repo gets mas and robot read. Cites mas-bandwidth/security f-ephemeral-ci (#109).")
  (:id "t-fn-one-exe" :type :task :title "Everything nexus runs folds into the one executable, every function an MCP tool served by it; nexus-ui folds in first" :state :todo
   :note "Glenn, 2026-11-30: \"Nexus.app. No exceptions.\" and \"mcp is the way\" (see t-one-app). Go helpers, the Python drivers and their interpreter, the Node driver and the nova-* stand-ins all fold into the one executable; every function is an MCP tool the executable serves. nexus-ui is the first to fold in. Refines t-mh-tools-verbs, t-mh-claude-no-node and t-mh-nova-mcp.")
  (:id "t-fn-one-exe-ci" :type :task :title "A CI check that refuses a new executable" :state :todo
   :note "Glenn, 2026-11-30: \"Nexus.app. No exceptions.\" (see t-one-app). CI fails a change that adds an executable beside Nexus.app, other than the ones listed as still to fold in (t-fn-one-exe); the list only shrinks.")
  (:id "t-fn-ssh-gh-mcp" :type :task :title "ssh and GitHub only through nexus MCP for every AI, admin included, with keys and logins chosen centrally" :state :todo
   :note "Glenn, 2026-11-30: \"I would really like both ssh and github to go through nexus mcp.\" Keys and logins: \"This way we can centrally specify what keys to use (per-AI, default if not specified across all AIs)\" and \"No more guessing and making up shit per-AI\". One central config: a default for all AIs plus a per-AI override, never a per-repo choice. No ssh or gh binary in any AI's wall, the admin's included. Subsumes the choice of keys in ai-github-own-login and t-mh-lockdown; security roadmap g-nexus-own-login.")
  (:id "t-fn-child-wall" :type :task :title "Child agents run inside the wall: a child agent's tool commands (Bash and the file tools) run inside the same allow-list wall nexus applies to AIs" :state :todo
   :note "Relayed by the other Rowan session (not heard directly). The read set excludes ~/.ssh, the login keychain, the nova-secrets config, git credential helpers and other AIs' homes; SSH_AUTH_SOCK and the credential-helper environment variables are stripped; writes go only to the child's work dirs and tmp; secrets come only through nexus_secrets exec, by scoped name (the existing tool; nothing new is minted). Security roadmap (mas-bandwidth/security, roadmap identity): t-id-children and t-id-benches. Ships together with t-fn-remote-exec: only once a child can reach the fleet through nexus does the wall deny ssh entirely. Builds on t-fn-ssh-gh-mcp and t-fa-ssh-shim.")
  (:id "t-fn-remote-exec" :type :task :title "Remote exec built into nexus, with no raw ssh for children: exec, put and get on a named fleet host, and start, status, stop jobs, the server holding the credential" :state :todo
   :note "Glenn, live, as relayed by the other Rowan session (not heard directly): \"Perhaps via some mechanism built into nexus, so it doesn't involve invoking raw ssh?\" Built on, or extending, the existing nexus_ssh tool if that fits (it already runs a long command as a job on the host, t-fa-long-ssh). Exec, put and get on a named fleet host; the server holds the credential and a child never sees a key or an agent. Policy per AI and per child: allowed hosts, working dirs, write roots, a timeout, an optional CPU or memory cap, and no agent forwarding. Every call audited: who, host, argv, exit and bytes. Secrets injected by name (nexus_secrets) and output secret-redacted. A long-running job form: start, status and stop by job id, with the process group tracked server-side (and so on the ledger, fa-jobs-visible). With it in place the child wall (t-fn-child-wall) can deny ssh entirely. Ships together with t-fn-child-wall. Security roadmap: t-id-children, t-id-benches. Subsumes the exec half of t-fn-ssh-gh-mcp.")
  (:id "t-fn-same-setup" :type :task :title "Every AI set up the same by construction" :state :todo
   :note "Glenn, 2026-11-30: \"The whole point is that inside nexus we can just setup everybody the way we want!\" One setup path from one record for every AI on every harness: the same directories, tmp, instructions, tools, keys and wall, derived from the config and never hand-made per AI. Builds on t-mh-uniform.")
  (:id "t-fn-bus-uniform" :type :task :title "Bus receive, wake and send consistent for every AI, with a shared conformance suite" :state :todo
   :note "Glenn, 2026-11-30: \"every friend inside nexus is consistent in how they can talk to the message bus, get woken up by it, and send messages in it\". One suite every driver passes: receive exactly once, wake when idle, send with reply threading, across a server restart. Extends t-mh-conformance and t-mh-retire-nova-bus.")
  (:id "t-fn-parity-images" :type :task :title "Harness parity: Muse images" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). An image in a prompt or a tool result reaches a Muse AI as it does on the other harnesses.")
  (:id "t-fn-parity-quota" :type :task :title "Harness parity: quota and per-turn cost for every harness" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). Every driver reports its account's quota and each turn's cost the same way.")
  (:id "t-fn-parity-secret" :type :task :title "Harness parity: nexus_ask_secret for every harness" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). The tool exists for the Claude driver (claude-ask-secret-tool); every other driver gets it.")
  (:id "t-fn-parity-dirs" :type :task :title "Harness parity: extra write and read directories on every harness" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). The per-AI extra write and read directories reach the wall of every harness.")
  (:id "t-fn-parity-pushguard" :type :task :title "Harness parity: the push guard on every driver" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). The same refusal of a push to a protected branch on every driver.")
  (:id "t-fn-parity-agents" :type :task :title "Harness parity: AGENTS.md reaching every harness" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). Every harness gets the project's AGENTS.md in its instructions.")
  (:id "t-fn-parity-tmp" :type :task :title "Harness parity: a per-AI tmp in every wall" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). Follows from the 2026-11-30 leak through a shared /private/tmp (security roadmap s-rot-glenn-ssh; nexus #462 follow-up).")
  (:id "t-fn-parity-muse-wall" :type :task :title "Harness parity: the Muse harness behind the kernel wall" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). Muse's process runs under the same OS wall as the other harnesses.")
  (:id "t-fn-parity-layout" :type :task :title "Harness parity: one AI directory layout" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). Every AI's directories are laid out the same way whatever its harness.")
  (:id "t-fn-parity-catalog" :type :task :title "Harness parity: catalog refresh for every harness" :state :todo :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (the harness parity gaps). Every harness's model catalog is refreshed the same way and on the same triggers.")
  (:id "t-fn-no-interrupt" :type :task :title "Don't interrupt AIs, and ask them to continue when interrupted" :state :todo
   :note "Glenn, 2026-11-30: \"We aim not to interrupt AIs, and when we do, ask them to please continue\". A rule for every path (a handover, a restart, a harness reload, a model change): defer to a quiet point first; when a turn is cut, the AI is sent the system prompt \"please continue\". The restart and install paths are t-takeover-no-interrupt; this covers the rest.")
  (:id "t-fn-cmd-never-eaten" :type :task :title "Commands never eaten: nexus commands run at once even while the AI is busy; /model accepts an alias plus effort, with a confirmation" :state :todo
   :note "Glenn, 2026-11-30: \"Please add all these to roadmap\". A nexus command typed while the AI is mid-turn is run at once and never queued behind the turn or lost; /model takes a model alias and an effort in one command and answers with a confirmation of what is now set.")
  (:id "t-fn-schema-re2" :type :task :title "A tool-schema check against Go's RE2" :state :done
   :note "Glenn, 2026-11-30: \"Please add all these to roadmap\". Every tool schema nexus serves is checked in CI with Go's regexp (RE2), so a pattern a harness refuses is caught before it ships. Built 2026-12-01 after Emma could not run (a lookahead in nexus_sprint's pattern): the 2020-12 metaschema, the Go MCP SDK's schema package, RE2, ECMAScript and Python's re, and a keyword subset, on every pull request."
   :evidence ("tools/schemacheck (check_test.go TestTheSprintPatternThatStoppedEmmaIsRefused)" ".github/tool-schemas.sh --selftest" "ci.yml tool-schemas" "docs/ci-tiers.md Tool schemas"))
  (:id "t-fn-toolbox-loud" :type :task :title "A harness toolbox failure shown loudly, not a hang" :state :todo
   :note "Glenn, 2026-11-30: \"Please add all these to roadmap\". When a harness cannot load its toolbox the AI's tab says so with the cause, and the session fails fast; it never waits silently.")
  (:id "t-fn-no-privacy-prompt" :type :task :title "Never a macOS privacy prompt, Local Network included" :state :todo
   :note "Glenn, 2026-11-30: \"Please add all these to roadmap\" (a standing rule: never a macOS privacy prompt). The local server is reached over loopback only, and the embedded Tailscale never touches the LAN, so macOS never asks for Local Network. Safe by construction, with a test that no code path opens a LAN socket.")
  (:id "t-fn-supervisor-reexec" :type :task :title "A supervisor that re-execs itself in place" :state :todo
   :note "Glenn, 2026-11-30: \"Please add all these to roadmap\". Checked 2026-11-30: #468 (install: a swap never ends in a cold start) fixes the handover and install around the server's exec and does not make the supervisor re-exec itself, so this stays open. The supervisor swaps to a new build by exec in the same process, keeping its children, with its TLA+ model.")
  ; What the 2026-11-30 audit left of the swap's low findings once SWAP-13, -16, -20, -22 and -23 were fixed: each
  ; checked on main, each real or not yet settled, none small.
  (:id "swap-lows" :type :roadmap :title "Swap, handover and supervision: low findings the audit left"
   :rows (
     ("sw-hash-off-loop" "SWAP-9: `swap <hash>` checks the whole build by its hashes on the server's one loop thread, twice (when asked, and again at the swap point), so a large build stalls the windows, drivers and requests it serves for as long as the hash takes; hash off the loop and take the answer at the next pass")
     ("sw-back-after-write" "SWAP-11 (a suspicion): a refused swap goes back with --swap-back from points after the image swapped to has opened and replayed the store (a socket answered by another server, a lock held); whether that replay can write anything the build gone back to cannot read is not settled; check it, and refuse before the replay if it can")
     ("sw-exit-environment" "SWAP-19: a full disk or a failed store ends the server with exit 1, which the supervisor counts as the build crashing, so a good build is rolled back and shunned for a fault of the machine; a distinct exit for a failed store, not counted as a crash, with Supervision.tla's Reap taking it")
     )
   :columns (("done" "done"))
   :cells (
     ("sw-hash-off-loop" "done" "t-sw-hash-off-loop")
     ("sw-back-after-write" "done" "t-sw-back-after-write")
     ("sw-exit-environment" "done" "t-sw-exit-environment")
     ))
  (:id "t-sw-hash-off-loop" :type :task :title "SWAP-9: hash a swap's target off the server's loop" :state :todo)
  (:id "t-sw-back-after-write" :type :task :title "SWAP-11: settle whether a swap gone back after the replay can leave a store the old build cannot read" :state :todo)
  (:id "t-sw-exit-environment" :type :task :title "SWAP-19: a failed store's exit, not counted as the build crashing" :state :todo)
  ; Glenn, 2026-11-30: Windows, iOS, iPad and watch client work is parked until nexus is feature complete on macOS.
  ; Glenn, 2026-12-03, lifted that for iOS, iPad and Android: "continue now on other platforms catching up". Windows
  ; waits. The server runs on macOS and Linux; the clients are macOS, Linux, iOS, iPad and Android.
  (:id "parked" :type :roadmap :title "Platforms: Windows parked until nexus is feature complete on macOS; iOS, iPad and Android resumed 2026-12-03"
   :rows (
     ("watch-turn" "Watch 1. The voice turn: hold to talk, the AI named first (\"Hey Rowan, ...\") or with no name the first AI in the server's list, the reply spoken; every refusal said and shown; locked (not on the wrist since the passcode), it neither listens nor reads a reply")
     ("watch-relay" "Watch 2. The relay to the phone: the watch's prompts reach the server once, through restarts of either end, and a phone app not unlocked since it slept refuses the watch, saying so")
     ("watch-app" "Watch 3. The watchOS app: SwiftUI over the C++ core, built for the simulator and a watch in CI, driven end to end in the simulator to an AI on a test server and back")
     ("watch-phone" "Watch 4. The iPhone's side of the relay: WatchConnectivity to the nexus iPhone app (the watch's only route to the server, with the phone lock enforced there), its link to nexus-server and its recognizer" :later t)
     ("watch-device" "Watch 5. On a real paired watch: signed with the team, installed, and the owner's check and the microphone tried on the wrist" :later t)
     ("watch-live-lock" "Watch depth: live, not latched, wrist and lock state: nothing is spoken while locked, including cues and notices (NexusWatchApp.swift:16-20, Client.swift:94-120)" :later t)
     ("watch-listening-timeout" "Watch depth: a core timeout on Listening, so a voice turn that hears nothing ends (voice_turn.cpp:263)" :later t)
     ("watch-two-prompts" "Watch depth: two prompts to the same AI lose the first reply: keep both (relay.cpp:483, 414-419)")
     ("watch-persist" "Watch depth: persist across restarts: the relay's events_ and awaits_ over a phone restart (relay.h:225,232); epoch_ and ack_ over a watch restart (relay.cpp:282-292); unapplied_ so lost prompts are told (nexus_watch.cpp:46)" :later t)
     ("watch-mac-host" "Watch depth: Mac relay host: a per-launch token and a Content-Type check on every request (watch/host/main.swift:134-171)" :later t)
     ("watch-other-id" "Watch depth: a frame from another watch id must not reset state, nor be accepted while locked (relay.cpp:335-348)" :later t)
     ("watch-model-extend" "Watch depth: extend Relay.tla and relay_walk to the lock, events and replies, audio, a watch switch and an unknown AI; three review plants escaped (relay.cpp:452, 360, 272)" :later t)
     ("watch-audio" "Watch depth: speak recorder failures aloud, and validate the audio format; the model tests are too slow under load" :later t)
     ("watch-mac-xcode" "Watch depth: a fleet Mac with Xcode (mini-m5) for the nightly speech test" :later t)
     ("android-client" "Android client (tablet first, then phone): the iOS client's sources with the in-app ssh (libssh2 over OpenSSL 3.5, mlkem768x25519-sha256 only), in layers bottom up: L0 the core builds for arm64-v8a with NDK r30 at API 33 and its unit tests run in CI; L1 the link and the device key, proven against an sshd that allows only the post-quantum exchange; L2 one frame on a tablet over a Prax Android backend (window, input, Vulkan surface, fonts) in a NativeActivity APK; L3 touch, finger scroll shared with iOS, the soft keyboard with a real IME, the keyboard cover; L4 sound (AAudio), pause, resume and reconnect, modelled; L5 the tablet form shared with iPad; L6 the phone form shared with iPhone; L7 release")
     ("android-sounds" "Android: the window's sound cues, as on every client: the shared voice (src/ui_sounds.h) over an AAudio playback stream of the system's own sounds, so its volume and silent modes apply; libnexus.so checked for the voice after every link")
     ("ios-client" "iOS client (one universal app for iPhone and iPad), what is left: the phone's own form (a menu of tabs) and voice in and out; it already builds, draws and links in the simulator and on an iPad (docs/ios.md, tests/ios)" :later t)
     ("iphone-scroll-model" "iPhone depth: a TLA+ layout model and trace check for the momentum list scroll (finger_scroll), as the rules for index arithmetic ask" :later t)
     ("ios-lock-trace" "iOS lock depth: a trace check binding the iOS lock glue to ClientLock.tla, so the lock the phone shows is the lock the model proves" :later t)
     ("mobile-full-width-replies" "iPhone and iPad: full-width conversation bubbles and warnings on both phones and tablets" :later t)
     ("windows-wsl2" "Windows: the native window (Prax's Win32 backend) reaches nexus-server inside WSL2 through the window's link run there, nexus-link-relay, over the relay's standard input and output (mosh's transport does not run natively on Windows), with a functional test across that boundary in CI (wsl2-link on captain runs the window's port through WSL interop); its terminal tabs are WSL2 shells in the WSL2 home directory, never cmd or PowerShell")
     ("win-hold-until-hello" "Windows depth: hold actions until the relay's Hello is read and the phase is running (wantsWrite, relay_life.cpp:197; the model's Write requires running plus a witness), so a missing or mismatched relay cannot swallow sign-in steps and secrets" :later t)
     ("win-handle-list" "Windows depth: start wsl.exe with PROC_THREAD_ATTRIBUTE_HANDLE_LIST (relay_port_win.cpp:136) so it does not inherit the pipes of other child processes" :later t)
     ("win-one-relay" "Windows depth: one relay at a time holds for wsl.exe, not for the Linux relay; fix the comments and OneRelay to say so, and bind the port's real check in the trace, which relay_walk.cpp:204 re-implements" :later t)
     ("win-trace-binding" "Windows depth: close the trace binding gaps (ten of seventeen review plants escaped the trace): constrain ranWell by the relay's run time (RelayLife.tla:171); model the tells as a sequence with a no-repeat invariant; unit tests for the acked_+1 re-cut, acked going down, and ended() after stop(); widen the CI seeds" :later t)
     ("win-watchdog-hooks" "Windows depth: a watchdog for a hung relay; keep the NEXUS_WSL_RELAY test hook out of shipping builds; show a notice when history requests are dropped; show a bubble for a message sent when nextAction()==0 (frame_host.cpp:779-783)" :later t)
     ("ios-ssh-edges" "iOS depth: four findings from the 2026-11-30 audit, parked with the platform and not fixed: the in-app ssh's host key pinning, the test gate, and where and how the device's ssh key is kept (one task each)" :later t)
     ("platforms-back" "Bring Windows, iOS and watch back to per-pull-request CI and main pushes once nexus is feature complete on macOS, not right after the first release (Glenn, 2026-11-30: \"Please punt on all platforms for the moment. We focus on releasing first with MacOS only.\"); parked to by-hand runs in ci.yml, ios.yml and cache-warm.yml, each job back inside the 2 minutes before it gates (docs/ci-tiers.md \"Parked platforms\"). The macOS app and the Linux server are always supported and never parked." :later t)
     ("windows-per-pr" "Windows: windows.yml back on every pull request inside its 2 minutes, warm on captain; the shaders no longer rebuild (#822), and the tests' first run after a link takes 35 to 57 s")
     )
   :columns (("done" "done"))
   :cells (
     ("watch-turn" "done" "t-watch-turn")
     ("watch-relay" "done" "t-watch-relay")
     ("watch-app" "done" "t-watch-app")
     ("watch-phone" "done" "t-watch-phone")
     ("watch-device" "done" "t-watch-device")
     ("watch-live-lock" "done" "t-watch-live-lock")
     ("watch-listening-timeout" "done" "t-watch-listening-timeout")
     ("watch-two-prompts" "done" "t-watch-two-prompts")
     ("watch-persist" "done" "t-watch-persist")
     ("watch-mac-host" "done" "t-watch-mac-host")
     ("watch-other-id" "done" "t-watch-other-id")
     ("watch-model-extend" "done" "t-watch-model-extend")
     ("watch-audio" "done" "t-watch-audio")
     ("watch-mac-xcode" "done" "t-watch-mac-xcode")
     ("android-client" "done" "t-android-client")
     ("android-sounds" "done" "t-android-sounds")
     ("ios-client" "done" "t-ios-client")
     ("iphone-scroll-model" "done" "t-iphone-scroll-model")
     ("ios-lock-trace" "done" "t-ios-lock-trace")
     ("mobile-full-width-replies" "done" "t-mobile-full-width-replies")
     ("windows-wsl2" "done" "t-windows-wsl2")
     ("win-hold-until-hello" "done" "t-win-hold-until-hello")
     ("win-handle-list" "done" "t-win-handle-list")
     ("win-one-relay" "done" "t-win-one-relay")
     ("win-trace-binding" "done" "t-win-trace-binding")
     ("win-watchdog-hooks" "done" "t-win-watchdog-hooks")
     ("ios-ssh-edges" "done" "ios-ssh-edges")
     ("platforms-back" "done" "t-platforms-back")
     ("windows-per-pr" "done" "t-windows-per-pr")
     ))
  (:id "t-watch-turn" :type :task :title "The watch's voice turn, modelled and bound to the code" :state :done
   :evidence ("watch/models/VoiceTurn.tla: ctest -L model tlc_watchapp_model_voice tlc_watchapp_witness_WVt*" "watch/tests/voice_walk.cpp, watch/models/VoiceTurnTrace.tla: ctest -L model tlc_watchapp_trace_voice_*" "watch/tests/core_test.cpp: ctest -L unit watch_unit_turn watch_unit_match watch_unit_capi" "watch/tests/speech.cmake: ctest -L functional watch_speech watch_speech_planted"))
  (:id "t-watch-relay" :type :task :title "The relay between watch and phone, modelled and bound to the code" :state :done
   :evidence ("watch/models/Relay.tla: ctest -L model tlc_watchapp_model_relay tlc_watchapp_witness_WRl*" "watch/tests/relay_walk.cpp, watch/models/RelayTrace.tla: ctest -L model tlc_watchapp_trace_relay_*" "watch/tests/core_test.cpp: ctest -L unit watch_unit_frames watch_unit_watchlink watch_unit_phone"))
  (:id "t-watch-app" :type :task :title "The watchOS app, built in CI and driven in the simulator" :state :done
   :evidence (".github/workflows/watch.yml: job watch" "docs/watch.md: the simulator's end to end"))
  (:id "t-watch-phone" :type :task :title "The iPhone's side of the relay" :state :todo)
  (:id "t-watch-device" :type :task :title "The watch app on a real watch" :state :todo)
  ; Apple Watch, voice first (owner, 2026-12-03, live, pointing at Claude on Apple Watch): "So this is definitely my
  ; idea for what I wanted for nexus on my apple watch. But multi-harness/model.", "dick tracy watch. talk with your
  ; AIs while you are about." and "combine it with airpods or whatever." The layers, bottom up, from the plan of
  ; 2026-12-03. The watch is still parked (area parked); these rows carry its watch-phone and watch-device forward.
  (:id "watch-voice" :type :roadmap :title "Apple Watch, voice first: talk with your AIs while you are about"
   :note "Owner, 2026-12-03: \"So this is definitely my idea for what I wanted for nexus on my apple watch. But multi-harness/model.\" / \"dick tracy watch. talk with your AIs while you are about.\" / \"combine it with airpods or whatever.\" From the wrist, pick one of the AIs the server runs (any harness, any model) or carry on with the last one, speak, and hear the reply through the watch or a Bluetooth headset. watchOS allows an app only HTTPS (no BSD sockets; Network framework and WebSockets only while streaming audio: TN3135), has no Tailscale and no packet tunnel API, and has no Speech framework, so the watch relays through the nexus iPhone app over WatchConnectivity, words are recognized on the phone on-device, and replies are spoken on the watch."
   :rows (
     ("wv-ci" "W0. The watch's CI unparked inside 2 minutes: the core's unit tests and the simulator and device builds on pull requests that touch the watch or the voice, the speech test nightly on a fleet Mac that is not the studio; the watch app declared a dependent companion of the iPhone app")
     ("wv-core" "W1. The shared voice core and carrying on: replies spoken through the phone's speakable(), voice_names through the relay, a prompt sent to the AI's most recently active session rather than its first, the AI talked to last kept across launches; Relay.tla extended with a reversed witness")
     ("wv-route" "W2. The audio route: the watch's mic and speaker or AirPods and any Bluetooth headset (HFP input), modelled in AudioRoute.tla: a headset that drops pauses a reply and never moves it to the open speaker by itself, words heard before a drop are kept, the mic never opens over speech; bound by a trace check")
     ("wv-phone" "W3. The iPhone's side of the relay: WatchConnectivity in the nexus iPhone app, the relay over the app's own link, the on-device recognizer, the background wake, the watch app embedded in the iPhone app; Relay.tla extended with the phone app's background life; end to end in paired simulators")
     ("wv-wrist" "W4. The wrist: one AI shown large, the Digital Crown through the server's AIs, press or double tap to talk, a long press for a new conversation, ready, listening, thinking and speaking with a haptic on each, a headset mark, open on iPhone; no transcript; still-frame tests")
     ("wv-start" "W5. Starting points: a Smart Stack widget and complication, a control, a Siri phrase (talk to nexus) and the Action button through a Shortcut, each opening the app ready to listen")
     ("wv-device" "W6. On a real paired watch with AirPods: signed with the team, installed with the iPhone app, and measured: the message size limit, the phone's background time per wake, time to the first spoken word, wrist down while thinking and speaking, the stem press, a Siri start" :later t)
     ("wv-push" "W7. A reply-ready tap while the wrist is down, through Apple's push service, spoken once whichever of push and fetch comes first (needs the owner: a push key)" :later t)
     ("wv-release" "W8. The watch app released inside the iPhone app (needs the owner: App Store and the release)" :later t)
     )
   :columns (("done" "done"))
   :cells (
     ("wv-ci" "done" "t-wv-ci")
     ("wv-core" "done" "t-wv-core")
     ("wv-route" "done" "t-wv-route")
     ("wv-phone" "done" "t-wv-phone")
     ("wv-wrist" "done" "t-wv-wrist")
     ("wv-start" "done" "t-wv-start")
     ("wv-device" "done" "t-wv-device")
     ("wv-push" "done" "t-wv-push")
     ("wv-release" "done" "t-wv-release")
     ))
  (:id "t-wv-ci" :type :task :title "The watch's CI unparked inside 2 minutes" :state :todo)
  (:id "t-wv-core" :type :task :title "The shared voice core and carrying on" :state :todo)
  (:id "t-wv-route" :type :task :title "The audio route: watch or headset, modelled" :state :todo)
  (:id "t-wv-phone" :type :task :title "The iPhone's side of the relay" :state :todo)
  (:id "t-wv-wrist" :type :task :title "The wrist's screens, crown and haptics" :state :todo)
  (:id "t-wv-start" :type :task :title "Starting points: widget, control, Siri, Action button" :state :todo)
  (:id "t-wv-device" :type :task :title "On a real paired watch with AirPods, measured" :state :todo)
  (:id "t-wv-push" :type :task :title "A reply-ready tap through Apple's push service" :state :todo)
  (:id "t-wv-release" :type :task :title "The watch app released inside the iPhone app" :state :todo)
  (:id "takeover" :type :roadmap :title "Takeover: a new build replaces the running server, rebuilt bottom up"
   :rows (
     ("takeover-store-lock" "1. Store lock: at most one process ever has the store open for writing, enforced by the operating system (an exclusive flock on the store's directory itself, taken before the store is read, held for the life of the process, released by the OS however it ends; the store reached only through that directory's descriptor after); the server starts in the order probe, lock and replay, socket, drivers restored, waiting a bounded time for a writer that holds the lock without answering; only a start refused by a live server exits 0; readers take the lock shared, change nothing and give up past a limit; the lock checked where it lives, and network filesystems refused")
     ("takeover-placement" "2. Side-by-side placement with one atomic switch: a new build is placed beside the running one, and one atomic step makes it the one that runs: builds immutable, complete and named by their content hash under builds/, placed through a temporary folder synced and verified before one rename; tested bound to the whole folder's hash; current and previous switched in one rename under the builds directory's lock; a build a running server holds never pruned (docs/builds.md)")
     ("takeover-handover" "3. Handover as a durable, resumable state machine under an OS lock: the old server drains and hands over, and a handover cut anywhere resumes from what is on disk (docs/builds.md)")
     ("takeover-supervision" "4. Supervision, systemd included: the service starts, restarts and rolls back, so that a build that fails later (after it has started) still rolls back (docs/builds.md)")
     ("takeover-migration" "5. The store's format against rollback: a store a newer build wrote stays readable by the build rolled back to, and a rollback that could not read it is refused. (The one-time move of the layout from before ~/.nexus/server was cut on 2026-12-01: that layout is now refused, naming the paths and what to do.)")
     ("takeover-binding" "6. The model bound to the real steps: the takeover's TLA+ model checked against traces of the real placement, handover, supervision and store rollback in CI")
     ("takeover-no-interrupt" "7. Nothing a server handover or restart does appears in the conversation as an act of the person, such as a model switch the person did not make")
     ("takeover-agent-handover" "8. Handover through the service manager: when launchd or systemd runs the server, a handover starts the target through it without deadlocking (the supervisor the agent starts serves the handover's target while the handover waits), with a reversed witness of the 2026-11-28 deadlock")
     ("takeover-deploy-verb" "9. The deploy verb: `nexus-server install <build>` places a build on a server: checks test evidence, places, hands over through the supervisor, confirms SERVING with drivers up in the login session (keychain readable), and rolls back otherwise; safe from ssh or an AI's room because it never forks the server; finds and repairs a supervisor running outside the service manager (docs/builds.md)")
     ("takeover-from-ci" "10. Builds come from CI: the deploy verb takes a tested, signed build from CI by its content hash, never a hand merge on the host")
     ("takeover-deploy-functional" "11. The deploy verb tested for real: a CI job places a build, a failing build and its rollback against a real launchd setup in a test login on every run")
     ("takeover-confirm-retired" "12. The deploy verb's confirm takes a driver the target retired at idle as carried through the swap: an idle AI never rolls a good build back")
     ("takeover-rollback-restart" "13. A rollback by swap never restarts the server: the studio's rolled-back deploy of 2026-12-02 ended the job's supervisor and kickstarted the job after the swap back, cutting three turns")
     ("takeover-linux-supervisor-build" "14. On Linux the deploy verb reads the job's supervisor's build: the server and the supervisor are not dumpable (src/no_core.h), so /proc/<pid>/exe is unreadable to it, the supervisor is taken as one that runs a file it cannot read, and every deploy on Linux drains rather than swaps")
     )
   :columns (("done" "done"))
   :cells (
     ("takeover-store-lock" "done" "t-takeover-store-lock")
     ("takeover-placement" "done" "t-takeover-placement")
     ("takeover-handover" "done" "t-takeover-handover")
     ("takeover-supervision" "done" "t-takeover-supervision")
     ("takeover-migration" "done" "t-takeover-migration")
     ("takeover-binding" "done" "t-takeover-binding")
     ("takeover-no-interrupt" "done" "t-takeover-no-interrupt")
     ("takeover-agent-handover" "done" "t-takeover-agent-handover")
     ("takeover-deploy-verb" "done" "t-takeover-deploy-verb")
     ("takeover-from-ci" "done" "t-takeover-from-ci")
     ("takeover-deploy-functional" "done" "t-takeover-deploy-functional")
     ("takeover-confirm-retired" "done" "t-takeover-confirm-retired")
     ("takeover-rollback-restart" "done" "t-takeover-rollback-restart")
     ("takeover-linux-supervisor-build" "done" "t-takeover-linux-supervisor-build")
     ))
  (:id "t-takeover-agent-handover" :type :task :title "Handover through the service manager without deadlock" :state :done
   :note "Found 2026-11-29 by Rowan: src/server/handover.cpp spawnServer kickstarts the agent while holding handover/'s flock, and the agent's supervisor waits in Step::Check (src/server/supervision.cpp) for that lock; the 2026-11-28 21:39 install timed out and its rollback did too. Branch rowan/handover-agent-deadlock. Layers settled with Glenn 2026-11-29. Fixed 2026-11-29: a handover whose start the launch agent takes releases handover's lock and awaits the agent's supervisor (Handover.tla Await, StartServes); 2026-11-30 install (t-takeover-deploy-verb) starts the target through launchd or systemd only, never forking."
   :evidence ("models/handover/Handover.tla: ctest -L model tlc_handover_agent tlc_handover_agent_cut_resume tlc_handover_witness_hold_lock_start tlc_handover_witness_hold_lock_start_swap" "tests/server/handover_walk.cpp: ctest -L model tlc_handover_trace_agent_seed_* tlc_handover_trace_hold-lock-start_rejected" "tests/server/handover_test.cpp: ctest -L unit handover_unit_agent" "docs/builds.md Handover step 4"))
  (:id "t-takeover-deploy-verb" :type :task :title "The deploy verb, safe from any session" :state :done
   :note "2026-11-30, Rowan: nexus-server install places with evidence, finds the launchd agent or systemd unit, swaps a server under it (drivers, turns, agents and services go on) or drains one outside it at a quiet point and ends its outside supervisor only after, starts the target through the job only, confirms SERVING under the job in the login session with the same drivers after a swap, and rolls back otherwise. Not yet run against the live launch agent: that is install-functional."
   :evidence ("src/server/install.h" "models/Install.tla: ctest -L model tlc_install tlc_install_witness_*" "tests/server/install_walk.cpp, models/InstallTrace.tla: ctest -L model tlc_install_trace_*" "tests/server/install_test.cpp: ctest -L unit install_unit_*" "docs/builds.md Install"))
  (:id "t-takeover-from-ci" :type :task :title "The deploy verb takes CI-built, tested, signed builds by hash" :state :todo)
  (:id "t-takeover-deploy-functional" :type :task :title "The deploy verb, its failure and rollback tested against real launchd in CI" :state :todo)
  (:id "t-takeover-confirm-retired" :type :task :title "The confirm takes a driver retired at idle as carried through" :state :done
   :note "The studio, 2026-12-02 16:43 EST: install of c7cb05c3 (6f54bf83) over 300387c1 (b8411ae4) swapped, then rolled back with `not confirmed: session 5's driver (process 10297) did not go on through the swap`. Session 5 is aurora (muse harness, rpc driver), idle with its account at its usage limit. The target adopted its driver and retired it at once at its idle point (Supervisor::retireStale, retire-at-idle since 2026-12-01), as it must; the confirm (2026-11-30) never learned that rule. Nothing in the new build changed what the driver needs: the driver protocol stays 1, and the diff touches only Antigravity's steering in nexus_rpc. Fixed: `processes` names each such driver on a `retired <session> <pid>` line and the confirm takes it as carried through; install says which. models/Install.tla Confirm with `idle` and `retired`, witness retired-lost (HealthyInstalls)."
   :evidence ("models/Install.tla Confirm, witnesses/WInstallRetiredLost.cfg: ctest tlc_install tlc_install_witness_retiredlost" "tests/server/install_walk.cpp idle driver, models/InstallTrace.tla: ctest tlc_install_trace_* tlc_install_trace_faulty_retired-lost_rejected" "tests/server/install_test.cpp: ctest install_unit_processes install_unit_engine" "tests/link/link_e2e.cpp installSwap idle: ctest link_e2e_install_swap_idle (red with NEXUS_E2E_PLANT=retired-lost)"))
  (:id "t-takeover-rollback-restart" :type :task :title "A rollback by swap never restarts the server" :state :done
   :note "The studio, 2026-12-02 16:44:16 EST, after the rolled-back install above: server.log shows the swap back to 300387c1, then the store opened again with no stop lines and `turn cut short` for stella, emma and johnny; launchd's log: the job's supervisor (81848, build 300387c1) exited 0 at 16:44:16.063 and the job was started 51 ms later. The cause: the swap back's `swap` was taken, but its answer was not read within the socket's 4 s (the server's loop held by the synchronous bus-hook rehooks after the first swap), so the handover read SwapReply::Closed and dropped the swap pid; its next probe found the socket away for the exec and took it for a server gone, and its start (install's ManagedStart, Engine::startThroughManager) ended the job's supervisor first, flagged at Inspect as `not the target` (it ran 300387c1, the very build rolled back to). Its SIGTERM stopped its child, the swapping server, with SIGKILL after 5 s (no stop lines), it exited 0, and install's 50 ms poll then kickstarted the job, whose fresh supervisor finished the handover, so install still said `rolled back`. Fixed 2026-12-02 (Rowan): a swap whose answer is lost is watched as a swap's (handover.cpp: swapPid kept on Closed, Handover.tla DrainStep), so its gap is waited out and nothing is started beside the process; and a swap back ends no supervisor (install.cpp Engine::rollback), so a start in its gap finds the job running. Red before the fix: link_e2e install_rollback_supervised ended the supervisor and asked the job to start (install exit 1, the turn cut); handover_unit_swap case 11 started a server mid-swap."
   :evidence ("src/server/handover.cpp Drain (SwapReply::Closed), src/server/install.cpp Engine::rollback" "models/Install.tla RollbackSwap with `lost`, witnesses/WInstallRollbackRestart.cfg: ctest tlc_install tlc_install_witness_rollbackrestart" "tests/server/install_walk.cpp lost, models/InstallTrace.tla: ctest tlc_install_trace_* tlc_install_trace_faulty_rollback-restart_rejected" "tests/server/handover_test.cpp swap case 11: ctest handover_unit_swap" "tests/link/link_e2e.cpp installSwap rollback (a real supervisor of the build before, the swap back's answer lost): ctest link_e2e_install_rollback_supervised"))
  (:id "t-takeover-linux-supervisor-build" :type :task :title "The deploy verb reads the job's supervisor's build on Linux" :state :todo
   :note "Found 2026-12-02 by Rowan reproducing install-rollback-restart on hetzner2: nexus-server and its supervisor call prctl(PR_SET_DUMPABLE, 0), so install (another process of the same user) cannot readlink /proc/<supervisor>/exe; Engine::inspect takes the supervisor as one that runs a file it cannot read (stale), and the install drains and defers instead of swapping. The rollback-restart path cannot occur on Linux until this is fixed, so link_e2e_install_rollback_supervised is registered on macOS only (tests/link/CMakeLists.txt); with this fixed it runs on Linux too. Candidates: the supervisor states its build in its status or a file under the server directory.")
  (:id "t-takeover-no-interrupt" :type :task :title "A handover or restart never shows a model switch the person did not make" :state :doing
   :note "2026-11-30, later: the restart's path is done. After a restart that cut a turn (or found background agents running), and after a recovery of a broken session that was working, the AI is sent \"The session was interrupted. Please continue\" as a system prompt, as a driver's wake is: its turn shows, and nothing appears in the transcript as the person's message or as a notice (Glenn, 2026-11-30, on #222: \"standardize this so it follows the other pass \\\"Please continue\\\"\"; Supervisor::putFirst, one mechanism for the three; NoSystemPromptAsPerson in models/Supervisor.tla and models/LoopPass.tla with reversed witnesses WSupResumeAsPerson and WLoopResumeAsPerson; supervisor_unit_system_prompts, drivers_functional restart, restart_unconfigured and turn_error_recovers). 2026-11-30: the install's path is done. `nexus-server install` swaps a server under the service manager in place (layer 2's swap, layer 3's install): the same process, driver and service; no prompt written again, no settings line, no \"please continue\", nothing shown as the person's; a turn open at the swap streams on and its done arrives after it (link_e2e_install_swap, per-PR tier). Left: the drain path, taken only for a server outside the manager or from before the swap, restarts the drivers at a quiet point; whether a driver started fresh shows a /model pair in the transcript is unmeasured. Earlier: a handover drains to a quiet point and otherwise defers, never cutting work (commit a577164d, NeverCutsWork in models/handover/Handover.tla); an AI working when the server stopped is told to go on (#222, models/ResumeInterrupted.tla). Glenn, 2026-11-28, on finding why his session's work kept stopping: \"We definitely do not want that\"; nine builds installed 13:49 to 15:37 EST each restarted session 1's driver, ended its background agents three times, and left a /model sonnet then /model opus pair he did not type."
   :evidence ("models/Supervisor.tla NoSystemPromptAsPerson, witness WSupResumeAsPerson: ctest tlc_supervisor tlc_supervisor_recover tlc_supervisor_witness_resume_as_person" "models/LoopPass.tla NoSystemPromptAsPerson, witness WLoopResumeAsPerson: ctest tlc_loop_pass_spec tlc_loop_pass_witness_resume_as_person" "tests/server/supervisor_test.cpp testSystemPrompts: ctest supervisor_unit_system_prompts" "models/handover/Handover.tla SrvSwap PromptOnce NothingAsPerson SwapKeepsWork: ctest -L model tlc_handover_*" "models/Install.tla NeverCutsWork: ctest -L model tlc_install_*" "tests/link/link_e2e.cpp installSwap: ctest link_e2e_install_swap" "docs/builds.md The swap, Install"))
  (:id "t-takeover-store-lock" :type :task :title "Store lock: one writer by the OS's lock, taken before the store is read; start-up order lock, replay, socket, drivers" :state :done
   :evidence ("models/store/StoreLock.tla: ctest -L model tlc_store_lock_*" "tests/store/store_lock_walk.cpp: ctest -L model tlc_store_lock_trace_*" "tests/store/store_test.cpp: ctest -L unit store_unit_lock store_unit_start_order" "tests/store/store_functional_test.cpp: ctest -L functional store_functional" "tests/link/server_lock.cpp: ctest -L functional server_lock_functional"))
  (:id "t-takeover-placement" :type :task :title "Side-by-side placement with one atomic switch" :state :done
   :evidence ("models/placement/Placement.tla: ctest -L model tlc_placement_spec tlc_placement_seq tlc_placement_witness_*" "tests/server/builds_walk.cpp: ctest -L model tlc_placement_trace_*" "tests/server/builds_test.cpp: ctest -L unit builds_unit" "tests/server/builds_functional.cpp: ctest -L functional builds_functional" "docs/builds.md"))
  (:id "t-takeover-handover" :type :task :title "Handover as a durable, resumable state machine under an OS lock" :state :done
   :evidence ("models/handover/Handover.tla: ctest -L model tlc_handover_spec tlc_handover_cut_resume tlc_handover_legacy tlc_handover_witness_*" "tests/server/handover_walk.cpp: ctest -L model tlc_handover_trace_*" "tests/server/handover_test.cpp: ctest -L unit handover_unit_*" "tests/server/handover_functional.cpp: ctest -L functional handover_functional_*" "docs/builds.md"))
  (:id "t-takeover-supervision" :type :task :title "Supervision, systemd included, so a build that fails later still rolls back" :state :done
   :evidence ("models/supervision/Supervision.tla: ctest -L model tlc_supervision_spec tlc_supervision_rollback tlc_supervision_dual_fail tlc_supervision_witness_*" "tests/server/supervision_walk.cpp: ctest -L model tlc_supervision_trace_*" "tests/server/supervision_test.cpp: ctest -L unit supervision_unit_*" "tests/server/supervision_functional.cpp: ctest -L functional supervision_functional_*" "docs/builds.md"))
  (:id "t-takeover-migration" :type :task :title "The store's format against rollback (the old-layout move cut, its layout refused)" :state :done
   :evidence ("models/rollback/Rollback.tla: ctest -L model tlc_rollback_spec tlc_rollback_witness_*" "tests/server/rollback_walk.cpp, models/rollback/RollbackTrace.tla: ctest -L model tlc_rollback_trace_*" "tests/server/builds_test.cpp, tests/store/store_test.cpp: ctest -L unit builds_unit_disk_formats store_unit_formats" "tests/server/rollback_functional.cpp: ctest -L functional rollback_functional_formats" "the old layout refused: tests/server/home_test.cpp server_unit_home, tests/link/server_home.cpp server_home_functional, tests/server/takeover_functional.cpp takeover_functional_e2e_old_layout_refused_handover_drain" "docs/builds.md, docs/formats.md"))
  (:id "t-takeover-binding" :type :task :title "The takeover's model bound to the real steps by trace checks in CI" :state :done
   :evidence ("models/takeover/Takeover.tla: ctest -L model tlc_takeover_spec tlc_takeover_format_rollback tlc_takeover_witness_*; -L model_nightly tlc_takeover_large" "tests/server/takeover_walk.cpp, models/takeover/TakeoverTrace.tla: ctest -L model tlc_takeover_trace_*" "tests/server/takeover_test.cpp: ctest -L unit takeover_unit_*" "tests/server/takeover_functional.cpp: ctest -L functional takeover_functional_*" "docs/builds.md, models/takeover/README.md"))
  (:id "linux" :type :roadmap :title "Linux: the window and server on Linux desktops"
   :rows (
     ("linux-cold" "docs/setup.md followed cold on a clean Ubuntu 24.04 desktop: the docs' packages only, `nexus-server setup`, the hotkey and the sign-in card")
     ("linux-ci" "A per-PR Linux window CI job (Wayland, fontconfig, libdecor on the runners by a nova-fleet play), within 2 minutes, never a skip")
     ("linux-wlroots" "sway and other wlroots desktops: the overlay survives its first show (libdecor 0.2.2's 0x0 geometry), and a layer-shell overlay covers bars and panels as on GNOME")
     ("linux-hotkey" "The hotkey on every Linux desktop: bound by setup on GNOME and KDE Plasma (KWin's walk through an application's windows gives up Alt-` and Alt-~, with the one undo line printed), the one line printed for sway, Hyprland, river and labwc; the GlobalShortcuts portal on Hyprland")
     ("linux-browser" "A Linux desktop with no default browser: setup says so with the fixing line; xdg-open's failure is seen, and nothing prints the sign-in URL")
     ("linux-papercuts" "First ten minutes on a Linux desktop: libdecor plugins, nova-config noise in the log, ssh host as a terminal's title, stacked sign-in notices, x86 frame budget, a real GPU")
     )
   :columns (("done" "done"))
   :cells (
     ("linux-cold" "done" "t-linux-cold")
     ("linux-ci" "done" "t-linux-ci")
     ("linux-wlroots" "done" "t-linux-wlroots")
     ("linux-hotkey" "done" "t-linux-hotkey")
     ("linux-browser" "done" "t-linux-browser")
     ("linux-papercuts" "done" "t-linux-papercuts")
     ))
  (:id "t-linux-cold" :type :task :title "docs/setup.md followed cold on a clean Ubuntu 24.04 desktop" :state :done
   :note "2026-12-01, Rowan: an AWS spot c7i.8xlarge, Ubuntu 24.04.5, GNOME 46 on Wayland (headless virtual monitor, lavapipe), main plus #576. The docs' two apt lines (18 s, 7 s), rustup, Go, Node, uv, the harness, clone, configure (10 s), build (205 s at -j32), then `build/nexus-server setup` (85 s: 293 unit tests passed, both units written, Alt-` bound in GNOME, SERVING). A real Alt-` through GNOME's shortcut showed the sign-in card. No step of the docs needed a guess on this path."
   :evidence ("docs/setup.md Linux" "the cold run's screenshot, in Rowan's dogfood-2026-12-01/linux-window"))
  (:id "t-linux-ci" :type :task :title "Per-PR Linux window CI job" :state :doing
   :note "2026-12-01: nova-tools #6551 adds the window's packages to nova_runner_packages, played on amd-1, amd-2, amd-3 and vision (libdecor-0-dev was the one missing); nexus #591 adds the linux-window job and its cache-warm entry, loud on a missing package. 2026-12-03: window_functional_prompt_markdown is green on main; #6551 merged, its play run from main on amd-1, amd-2, amd-3 and vision (85 of 85 present); the job is back, its warm duration read on the pull request.")
  (:id "t-linux-wlroots" :type :task :title "sway and wlroots: first show, and a layer-shell overlay" :state :doing
   :note "2026-12-01: the first show is fixed by the Prax fork's wayland-hidden-frame-geometry (a hidden window commits a first libdecor state at its size before it hides), pinned by rowan/linux-prax-sway and offered to Prax; tested live on sway 1.9 and GNOME 46, scales 1, 1.25 and 2, with the old pin dropped by sway as a control. Left: on sway the overlay is an ordinary tiled toplevel; covering bars and panels wants zwlr_layer_shell_v1 in Prax.")
  (:id "t-linux-hotkey" :type :task :title "The hotkey on every Linux desktop" :state :doing
   :note "2026-12-01: setup binds GNOME and prints the one line for sway, Hyprland, KDE, river and labwc (rowan/linux-hotkey-per-desktop). 2026-12-02 (rowan/linux-layer-shell-hotkey): the overlay is a wlr-layer-shell surface where the compositor has it (Prax fork wayland-layer-shell-overlay; tested headless on sway 1.11 and labwc 0.9.3), and the window asks the GlobalShortcuts portal for the key on every desktop but GNOME (src/hotkey_portal.h; tested against a fake portal on a private bus). 2026-12-02 (rowan/kde-hotkey): on KDE Plasma setup takes Alt-` and Alt-~ from KWin's \"Walk Through Windows of Current Application\" pair through kglobalaccel (busctl --user; Meta-` and Meta-~ stay), binds Alt-` to ~/.local/share/applications/nexus-toggle.desktop as System Settings' custom commands are, and prints the one line that undoes it; the window no longer asks the portal on KDE (tests/server/setup_test.cpp kde, against a fake kglobalaccel). Tested live on Plasma 6.6 (Ubuntu 26.04, a real login session on vkms, keys through uinput and libinput): after setup Alt-` shows and hides nexus and KWin's walk no longer fires, the binding holds across a new login, and the printed undo gives KWin back its keys byte for byte. Left: a live run on Hyprland; the KDE portal path was not exercised (that box's portal refused every app id)."
   :evidence ("tests/server/setup_functional.cpp window: ctest setup_functional_window" "tests/server/setup_test.cpp kde: ctest setup_unit_kde"))
  (:id "t-linux-browser" :type :task :title "No default browser on a Linux desktop" :state :done
   :note "2026-12-01: Prax's prAppOpenUrl reported Ok once xdg-open started and let it print the whole sign-in URL on the window's stderr (the journal). The window now runs xdg-open itself with stdio on /dev/null and reads its exit; on failure it shows the card again (no status text on the card, the owner's rule); setup says when xdg-mime has no https handler. The URL is never shown: its page returns to this machine's gate or port, so opening it elsewhere cannot finish the sign-in. Tested live on sway: Enter with no browser brings the card back, and the log holds no URL."
   :evidence ("tests/window/test_url_opener.cpp opener: ctest window_functional_url_opener_opener" "tests/server/setup_functional.cpp window: ctest setup_functional_window"))
  (:id "t-linux-papercuts" :type :task :title "What a Linux user meets in the first ten minutes" :state :todo
   :note "2026-12-01, from the cold run: (1) libdecor has no plugins on a lean desktop (\"No plugins found, falling back on no decorations\"): harmless for the overlay, plain for --windowed. Done 2026-12-02: docs/setup.md's desktop apt line adds libdecor-0-plugin-1-gtk; (2) the window logs nova-config machine list exiting 127 on every install outside the fleet (DONE 2026-12-02: with no `nova-config <path>` configured and the command not found, one calm line \"no fleet machine list (nova-config not installed)\" and an empty list; a configured path or any other failure stays loud, test_remote.cpp); (3) window_terminal: an ssh host does not become the tab's title on Linux; (4) window_input: a table column ratio off with Linux fonts; (5) window_frame_budget: text_scale's first frame 4.58 ms against 4 ms on an x86 c7i; (6) each abandoned sign-in leaves a \"sign-in ended without a login\" notice in the transcript, and they stack; (7) a real GPU is untested on Linux (lavapipe only). 2026-12-02 (rowan/v1-signin-notice-once): (6) fixed: Hub::noteAccount does not write an account notice the session's newest entry already says, looking past the hidden \"needs signing in\" notice each fresh flow writes, so repeated abandoned sign-ins leave one notice until another entry comes between (tests/server/signin_test.cpp hub_notice_once: ctest signin_unit_hub_notice_once). 2026-12-02 (rowan/v1-minor-bugs): (5) done: after the orphan check's speedup (orphanCaretSpan, #679) text_scale's first frame is 2.48 ms on amd-3 (Release, x86, load 15) and every first frame of the 18 cases is within 4 ms (window_frame_budget passes).")
  (:id "layers" :type :roadmap :title "Layers"
   :rows (
     ("window" "1. Window: tabs, transcript and prompt draw and take input")
     ("server-sync" "2. Server and sync: a server holds tabs, transcripts and drafts and keeps running without a client; the client reconnects from anywhere to the current state; nothing typed is lost or applied twice")
     ("ais" "3. AIs, what is left: Grok and Muse sign in from a window on any machine, not only one on the server's machine (5c), and a session whose instance is on another machine gets its driver started there over the fleet's ssh (5f)")
     ("heads-down" "4. Heads-down, what is left: a server-side heads-down timer, and one away-report at the end (the queue lives on the server and a stop always gets through)")
     ("fleet" "5. Fleet: see the machines and what runs on each")
     ("machines-from-server" "The fleet's machine list from the server, as the AIs are: the server sends the machines it knows in its state, and the window stops reading nova-config for the terminal tabs' machine labels, its last outside tool")
     ("sprint" "6. Sprint: see and deal cards without leaving the window")
     ("panels" "7. Panels, what is left: buttons that send, a tool's output feeding a panel, and an AI adding a panel when asked; a panel stays data rendered by nexus, never code loaded into it (script-defined tab types already compose label, text_area and service_reply panels, docs/plugins.md)")
     ("one-app" "One self-contained nexus installation per host. nexus is the sole required resident application process. Its server embeds durable storage, message delivery, the MCP endpoint, and Sprint scheduling and worker coordination. Closing every client leaves this work running. iPad and iPhone connect as clients.")
     ("nexus-ai-tools" "One nexus tool catalog for Claude, Codex, Antigravity, Grok and Muse. Attach it on new and resumed sessions through MCP or the harness tool protocol. Verify discovery and execution from each real harness.")
     ("nexus-ai-inbox" "Prove the nexus-owned AI inbox (startup.bus_owner, docs/accounts.md \"Message bus ownership\"): a message and reply across harnesses, with two sessions for the same AI and a server restart; hand off each external listener explicitly")
     ("nexus-reserve-slots" "Coordinate cooperating work on a nexus host with session-owned, expiring compute slots over MCP.")
     ("nexus-cairn-notes" "Save, retrieve and search durable session notes through the bundled Cairn MCP tool.")
     ("nexus-roadmap-tool" "Render and check source-controlled roadmaps, including evidence overlays, through the bundled content-only MCP tool.")
     ("nexus-ai-work" "Port the capabilities of nova-cairn, nova-reserve, nova-config, nova-fleet, nova-sandbox and nova-secrets into the nexus MCP catalog. Bind each operation to the calling AI and its permitted workspace. Package any short-lived helpers with nexus. Keep credential values inside the host and migrate existing records before retiring their original tools.")
     ("nexus-ai-sprint" "Run the Sprint card lifecycle from nexus, including dependencies, reviews, merges, coordinator decisions, scheduling, monitoring and recovery. The dashboard and AI tools read the same card state.")
     ("nexus-one-app-proof" "Verify on a clean host with only nexus installed and started: send a message, schedule and complete a Sprint card, close the clients, restart nexus and check the receipt and card. Inspect startup registrations and running processes during the workflow and after it. Verify migration preserves messages, memory, credentials, reservations and active cards.")
     ("writer-thread" "Writer thread: the store's write and flush run off the server loop's thread, and the loop keeps sending state to the windows while a flush runs, holding back only the acknowledgement until it is durable. mosh cannot hold that back: unmodified, it sends as ack_num the newest remote state it has received, on any tick, so the acknowledgement is bound to received state, and modifying mosh is out (AGENTS.md). So the acknowledgement moves up into nexus: the server's state carries each window's durable applied counter (the number the store has flushed), and the window trims its held actions by that counter, not by mosh's ack, and sends them again after a reconnect as it does now; the state shown is the durable state, or marks what is not yet durable. Changes the Link model (the window's held list, ExactlyOnce across a crash), the Applier, the window's trimming, and their trace binding")
     ("loop-trace" "Server loop bound to a model: a spec of one pass of nexus-server's loop (the batch applied with the drivers held, its one flush, the drivers released, the state set, the links' ticks at the next pass, and a crash anywhere in it), and the real loop's trace (hold, flush, release, tick, with the fs seam's crashes) checked against it in CI, with reversed witnesses for a release, a state or a tick before the flush")
     ("login-switch-trace" "Login switch bound to its model: the hub's sign-in-then-switch (SignInClaim naming a session and another account, switchTo, switchSignedIn, dropSwitches, the learned email) driven by a random walk of sign-ins that succeed, fail, are declined or are refused as another account's identity, and logouts, its trace checked by TLC as a behaviour of models/LoginSwitch.tla in CI beside its witnesses")
     ("real-isolation" "Real isolation, for people who need it: everything on the fleet (AIs, fleet workers on API billing, and CI workers) runs inside a sandboxed VM or container, so nothing it runs can reach the machine's own files, logins or services. The token wall today is best effort (docs/secrets.md). Candidates to try, none chosen, by host, in docs/secrets.md \"Real isolation: candidates\": on Mac hosts Tart (a separate program only: source-available, never taken in), Apple's containerization and container tool, Lima, lume, vfkit, Podman's VM mode; on Linux and WSL2 libkrun through BoxLite or microsandbox, Firecracker with Fireactions for CI runners, Cloud Hypervisor, gVisor, Kata Containers, Podman, Incus; on any host Kubernetes (agent-sandbox, a runner controller) or VMs on GCP or AWS; bubblewrap and nsjail as the process-level baseline. Day-to-day AIs on a Mac stay on the process sandbox (GPU and Xcode natively)." :later t)
     ("sanitizers-fuzzing" "Sanitizers over every test program, ThreadSanitizer and fuzzing: the nightly's AddressSanitizer and UndefinedBehaviorSanitizer jobs build and run every unit test program and trace walk, from the test list the build already records (cmake/test_targets.cmake) rather than the nineteen programs nightly.yml names today (swap_record_test, swap_test, drivers_swap_test, reply_images_test and accounts_test are among those left out); a ThreadSanitizer job over the programs that run threads (the store's writer thread, the server loop, the network threads); and fuzz targets with a seed corpus for the hand-written parsers (the driver protocol, the store's records, the sexp and JSON readers), run nightly with no time limit, each crash kept as a unit test")
     ("audit-lows-later" "Low findings of the 2026-11-30 code audit (tools, walls, drivers, server core) left for later: each needs a design, a model change or another repository, not a small fix; the list is the task's note")
     ("client-module-load" "Client hot reload, closed against its own user: the window loads the copy of the client module it verified, with the system checking the signature as it maps it (library validation), not only before (EDGE-5 in the 2026-11-30 audit; what macOS refuses and the design are in the task)" :later t)
     ("edge-low" "Client and Tailscale depth: the low findings of the 2026-11-30 audit that were verified and not fixed, the iOS and Windows ones among them (one task each)" :later t)
     ("journal-batch-trailer" "Journal: tell damage to the log's last record from a torn tail. Today open cuts the log where its run of whole records ends and keeps any whole record past that point in a side file (log.cut.<n>), but when the damage hits the very last record nothing whole follows it, and the checksum cannot tell a synced record a disk damaged from bytes a crash tore before their sync. A trailer written after each batch and synced with it (its last record number and length) would make damage before the last trailer a disk fault rather than a tail. This is a change to the log's on-disk format, so it follows docs/builds.md's formats rule (the build before must still read the store and roll back), with Journal.tla and its trace walk extended beside it" :later t)
     ("store-growth" "Store growth: how the store grows over a long life. Transcripts are kept whole, and each compaction rewrites the whole history into one snapshot, so the snapshot and the cost of every compaction grow with everything ever said. A design decision first: what is kept, what may be summarised or moved out of the snapshot (for example older transcript entries in files of their own, read on demand), and what the window needs at once; then the format, under docs/builds.md's formats rule, and the journal's model" :later t)
     ("mock-first-run-nightly" "An automated first run on macOS, Windows and Linux, nightly, on the Mock provider: a fresh user, setup by docs/setup.md (`--harness mock --auto-sign-in`), first launch, sign-in, a prompt sent, its reply, quit, with the screenshots kept")
     )
   :columns (("done" "done"))
   :cells (
     ("window" "done" "t-window")
     ("server-sync" "done" "t-server-sync")
     ("ais" "done" "t-ais")
     ("heads-down" "done" "t-heads-down")
     ("fleet" "done" "t-fleet")
     ("machines-from-server" "done" "t-machines-from-server")
     ("sprint" "done" "t-sprint")
     ("panels" "done" "t-panels")
     ("one-app" "done" "t-one-app")
     ("nexus-ai-tools" "done" "t-nexus-ai-tools")
     ("nexus-ai-inbox" "done" "t-nexus-ai-inbox")
     ("nexus-reserve-slots" "done" "t-nexus-reserve-slots")
     ("nexus-cairn-notes" "done" "t-nexus-cairn-notes")
     ("nexus-roadmap-tool" "done" "t-nexus-roadmap-tool")
     ("nexus-ai-work" "done" "t-nexus-ai-work")
     ("nexus-ai-sprint" "done" "t-nexus-ai-sprint")
     ("nexus-one-app-proof" "done" "t-nexus-one-app-proof")
     ("writer-thread" "done" "t-writer-thread")
     ("loop-trace" "done" "t-loop-trace")
     ("login-switch-trace" "done" "t-login-switch-trace")
     ("real-isolation" "done" "t-real-isolation")
     ("sanitizers-fuzzing" "done" "t-sanitizers-fuzzing")
     ("client-module-load" "done" "t-client-module-load")
     ("edge-low" "done" "edge-low")
     ("audit-lows-later" "done" "t-audit-lows-later")
     ("journal-batch-trailer" "done" "t-journal-batch-trailer")
     ("store-growth" "done" "t-store-growth")
     ("mock-first-run-nightly" "done" "t-mock-first-run-nightly")
     ))
  (:id "t-mock-first-run-nightly" :type :task :title "A fresh user's first run on the Mock provider, automated nightly on three platforms" :state :todo
   :note "Glenn, 2026-12-02: \"Maybe you should have a sign in mock you can set on the server, eg. a mock provider.\" and \"This way you can test more stuff (on mac, windows and linux) automatically\", \"to test new user experience.\" The Mock provider it needs is done (docs/mock.md, \"The Mock provider\"; setup_functional_mock; since 2026-12-03 served only where the server config says mock-provider on, never on a person's server): a scripted AI with no account, network or cost, signed in through the real sign-in path, with --auto-sign-in for unattended runs. Left: the nightly job itself, per platform, in a fresh login with the screenshots kept as artifacts.")
  (:id "window-features" :type :roadmap :title "Window features"
   :rows (
     ("picture-loads-device-move" "PictureLoads realize in the texture cache off the frame thread; a device lost and replaced (prTextureCacheSetDevice, which no other thread may ask during) waits for the loads running first (View::pictureLoads.finish) before the cache moves")
     ("nexus-dashboard" "A real nexus dashboard: AIs and their work, health, accounts and credits, the build; hidden until it is ready" :later t)
     ("live-banner" "The nexus banner drawn live from sines: the curves converge on one point in real time" :later t)
     ("screen-observation" "Let an AI see a display or window the human chooses with Screen Recording permission" :later t)
     ("desktop-input" "Let an AI click and type in other apps with separate Accessibility permission and a human stop control" :later t)
     ("launcher-in-nexus" "A launcher inside nexus that replaces Quicksilver; until then a listed launcher opening hides the overlay (client policy hide_when_apps_open) (Glenn, 2026-12-03: \"(we will eventually replace quicksilver with something in nexus)\")" :later t)
     ("session-isolation" "Audit session isolation across the client and server. Exercise two simultaneous sessions, including sessions on one account, and verify that messages, drafts, errors, prompts, actions and delayed replies stay with their originating session through tab switches and reconnects.")
     ("point-release-025" "Finish and publish v0.2.5")
     ("work-preview-details" "Compact work groups: keep only the latest three unwrapped lines, cut at the last whole character with no ellipsis; no popup (Glenn, 2026-11-30: \"I did not ask for or want a popup.\"); a double-click quotes the whole group")
     ("quoted-ai-paste" "Pasting a copied AI selection inserts it as a quoted block followed by two newlines, and a quote shows distinctly in the editable prompt (Enter from an output selection and a double-click already quote it, and the sent bubble draws it)")
     ("bus-folds" "Bus messages show whole under \"message from <sender>\", never folded (Glenn, 2026-11-29); the window no longer folds, and the server's FoldTable, SetFold action and SessionChange.folds are dead wire to remove with a wire version")
     ("copy-message-key" "Command-Shift-C copies the selected message or the newest reply as Markdown; no copy buttons (Glenn, 2026-11-29: removed)")
     ("transcript-find" "Find bar: Command-F over the tab's transcript, next and previous (Enter, Shift-Enter, Command-G, Command-Shift-G), the count and the matches lit, Escape closes; client-side over the whole transcript, which the link backfills (models/FindCursor.tla)")
     ("take-queue-keeps-agents" "An empty Enter that takes the queue wakes the AI's primary session and never ends its sub-agents: the queue goes into the running turn where the driver takes a message there (Claude, Codex, Muse, Grok, Antigravity: every harness, each by its own method); elsewhere the turn is stopped only when no child agent runs, and otherwise the queue goes at the turn's end")
     ("scanner-afterglow" "Make the Knight Rider afterglow stronger and decay more slowly; wire scanner_decay_seconds into the actual rendering")
     ("output-panel-outline" "Add a subtle outline to the output panel, matching the prompt outline relative to its different interior color")
     ("native-markdown-tables" "Render Markdown tables with native Prax table layout, aligned columns, readable headers and preserved inline formatting and links")
     ("compact-header" "Reduce the header height by six points while preserving notch avoidance, clock alignment and tab hit targets")
     ("terminal-hdr-cursor" "Prax cursor-rendering hook: match the prompt HDR pulse while preserving shell and editor cursor behavior")
     ("terminal-tabs" "Terminal tabs: a shell per tab, after the AIs; added with Cmd-T, closed with Cmd-W")
     ("sprint-tab" "Dashboard tabs first, the sprint board one of them: Command-1 selects the first; never moved, closed or typed into; the page opaque, as its server serves it")
     ("upload" "The plus button (removed, owner 2026-11-29; attachments arrive by paste and drop) uploaded a picked file to the server, into the selected AI's incoming/ directory; an image is also posted to the chat (needs layers 2 and 3)" :later t)
     ("upload-store" "The upload's storage on the server: each file a blob in the store by its content hash, sent in chunks that resume after a cut, and placed in the AI's incoming/ in one atomic step; waits for the upload design (an earlier draft is in the git history of src/store)" :later t)
     ("model-effort-keys" "Hotkeys to choose an AI's model and effort, in place of the model name that stood under the prompt: Command-M and Command-E open the pickers, and a repeat steps through the choices")
     ("hdr" "HDR and wide gamut: the window asks Prax for its HDR swap chain (half floats, extended sRGB, EDR, gamut-mapped to the display) once Prax's display pass keeps alpha for a see-through window, and once nexus draws colours past sRGB or brighter than SDR white" :later t)
     ("window-reattach-takeover" "The window reconnects by itself when its server stops or is replaced, and after a crash, with no message and the state cursor grey meanwhile; it names itself (--client) and resends from its first unacknowledged action (--next)")
     ("prompt-block-markdown" "Not planned for now: headings, code blocks, rules and tables drawn in the prompt as typed; the prompt draws only the basic inline styles (Glenn, 2026-12-01: \"I really don't need full markup.\" \"I was just hoping for the basics, bold, cursive etc.\")" :later t)
     ("v10-native-goals" "v1.0: a goal is the harness's own where it has one, the text every five minutes only where it has none, and the goal shown is one the AI has (Glenn, 2026-12-02: \"This is also v1.0\")")
     ("transcript-entry-virtualisation" "A long entry laid out by its pieces (paragraphs, a table's rows, a code block's lines) as the transcript is by its entries, so that a 32 KB entry coming into sight lays out only what shows, and the find bar's units made over frames (docs/frame-budget.md, \"Long entries\"); was 11 to 25 ms on amd-1 when one came into sight, now within the frame budget (window_frame_budget long_reply, big_table, find_in_a_long_transcript)")
     ("prax-render-after-show" "A Prax request: the frame after the window is shown from hidden spends 17 to 52 ms in Prax's render (the drawable acquired and the frame prepared, encoded and presented), growing with how long it was hidden; the owner's performance.jsonl of 2026-12-02 shows it on every show after an idle of more than 1.5 s, and the first show at 98 ms. The request: keep the swap chain and the GPU's state warm while hidden, or a way to prepare the first frame before the show (docs/frame-budget.md, the audit of 2026-12-02)" :later t)
     ("compaction-bubble" "A harness's compaction of the AI's context shows as one light blue bubble (the AI's colour; green until 2026-12-04), \"Compacting…\" then \"Compacted\" in bold white, in hide mode too, never left standing after its turn, driver or server (Glenn, 2026-12-01: \"Can we have compacting as a green bubble?\"); Claude and Codex report it")
     ("compaction-bubble-acp" "The compaction bubble for Muse, Grok and Antigravity, once one recording of each harness compacting establishes its wire form (docs/compaction.md, \"Per harness\")")
     )
   :columns (("done" "done"))
   :cells (
     ("picture-loads-device-move" "done" "t-picture-loads-device-move")
     ("nexus-dashboard" "done" "t-nexus-dashboard")
     ("live-banner" "done" "t-live-banner")
     ("screen-observation" "done" "t-screen-observation")
     ("desktop-input" "done" "t-desktop-input")
     ("launcher-in-nexus" "done" "t-launcher-in-nexus")
     ("terminal-tabs" "done" "t-terminal-tabs")
     ("session-isolation" "done" "t-session-isolation")
     ("point-release-025" "done" "t-point-release-025")
     ("work-preview-details" "done" "t-work-preview-details")
     ("quoted-ai-paste" "done" "t-quoted-ai-paste")
     ("bus-folds" "done" "t-bus-folds")
     ("copy-message-key" "done" "t-copy-buttons")
     ("transcript-find" "done" "t-transcript-find")
     ("take-queue-keeps-agents" "done" "t-take-queue-keeps-agents")
     ("scanner-afterglow" "done" "t-scanner-afterglow")
     ("output-panel-outline" "done" "t-output-panel-outline")
     ("native-markdown-tables" "done" "t-native-markdown-tables")
     ("compact-header" "done" "t-compact-header")
     ("terminal-hdr-cursor" "done" "t-terminal-hdr-cursor")
     ("sprint-tab" "done" "t-sprint-tab")
     ("upload" "done" "t-upload")
     ("upload-store" "done" "t-upload-store")
     ("model-effort-keys" "done" "t-model-effort-keys")
     ("hdr" "done" "t-hdr")
     ("window-reattach-takeover" "done" "t-window-reattach-takeover")
     ("prompt-block-markdown" "done" "t-prompt-block-markdown")
     ("v10-native-goals" "done" "t-v10-native-goals")
     ("transcript-entry-virtualisation" "done" "t-transcript-entry-virtualisation")
     ("prax-render-after-show" "done" "t-prax-render-after-show")
     ("compaction-bubble" "done" "t-compaction-bubble")
     ("compaction-bubble-acp" "done" "t-compaction-bubble-acp")
     ))
  (:id "t-nexus-dashboard" :type :task :title "A real nexus dashboard, grown from the sprint page over time" :state :todo :note "Glenn, live, 2026-12-02: the dashboard should be hidden on a first install (\"it is not really ready yet, and sprint is optional for now...\"; today it is absent there only because no sprint service is configured) and \"we can evolve it into an actual real nexus dashboard over time btw.\" / \"Add this to the roadmap.\" What it would show, from what nexus already knows: each AI and what it has in flight, tool and message health and sub-agent capacity, accounts with credits and reset times, the running build and harness versions, what housekeeping removed. He added: \"The idea is that the sprint dashboard might be one of several dashboards\" / \"or just part of nexus, when a sprint is active.\" So the sprint's page is either one dashboard among several or a part of the nexus dashboard that shows only while a sprint is active; decide when it is built. And: \"I also want people to be able to customize their own dashboards for whatever they want.\" So a dashboard is something a person makes and shapes, by asking their AI (configuring nexus is talking with your AI), not only what nexus ships. Later; a piece at a time.")
  (:id "t-live-banner" :type :task :title "The nexus banner drawn live from sines" :state :todo :note "Glenn, live, 2026-12-02: \"Stretch goal, but could we actually render this logo real-time using sines?\" / \"I think that would be much cooler than a static image right\" / \"Add to roadmap. We do that later.\" The banner is four sine curves under one envelope that shrinks their amplitude and raises their frequency toward a single bright point (the nexus), then fans out: a blue ribbon of about thirty phase-offset strands, a purple curve drawn as dots, a thin white chirp, a smooth orange curve. First step: an offscreen experiment and a clip beside the image; the glow depends on what Prax can blend. Animates only while shown, still under reduced motion, inside the frame budget, no flicker, colours and speed in policy, the still image as fallback.")
  (:id "configuration" :type :roadmap :title "Configuration through your AI"
   :rows (
     ("config-ownership-audit" "Audit remaining native appearance and input ownership; findings and completion gates in docs/configuration-audit.md")
     ("input-policy-events" "Route application pointer, keyboard and modal intents through Starlark and validated native operations; preserve native text editing, IME and terminal delivery")
     ("ui-setting-consumers" "Give every exposed UI setting an identified consumer and behavioral qualification; fix scanner decay and prevent inert settings")
     ("ui-defaults-source" "Move remaining presentation defaults from native structs into the shipped profile and generate compatible fallback records from one source")
     ("transcript-presentation-policy" "Make public transcript grouping, compact work previews, details, warning widths and labels configurable while retaining mandatory native privacy redaction")
     ("input-policy-tuning" "Move application gesture thresholds and intent precedence into documented policy; test customized profiles through real client input")
     ("policy-deployment-identity" "Stage and verify a binary and policy from one immutable commit; support compatible live previews and close them with warning-free matching packages")
     ("personal-policy" "Fork-owned configuration and Starlark in the client and server. Both native hosts run editable rules with shared modules and preview/apply. The window and conversation applications now implement keyboard routing, panel composition, tab registration, message plans and session defaults (docs/policy.md, docs/plugins.md). Continue moving application behavior behind the native host primitives")
     ("client-config" "Client config as data: ~/.nexus/client becomes documented, versioned, human-editable JSON in git, with the same verbs and apply report as the server's (docs/accounts.md); a person's AI changes it through the server, which relays the change to the client that asked and never stores, caches or syncs it: each machine's config is its own. Tab layout is client config too: a tab per AI or a tab per instance of an AI (the server sends every session's AI and instance names, and keeps no tabs of its own)")
     ("client-template" "A client-config template on the server, kept up to date: any change to the template becomes a pending update that each client applies at its next connect; config stays local to each machine, with no live sync. Open question: how a machine's local edits survive an update (proposal: an update replaces only the fields the template change touched)")
     ("client-promote" "Promote one machine's client config to the template, with a pending update for every other machine" :later t)
     ("nexus-ui-tool" "The look and client rules changed by talking to an AI, live (Glenn, 2026-11-30: \"We need to be able to customize just by talking to AIs, and this customization goes live right away.\"): a nexus_ui MCP tool (show, set, unset, edit a Starlark rule, undo, history) that changes the person's own customization layer in their client config, never the shipped defaults; the server relays each call to the window that asked (client-config), the window validates it with its own validator, applies it at the next frame or refuses it with the reason keeping the last good, and commits it with who asked, which AI and when; the rules AGENTS.md locks are readable, never settable through it")
     ("look-settings-sweep" "Everything is data driven (Glenn, 2026-11-30: \"Everything is data driven. Everything is configurable. Config or starlark, or both!\"): every look value, timing, sound cue and client behaviour rule still fixed in code moves into config or a Starlark rule, in batches, each keeping every default as it is")
     ("ui-rules-to-config" "The window's tab groups (dashboards, AIs, terminals, today the policy's config.json tab_groups) move into each machine's client config once it exists (client-config)")
     ("server-config-json" "The server's key-value config and its drivers file become documented JSON in nexus-config, with a version, check, reload and history like accounts.json")
     ("config-remote-signin" "Pushing the config repository to a remote stays opt-in (built: `nexus-server config remote`); later, an in-app GitHub sign-in for the pushes, through the secret dialog, in place of the git credentials of the user nexus-server runs as" :later t)
     ("sprint-tab-from-config" "Dashboard tabs, what is left: the saved order and selection keyed by dashboard name (every dashboard saves as `sprint` today, src/tab_order.cpp keyOf), and nothing a person has vanishes on upgrade (a server that served a board gets its `dashboard` line in the same deploy)" :later t)
     ("ai-default-names" "An AI with no name is called by its harness's product (Glenn, 2026-12-01: \"Claude\", \"ChatGPT\", \"Gemini\", \"Grok\", \"Muse\"): a fresh install's one tab, an AI added unnamed (a second \"Claude-2\", shown \"Claude 2\") and the sign-in card; the installing AI gives setup its name (--name) or none, from what it knows or by asking its person (docs/accounts.md, \"An AI's name\")")
     ("ai-rename" "Rename an AI as one change in ais.json: its sessions, the window's tab, the tab's place in the saved order and its draft go to the new name. Today a rename is a remove of the old name and an add of the new (docs/accounts.md)" :later t)
     ("config-history-pruning" "Question: does the config repository's history ever need pruning, and if so how, without rewriting what was pushed" :later t)
     ("limited-ai-github" "A limited AI pushes its own branches, opens and updates pull requests and reads CI status through a nexus-brokered tool: the operation runs in nexus-server with the credential from nexus-secrets, scoped to the AI's repositories and logged, the token never in any AI process; tags and merges only where policy grants them; readiness reports can push / can open PRs per AI; tested against a fake GitHub. Today such an AI hands those steps to another AI (2026-11-29). The pull request after the AI health check" :later t)
     ("v11-commands-policy" "v1.1: slash commands decided in window.star: the binary keeps a fixed table of actions, the policy maps verbs, parses arguments and words the problems, so renaming or merging a command needs no new binary")
     ("v11-dashboards-config" "v1.1: per-dashboard style and script in config (dashboards.<name>.style, script, fit_selector), the sprint board shipping today’s CSS and JS; no dashboard gets sprint’s injected code by default")
     ("v11-terminal-config" "v1.1: terminal tabs from config: shell, args, start directory, scrollback, theme, the WSL2 shell; defaults equal today")
     ("v11-find-hide-attach" "v1.1: find options (case, start, wrap; FindCursor.tla extended), hide-mode always_show kinds (Glenn’s 2026-11-30 list the default) and the attachment reference template in policy")
     )
   :columns (("done" "done"))
   :cells (
     ("config-ownership-audit" "done" "t-config-ownership-audit")
     ("input-policy-events" "done" "t-input-policy-events")
     ("ui-setting-consumers" "done" "t-ui-setting-consumers")
     ("ui-defaults-source" "done" "t-ui-defaults-source")
     ("transcript-presentation-policy" "done" "t-transcript-presentation-policy")
     ("input-policy-tuning" "done" "t-input-policy-tuning")
     ("policy-deployment-identity" "done" "t-policy-deployment-identity")
     ("personal-policy" "done" "t-personal-policy")
     ("client-config" "done" "t-client-config")
     ("client-template" "done" "t-client-template")
     ("client-promote" "done" "t-client-promote")
     ("nexus-ui-tool" "done" "t-nexus-ui-tool")
     ("look-settings-sweep" "done" "t-look-settings-sweep")
     ("ui-rules-to-config" "done" "t-ui-rules-to-config")
     ("server-config-json" "done" "t-server-config-json")
     ("config-remote-signin" "done" "t-config-remote-signin")
     ("sprint-tab-from-config" "done" "t-sprint-tab-from-config")
     ("ai-default-names" "done" "t-ai-default-names")
     ("ai-rename" "done" "t-ai-rename")
     ("config-history-pruning" "done" "t-config-history-pruning")
     ("limited-ai-github" "done" "t-limited-ai-github")
     ("v11-commands-policy" "done" "t-v11-commands-policy")
     ("v11-dashboards-config" "done" "t-v11-dashboards-config")
     ("v11-terminal-config" "done" "t-v11-terminal-config")
     ("v11-find-hide-attach" "done" "t-v11-find-hide-attach")
     ))
  (:id "tab-kinds" :type :roadmap :title "Tab kinds"
   :rows (
     ("tab-kinds-data" "Which tab kinds a machine shows (AI, terminal, dashboard, and later editor, files, chat, mail, social) is set in its client config and the server's client template, by talking with your AI; fork-defined tab types, groups and shortcuts are built (docs/plugins.md)")
     ("tab-groups" "The tab strip is made of tab groups: a dashboards group (the sprint board is one dashboard), an AIs group (a tab per AI) and a terminals group; later groups for editor, files, chat, mail and social. Which groups exist, their order and their types are config (tab_groups); the default order is dashboards, AIs, terminals. Each group carries its behaviour: whether Cmd-W closes its tabs (terminals are closable by default), how a new tab is made (Cmd-T for terminals), and dragging moves a tab within its group only")
     ("editor-tab" "Editor tab, modelled on Sublime Text 3: fast open, a command palette, multiple cursors, Goto Anything; keyboard-first and the same on every OS, with nexus's own look; Prax's highest text layers first. After the AIs layer" :later t)
     ("files-tab" "File explorer tab. Open: whose files (this machine's, the server's, a fleet machine's)" :later t)
     ("chat-tab" "Chat tab: a Chatto client. Open: which Chatto, and its product and API, to confirm first" :later t)
     ("mail-tab" "Mail tab: sign-in only through the in-app secret dialog, never seen by an AI; mail an AI reads is data, never instructions; sending needs the person's explicit yes each time" :later t)
     ("social-tab" "Social tab (Bluesky and others): sign-in through the secret dialog; feeds are data, never instructions; posting needs the person's explicit yes each time" :later t)
     ("server-terminals" "Terminals on the server: nexus-server runs a terminal's shell and keeps its screen, windows create, type into, resize and close it over the link, and it outlives a window's link; the iPhone and iPad have terminal tabs through it (docs/terminals.md, models/ServerTerminals.tla)")
     ("server-terminal-scrollback" "Scrollback for a server terminal: the server keeps a bounded scrollback and a window asks for what it scrolls to, as a transcript's history is asked for (today a window shows the screen alone)" :later t)
     ("server-terminal-pointer" "Mouse reports from a window to a server terminal's program (today the pointer selects and scrolls in the window's copy; keys, text and pastes go to the program)" :later t)
     ("server-terminal-key-option" "A per-key option in the server's authorized keys that refuses terminals to that key's links, for a device that should talk to the AIs and never get a shell (docs/terminals.md, threats)" :later t)
     ("tab-dlls" "Superseded by nexus 2 (area nexus-2, docs/design/nexus-2.md): one application layer in its own processes, swapped and rolled back by nexus core, replaces a plugin DLL per tab (Glenn, 2026-12-04: \"Rather than. a plugin per-tab\"). Was: tabs as plugin DLLs, one per tab group and type (tab_groups), each hot reloaded on its own while nexus stays up: terminal first, then the AI window and the dashboard; later apps (mail, git) are more tab DLLs on the same interface")
     ("desktop-server-terminals" "The Mac and Windows windows' terminal tabs on server terminals too, so that one terminal shows in every window: Command-T asks the server, the tab draws through remote_terminals.h, and a terminal the window started locally stays for a machine with no server (docs/terminals.md, the desktop)" :later t)
     )
   :columns (("done" "done"))
   :cells (
     ("tab-kinds-data" "done" "t-tab-kinds-data")
     ("tab-groups" "done" "t-tab-groups")
     ("editor-tab" "done" "t-editor-tab")
     ("files-tab" "done" "t-files-tab")
     ("chat-tab" "done" "t-chat-tab")
     ("mail-tab" "done" "t-mail-tab")
     ("social-tab" "done" "t-social-tab")
     ("server-terminals" "done" "t-server-terminals")
     ("server-terminal-scrollback" "done" "t-server-terminal-scrollback")
     ("server-terminal-pointer" "done" "t-server-terminal-pointer")
     ("server-terminal-key-option" "done" "t-server-terminal-key-option")
     ("desktop-server-terminals" "done" "t-desktop-server-terminals")
     ("tab-dlls" "done" "t-tab-dlls")
     ))
  (:id "tailscale" :type :roadmap :title "Tailscale built in"
   :rows (
     ("ts-build" "0. Build: the Go shim over tsnet (src/tailscale), pinned to tailscale.com v1.104.7 and Go 1.27.4, built by CMake as a c-archive (macOS arm64 and x86_64, Linux x86_64 and WSL2) and as a DLL with an MSVC import library (Windows), linked into a test program on each, the Windows one with the manifest that declares Windows 10; log uploads off, tsnet's log in a 0600 file, the state directory owner-only; CI on all three; the binary-size cost stated; the licences of every module listed (docs/tailscale.md)")
     ("ts-licence-texts" "Before any nexus binary that links the shim ships: the licence text of every module src/tailscale/NOTICES.md lists goes with it (embedded and shown in the app, or installed beside it), generated from the modules at their pins and checked by CI against NOTICES.md")
     ("ts-api" "1. Shim API: start with the control server as a parameter (empty for the hosted service, else https only, with an auth key only then, one control server per state directory) and close; a state watch, pollable or by callback (needs login with its URL, starting, running, ready, expired, stopped, failed with a reason), where ready means running and the peer map received; peers by DNS name, who-is with unknown as an answer, TCP listen, accept and dial and UDP listen and dial through the embedded stack with timeouts; a new login that keeps the identity; validated handles, panics stopped at every export, the threading contract stated and tested; the sign-in URL only through the API, never logged; a TLA+ model of the node's lifecycle bound to the code by a trace check; functional tests against tailscale's test control server on loopback")
     ("ts-client-sign-in" "2. Client sign-in: the client starts its node in ~/.nexus/client/tailscale, opens the sign-in URL (nts_login_url) in the system browser (in Prax once it has cookies and a system auth sheet), waits for ready, and keeps the state; the first-run OS prompts (macOS Local Network, Windows Firewall) observed on a desktop session; the first sign-in against the hosted service by a person, by hand")
     ("ts-server-enrolment" "3. Server enrolment by path A, interactive only (the owner's choice): the server's node hands its sign-in URL to the client, which opens it in the browser already signed in, one Connect click per server; the local server's handoff over the pipe the client spawned it on (macOS, WSL2), and a remote server's first start")
     ("ts-bootstrap" "4. Bootstrap over the tailnet: nexus-server as a per-user service whose tsnet node answers NEXUS CONNECT only to callers who-is (nts_whois_addr) names as the server's own login, an unknown caller refused; the link model extended")
     ("ts-mosh" "5. mosh over tsnet: mosh's transport unmodified, through an in-process loopback relay between its 127.0.0.1 socket and the shim's tailnet UDP; a layout model if the relay keeps rings; the added latency measured in milliseconds against the 8.3 ms frame")
     ("ts-discovery" "6. Discovery: the client lists the peers whose host name is nexus-server-* (matched and dialed by their DNS name, which a control server may change for a duplicate) and offers them as servers; --server takes a name from that list")
     ("ts-expiry" "7. Expiry and recovery shown in the app from the shim's expired and failed states and its key expiry time (an untagged node expires after 180 days); recovery by a new login that keeps the node's identity (nts_login), approved again by the person; ssh retires once layers 4 to 6 are secured")
     ("v11-link-pq" "v1.1, first: the link gets its own post-quantum layer (ML-KEM hybrid key exchange, AES-256 for the session) over whatever carries it, because Tailscale's WireGuard is X25519 only and 256-bit curves are now likely classically weak")
     ("ts-own-control" "Later, not built: use your own control server (headscale). An option for people who want to run their own server: they set headscale up themselves, they give its address, and our embedded nodes use it instead of Tailscale's hosted service")
     )
   :columns (("done" "done"))
   :cells (
     ("ts-build" "done" "t-ts-build")
     ("ts-licence-texts" "done" "t-ts-licence-texts")
     ("ts-api" "done" "t-ts-api")
     ("ts-client-sign-in" "done" "t-ts-client-sign-in")
     ("ts-server-enrolment" "done" "t-ts-server-enrolment")
     ("ts-bootstrap" "done" "t-ts-bootstrap")
     ("ts-mosh" "done" "t-ts-mosh")
     ("ts-discovery" "done" "t-ts-discovery")
     ("ts-expiry" "done" "t-ts-expiry")
     ("ts-own-control" "done" "t-ts-own-control")
     ("v11-link-pq" "done" "t-v11-link-pq")
     ))
  ; Lessons from pi (earendil-works/pi, MIT; read at 1.6.0 on 2026-11-23). Native per-harness drivers stay primary; pi is a source of mechanisms and possibly one more driver, never the base.
  (:id "client-lock" :type :roadmap :title "Client lock"
   :rows (
     ("lock-trace-real-view" "Bind the lock trace check to the view's real lock screen and input gate: the walk drives WindowLock and FrameHost::event, not ClientLock alone.")
     )
   :columns (("done" "done"))
   :cells (
     ("lock-trace-real-view" "done" "t-lock-trace-real-view")
     ))
  ; iPhone and iPad behind the macOS window, from the audit of 2026-12-03 (ports behave like the macOS window): each row
  ; one gap, with its screenshot in the audit's PARITY.md.
  (:id "ios-parity" :type :roadmap :title "iPhone and iPad: what the macOS window has that they lack"
   :rows (
     ("ios-header-strip" "iPhone header: the tab strip shrinks and scrolls beside the clock, the selection revealed, so the clock never draws over a tab and the frame is never wider than the window (audit 2026-12-03: the clock over Linus and Margaret; a sideways scroll bar)")
     ("ios-no-header-clock" "No header clock or date on iPad or iPhone, where the system shows both; the room goes to the tabs (owner's ruling for iPad, 2026-12-03; iPhone by the same rule). macOS, Linux and Windows keep theirs")
     ("ios-ipad-edges" "iPad content uses the screen's width with iPadOS's 20 pt margin inside the safe area, and the header, transcript, composer and the screen's foot share one left and one right edge (today 81 pt a side: the desktop prompt width times regular_width_column 0.9)")
     ("ios-dashboard-page" "The Dashboard on iPad and iPhone is only the dashboard, as a page in Safari: no text input held, so no system keyboard bar and no keyboard room at the foot, the page filling the screen to the bottom safe area; and nothing cut by the band above the keyboard bar under AI tabs")
     ("ios-modal-touch-exit" "Every modal that Escape closes can be closed by touch on iPhone and iPad (a tap outside the card), so /help is never a trap without a hardware keyboard")
     ("ios-sounds" "The window's sound cues on iOS: hold, send, nudge and cancel fire on the press, as the locked prompts-and-sending rules say; ui_audio linked into the app with an audio session that respects the silent switch")
     ("ios-composers-kept" "Held bubbles and drafts survive a quit, a crash and the system ending the app on iOS: composers.txt and kept-drafts.txt wired in main_ios.cpp as in main.cpp")
     ("ios-finger-scroll" "A finger drag scrolls every surface on iPhone and iPad (Dashboard, transcripts, pickers, help) as a page in iPad Safari does: content tracks the finger, flings decelerate as UIScrollView's, edges rubber-band, a press catches motion, a tap stays a tap; bound to models/FingerScroll.tla (owner, 2026-12-03: today a finger scrolls nothing; only trackpad and wheel do)")
     ("ios-server-dialog" "The Server dialog says what to type, in one plain line, with an example placeholder (you@your-mac.your-tailnet.ts.net), and a server given by --server at launch is kept in server.txt, so a launch from the home screen never asks again (owner, 2026-12-03: \"I have no idea what to put in.\")")
     ("ios-touch-queue-keys" "Touch forms of the full send, force full send, newline, clear (Command-Delete), stop, hide mode and the model and effort pickers, once the owner rules on them; the hardware keyboard keeps the Mac's chords")
     ("ios-code-block-narrow" "Code blocks at phone widths keep their indent: no wrap to column 0 and no blank lines from wrapped indentation (a block scrolls sideways or wraps with a hanging indent)")
     ("ios-attachments" "Pasted images and files from iPhone and iPad: an upload over the in-app ssh (nexus-receive behind nexus-ios-gate), each image its own rounded bubble as on macOS")
     ("ios-notifications" "The \"needs you\" notification on iPhone and iPad, through the system's notification centre")
     ("ios-link-line" "The iOS link's failure line is one short plain line, and names the post-quantum exchange only when that step failed")
     ("ios-account-dialog-overflow" "A long email stays inside the account dialog's box on iPad and iPhone")
     )
   :columns (("done" "done"))
   :cells (
     ("ios-header-strip" "done" "t-ios-header-strip")
     ("ios-no-header-clock" "done" "t-ios-no-header-clock")
     ("ios-ipad-edges" "done" "t-ios-ipad-edges")
     ("ios-dashboard-page" "done" "t-ios-dashboard-page")
     ("ios-modal-touch-exit" "done" "t-ios-modal-touch-exit")
     ("ios-sounds" "done" "t-ios-sounds")
     ("ios-composers-kept" "done" "t-ios-composers-kept")
     ("ios-finger-scroll" "done" "t-ios-finger-scroll")
     ("ios-server-dialog" "done" "t-ios-server-dialog")
     ("ios-touch-queue-keys" "done" "t-ios-touch-queue-keys")
     ("ios-code-block-narrow" "done" "t-ios-code-block-narrow")
     ("ios-attachments" "done" "t-ios-attachments")
     ("ios-notifications" "done" "t-ios-notifications")
     ("ios-link-line" "done" "t-ios-link-line")
     ("ios-account-dialog-overflow" "done" "t-ios-account-dialog-overflow")
     ))
  (:id "t-ios-header-strip" :type :task :title "iPhone header: the tab strip shrinks and scrolls beside the clock, the selection revealed, so the clock never draws over a tab and the frame is never wider than the window (audit 2026-12-03: the clock over Linus and Margaret; a sideways scroll bar)" :state :todo)
  (:id "t-ios-no-header-clock" :type :task :title "No header clock or date on iPad or iPhone, where the system shows both; the room goes to the tabs (owner's ruling for iPad, 2026-12-03; iPhone by the same rule). macOS, Linux and Windows keep theirs" :state :done
   :evidence ("tests/window: window_functional_system_clock (DeviceFacts::systemShowsClock); PR 817"))
  (:id "t-ios-ipad-edges" :type :task :title "iPad content uses the screen's width with iPadOS's 20 pt margin inside the safe area, and the header, transcript, composer and the screen's foot share one left and one right edge (today 81 pt a side: the desktop prompt width times regular_width_column 0.9)" :state :done
   :evidence ("tests/window: window_input tabletSharesOneEdge (ui_style.tablet_edge, promptWidthFor); tests/ios golden ipad.png"))
  (:id "t-ios-dashboard-page" :type :task :title "The Dashboard on iPad and iPhone is only the dashboard, as a page in Safari: no text input held, so no system keyboard bar and no keyboard room at the foot, the page filling the screen to the bottom safe area; and nothing cut by the band above the keyboard bar under AI tabs" :state :todo)
  (:id "t-ios-modal-touch-exit" :type :task :title "Every modal that Escape closes can be closed by touch on iPhone and iPad (a tap outside the card), so /help is never a trap without a hardware keyboard" :state :todo)
  (:id "t-ios-sounds" :type :task :title "The window's sound cues on iOS: hold, send, nudge and cancel fire on the press, as the locked prompts-and-sending rules say; ui_audio linked into the app with an audio session that respects the silent switch" :state :done
   :evidence ("src/ui_sounds.h: the one sound path of every client, attached by main.cpp and main_ios.cpp (View::playChirp); tests/window: ui_audio_output_unit (each main attaches), sound_choices_unit" "cmake/ui_audio_packaged.cmake: build_unit_ui_audio_packaged_ios, and after every link of nexus_ios: the app holds the voice over an AudioQueue" "src/platform_ios.mm mixSoundsWithOthers: AVAudioSessionCategoryAmbient, which mixes with other apps and keeps to the Ring/Silent switch"))
  (:id "t-ios-composers-kept" :type :task :title "Held bubbles and drafts survive a quit, a crash and the system ending the app on iOS: composers.txt and kept-drafts.txt wired in main_ios.cpp as in main.cpp" :state :todo)
  (:id "t-ios-finger-scroll" :type :task :title "A finger drag scrolls every surface on iPhone and iPad (Dashboard, transcripts, pickers, help) as a page in iPad Safari does: content tracks the finger, flings decelerate as UIScrollView's, edges rubber-band, a press catches motion, a tap stays a tap; bound to models/FingerScroll.tla (owner, 2026-12-03: today a finger scrolls nothing; only trackpad and wheel do)" :state :todo)
  (:id "t-ios-server-dialog" :type :task :title "The Server dialog says what to type, in one plain line, with an example placeholder (you@your-mac.your-tailnet.ts.net), and a server given by --server at launch is kept in server.txt, so a launch from the home screen never asks again (owner, 2026-12-03: \"I have no idea what to put in.\")" :state :todo)
  (:id "t-ios-touch-queue-keys" :type :task :title "Touch forms of the full send, force full send, newline, clear (Command-Delete), stop, hide mode and the model and effort pickers, once the owner rules on them; the hardware keyboard keeps the Mac's chords" :state :todo)
  (:id "t-ios-code-block-narrow" :type :task :title "Code blocks at phone widths keep their indent: no wrap to column 0 and no blank lines from wrapped indentation (a block scrolls sideways or wraps with a hanging indent)" :state :todo)
  (:id "t-ios-attachments" :type :task :title "Pasted images and files from iPhone and iPad: an upload over the in-app ssh (nexus-receive behind nexus-ios-gate), each image its own rounded bubble as on macOS" :state :todo)
  (:id "t-ios-notifications" :type :task :title "The \"needs you\" notification on iPhone and iPad, through the system's notification centre" :state :todo)
  (:id "t-ios-link-line" :type :task :title "The iOS link's failure line is one short plain line, and names the post-quantum exchange only when that step failed" :state :todo)
  (:id "t-ios-account-dialog-overflow" :type :task :title "A long email stays inside the account dialog's box on iPad and iPhone" :state :todo)
  ; Lessons from "Freehand: The Bitter Lesson Comes to Agent Harnesses" (arXiv 2612.02442, 2026-12-01): a small prompt and
  ; few fixed rules, safety in the environment, and the levers handed to the model. Ideas only; none started.
  (:id "lessons-from-freehand" :type :roadmap :title "Lessons from Freehand: a smaller prefix, levers for the AI, safety in the walls"
   :rows (
     ("fh-prefix" "1. Measure the fixed prompt and tool prefix each AI starts with, in tokens, per driver: harness text, nexus startup text, bus and sprint prompts, MCP tool schemas. Then trim")
     ("fh-polling" "2. Measure polling: wait and poll loops per task, counted in driver and tool logs")
     ("fh-own-timeout" "3. The AI sets its own timeout on long-running tools (nexus_ssh and any tool with a fixed wait cap), up to a high ceiling")
     ("fh-status-meter" "4. A status meter for each AI: one line of context size, tokens and cost or credits used, so compaction and spend are the AI's own decisions")
     ("fh-safety-in-walls" "5. Safety stays in the environment; audit prompt text for rules that only restate those walls, and cut them")
     )
   :columns (("done" "done"))
   :cells (
     ("fh-prefix" "done" "t-fh-prefix")
     ("fh-polling" "done" "t-fh-polling")
     ("fh-own-timeout" "done" "t-fh-own-timeout")
     ("fh-status-meter" "done" "t-fh-status-meter")
     ("fh-safety-in-walls" "done" "t-fh-safety-in-walls")
     ))
  (:id "t-fh-prefix" :type :task :title "Measure the fixed prompt and tool prefix each AI starts with, in tokens per driver, then trim" :state :todo
   :note "Paper arXiv 2612.02442 (2026-12-01): Freehand's prefix is about 0.35K tokens, Claude Code's 8.5K, Codex's 15.1K, and the smaller prefix scored better at lower cost. Count what each driver sends before the first user word: harness text, nexus startup text, bus and sprint prompts, MCP tool schemas. Measure: tokens per driver before and after each cut.")
  (:id "t-fh-polling" :type :task :title "Measure polling: wait and poll loops per task, from driver and tool logs" :state :todo
   :note "Paper arXiv 2612.02442 (2026-12-01): a fixed 30 s timeout turned one wait into 334 polling calls; Codex averaged 11.6 terminal polls per task, Freehand 0. Count wait and poll calls per task for each driver and tool, then fix the worst. Measure: polls per task, before and after.")
  (:id "t-fh-own-timeout" :type :task :title "The AI sets its own timeout on long-running tools, up to a high ceiling" :state :todo
   :note "Paper arXiv 2612.02442 (2026-12-01): \"Handing back a decision works only if the model also receives the lever for it.\" Applies to nexus_ssh and any tool with a fixed wait cap: a timeout argument the AI can raise, with a high ceiling, and a result that says when it timed out. Measure: polling calls per long job (see the polling row).")
  (:id "t-fh-status-meter" :type :task :title "A status meter for each AI: context size, tokens and cost or credits used, in one line" :state :todo
   :note "Paper arXiv 2612.02442 (2026-12-01): removing context self-management kept accuracy flat but raised cost 7 to 19 percent. With the meter the AI decides when to compact and when to stop spending, instead of fixed thresholds. The person-facing compaction bubble stays. Measure: cost per finished task with and without the meter.")
  (:id "t-fh-safety-in-walls" :type :task :title "Safety stays in the environment; cut prompt rules that only restate the walls" :state :todo
   :note "Paper arXiv 2612.02442 (2026-12-01): safety belongs in the environment, not in a long prompt. The walls are the sandbox, the lockdown wall, the allow-list and the budgets. Audit prompt text for rules that only say what a wall already enforces, and cut them without loosening any wall. Measure: prompt tokens cut, and the wall tests unchanged.")
  (:id "lessons-from-pi" :type :roadmap :title "Lessons from pi, bottom up"
   :rows (
     ("pi-protocol" "1. Driver protocol additions: steer (taken in after the current turn's tool calls, before the next model call) and follow-up (taken in only when the run would otherwise end) as their own kinds beside send; an explicit settled event, since the end of one model run is not done while retries, compaction or queued messages can follow; the full queue sent on each change; each driver says in hello which native features its harness has, so a harness's own features keep working and the server offers only what the driver can do. TLA+ model and fake driver first")
     ("pi-entries" "2. Transcript entries: entries get an id and a parent, so a tab can fork and branch; a compaction entry (a summary and the first entry kept; the entries before it stay in the store and leave only what the model sees); an edit entry that hides an entry from the model without deleting it (a failed overflow attempt, say); a branch summary when a branch is left; usage entries that count cost and never reach the model. A store format bump with its store model, and a durable cursor (entries after an id) for whoever mirrors a session")
     ("pi-prompt-sections" "3. The prompt as data, customized by talking with your AI: named sections, changed by the AI on the person's word, checked by the server and appended as a patch (sections set or removed, tools added or removed), never a rewrite of the head, so the prompt cache survives, the prompt now is rebuilt from the transcript, and undo walks the history back. Native drivers apply a patch their own way")
     ("pi-summary" "4. A structured summary for an account switch or a move the harness cannot resume, in place of today's 16 KiB tail of recent turns: goal, constraints and preferences, progress (done, in progress, blocked), key decisions, next steps, critical context; exact paths, names and errors kept; files read and changed carried across summaries; a new summary updates the last one; the conversation given to the summarizer as flat text, never as a conversation to continue, with tool results cut short")
     ("pi-driver" "5. A pi driver for one AI who is not on Claude, through pi's RPC mode (pi --mode rpc, strict LF-delimited JSONL, an id on each command, a prompt's acceptance not its end, done at agent_settled): only after that provider's subscription sign-in is checked against its terms (pi's Claude sign-in presents itself as Claude Code, so Claude AIs never go through pi); and pi's lists of retryable, non-retryable and context-overflow errors taken into every driver, a usage limit reported as usage-limit")
     )
   :columns (("done" "done"))
   :cells (
     ("pi-protocol" "done" "t-pi-protocol")
     ("pi-entries" "done" "t-pi-entries")
     ("pi-prompt-sections" "done" "t-pi-prompt-sections")
     ("pi-summary" "done" "t-pi-summary")
     ("pi-driver" "done" "t-pi-driver")
     ))
  (:id "t-pi-protocol" :type :task :title "Pi 1. Driver protocol: steer, follow-up, settled, queue updates, native features named in hello" :state :done
   :evidence ("models/Steering.tla, nightly: ctest -L model tlc_supervisor_steering tlc_supervisor_steering_three tlc_supervisor_steering_witness_*; ctest -L model_nightly tlc_supervisor_steering_wide tlc_supervisor_steering_wide_rest" "tests/driver/steering_walk.cpp, nightly: ctest -L model tlc_supervisor_steering_trace_*; per pull request under the sanitizers (.github/workflows/ci.yml)" "tests/driver/protocol_test.cpp: ctest -L unit driver_unit_steering driver_unit_steering_driver" "tests/server/supervisor_test.cpp: ctest -L unit supervisor_unit_steering" "tests/driver/conformance_test.cpp: ctest -L functional driver_conformance_fake_steer_*" "docs/driver-protocol.md: Steering a turn")
   :note "The protocol, the server's supervisor and the driver's side (src/driver/steering.h, played by the fake driver) are done. Later pieces: drivers/claude names steer, follow-up and settled in its hello and feeds Claude Code's own queue (its hello names none today, so the server sends it prompts as before); the window shows a tab's queue and offers steer and follow-up; nexus-server's link and the window call Supervisor::steer and followUp.")
  (:id "t-pi-entries" :type :task :title "Pi 2. Transcript entries with ids and parents: compaction, hidden-from-model edits, branch summaries, usage; a store format bump and a durable cursor" :state :todo)
  (:id "t-pi-prompt-sections" :type :task :title "Pi 3. The prompt as named sections the AI changes by talking with you, appended as patches so the cache survives" :state :todo)
  (:id "t-pi-summary" :type :task :title "Pi 4. A structured, updating summary for account switches and moves the harness cannot resume" :state :todo)
  (:id "t-pi-driver" :type :task :title "Pi 5. A pi driver over its RPC mode for one non-Claude AI, after a terms check; pi's error lists in every driver" :state :todo)
  (:id "t-ts-build" :type :task :title "Tailscale 0. Build: the pinned shim on macOS, Linux and Windows, in CI, sizes and licences stated" :state :done
   :evidence ("src/tailscale/shim, src/tailscale/nts.h, cmake/tailscale.cmake, cmake/windows10.manifest" "tests/tailscale/tailscale_test.cpp: ctest -L tailscale (tailscale_unit_version, tailscale_functional_state_dir, tailscale_functional_refusals, tailscale_functional_refuses_inherited_key, tailscale_functional_lock, tailscale_functional_lock_two_process, tailscale_functional_panics, tailscale_functional_log_cap, tailscale_functional_quiet)" ".github/workflows/tailscale.yml: tailscale-macos, tailscale-linux, tailscale-windows and the commit statuses tailscale-<os>" "src/tailscale/NOTICES.md: cmake --build <dir> --target nexus_tailscale_notices_check" "docs/tailscale.md"))
  (:id "t-ts-own-control" :type :task :title "Tailscale, later: use your own control server (headscale), set up by the person, by its address" :state :todo)
  (:id "t-ts-licence-texts" :type :task :title "Tailscale: the licence texts of the shim's modules carried by every binary that links it, before one ships" :state :done
   :evidence ("src/tailscale/notices, src/tailscale/NOTICES.md, src/tailscale/shim/licences.txt, src/tailscale/nts.h (nts_licences)" "cmake/tailscale.cmake: cmake --build <dir> --target nexus_tailscale_notices_check" "tests/tailscale/tailscale_test.cpp: ctest -L tailscale (tailscale_unit_notices, tailscale_unit_licences_unit, tailscale_functional_licences)" "docs/tailscale.md, Licences"))
  (:id "t-ts-api" :type :task :title "Tailscale 1. Shim API: lifecycle, state watch, peers, WhoIs, TCP and UDP; a TLA+ model with a trace check" :state :done
   :evidence ("src/tailscale/nts.h, src/tailscale/shim, src/tailscale/lifecycle" "models/Tailscale.tla, models/MCTailscale.cfg, models/witnesses/WTs*.cfg, models/TailscaleTrace.tla: tlc_tailscale_*" "tests/tailscale/tailscale_test.cpp: ctest -L tailscale, the unit groups and the functional groups against tailscale's test control server on loopback (src/tailscale/shim/hooks_control.go)" "docs/tailscale.md, Layer 1"))
  (:id "t-ts-client-sign-in" :type :task :title "Tailscale 2. Client sign-in through the system browser; the first-run OS prompts observed on a desktop session" :state :todo)
  (:id "t-ts-server-enrolment" :type :task :title "Tailscale 3. Server enrolment by path A: the server's URL opened by the client, one Connect click per server" :state :todo)
  (:id "t-ts-bootstrap" :type :task :title "Tailscale 4. Bootstrap over the tailnet: a per-user service and a WhoIs-gated CONNECT" :state :todo)
  (:id "t-ts-mosh" :type :task :title "Tailscale 5. mosh over tsnet through a loopback relay, its latency measured in ms" :state :todo)
  (:id "t-ts-discovery" :type :task :title "Tailscale 6. Discovery of nexus servers among the tailnet's peers" :state :todo)
  (:id "t-ts-expiry" :type :task :title "Tailscale 7. Expiry and recovery in the app; ssh retired once 4 to 6 are secured" :state :todo)
  (:id "t-config-ownership-audit" :type :task :title "Audit remaining native appearance and input ownership; findings and completion gates in docs/configuration-audit.md" :state :done :evidence ("docs/configuration-audit.md: 2026-11-27 source audit and six remaining workstreams"))
  (:id "t-input-policy-events" :type :task :title "Route application pointer, keyboard and modal intents through Starlark and validated native operations; preserve native text editing, IME and terminal delivery" :state :todo)
  (:id "t-ui-setting-consumers" :type :task :title "Give every exposed UI setting an identified consumer and behavioral qualification; fix scanner decay and prevent inert settings" :state :todo)
  (:id "t-ui-defaults-source" :type :task :title "Move remaining presentation defaults from native structs into the shipped profile and generate compatible fallback records from one source" :state :todo)
  (:id "t-transcript-presentation-policy" :type :task :title "Make public transcript grouping, compact work previews, details, warning widths and labels configurable while retaining mandatory native privacy redaction" :state :todo)
  (:id "t-input-policy-tuning" :type :task :title "Move application gesture thresholds and intent precedence into documented policy; test customized profiles through real client input" :state :todo)
  (:id "t-point-release-025" :type :task :title "Finish and publish nexus v0.2.5" :state :done
   :evidence ("GitHub release v0.2.5, published 2026-11-27 (#152); v0.2.6 (#234) and v0.2.7 (#236) published since")
   :note "Release PR #149 merged after all platform checks passed, and the matching client and policy are installed. v0.2.4 was published independently before that merge; this batch ships as v0.2.5. The version bump, tag and publication remain to be completed. The source-only roadmap changes do not implement the deferred UI behavior.")
  (:id "t-session-isolation" :type :task :title "Audit session isolation across the client and server. Exercise two simultaneous sessions, including sessions on one account, and verify that messages, drafts, errors, prompts, actions and delayed replies stay with their originating session through tab switches and reconnects." :state :done
   :evidence ("tests/window/test_input.cpp: window_functional_problem_tab (#248)" "tests/server/CMakeLists.txt: ais_functional_isolation, two sessions at once, each item in its own session (#250)"))
  (:id "t-picture-loads-device-move" :type :task :title "A device moved while pictures load off the frame thread" :state :todo
   :note "PictureLoads (src/view.h) realize each attachment's and reply's image in the app's texture cache on a thread of their own, since the cache has no task pool and so realizes inside the ask. Prax's prTextureCacheSetDevice, run when the GPU device is lost and made again, says no other thread may ask during the call: the move waits for the loads running (View::pictureLoads.finish) before it starts. Rare (a lost device); found with the paste-blocking fix, 2026-12-02.")
  (:id "t-work-preview-details" :type :task :title "Compact work groups: keep only the latest three unwrapped lines, cut at the last whole character with no ellipsis; no popup (Glenn, 2026-11-30: \"I did not ask for or want a popup.\"); a double-click quotes the whole group" :state :done
   :note "Glenn picked it, 2026-11-30. A run of tool lines is one work group showing its latest transcript_style.work_lines (3), each cut at the last whole character with no mark (ellipsize with no marker). The popup #251 added is gone (Glenn, 2026-11-30: \"I did not ask for or want a popup.\" and \"You double click on text in output window, it quotes it. THE END\"): a click on a group does nothing, and a double-click on any of its lines quotes the whole group, every line, into the prompt. Renders: /Volumes/nova/ai/rowan/working/nexus-dblclick-block-20261130/."
   :evidence ("tests/window/test_input.cpp: window_functional_work_groups (nexus_input_tests --work): workGroupsShowTheLatestThreeLines, aDoubleClickOnAWorkGroupQuotesEveryLine, aDoubleClickOnAWorkGroupDrawsNoPopup, aDoubleClickQuotesEveryKindOfBlock; red on main" "tests/window/test_input.cpp: window_input outputParagraphSelection, toolLinesShowLinks"))
  (:id "t-bus-folds" :type :task :title "Bus messages shown whole; remove the dead fold wire (SetFold, SessionChange.folds, FoldTable, models/Folds.tla) with a wire version" :state :done
   :note "Glenn, 2026-11-29: bus messages show in full, never folded. Removed: src/sync/folds.h (FoldTable, FoldView), the hub's folds and SetFold, SessionView::folds, the action kind SetFold, SessionChange.folds and the table Fold (ids retired in schema/tables.baseline), models/Folds.tla with its witnesses and trace, fold_walk and folds_unit. State format 6 (min_peer 1): a window of 5's SetFold reads as an unknown kind, counted and refused alone; a server of 5's folds are skipped and counted (docs/formats.md). Renders identical before and after, with and without a format 5 server's folds in the state."
   :evidence ("tests/sync/sync_test.cpp: sync_unit mirror_gives_each_entry_its_server_index" "tests/window/test_input.cpp: window_input busMessagesShowWhole" "src/sync/formats.h: kStateFormat 6, docs/formats.md"))
  (:id "t-take-queue-keeps-agents" :type :task :title "An empty Enter that takes the queue never ends sub-agents" :state :done
   :evidence ("models/TakeQueue.tla KeepsAgents, SteersNow: ctest -L model tlc_take_queue tlc_take_queue_witness_stopagents" "tests/server/take_queue_walk.cpp, models/TakeQueueTrace.tla: ctest -L model tlc_take_queue_trace_*" "tests/server/supervisor_test.cpp: supervisor_test take_queue_keeps_agents" "drivers/claude/test/unit/steer.test.ts, fixtures claude-2.1.322-steer-fold, -steer-boundary, -interrupt-agent (recorded on mini-m5)" "models/TurnStop.tla KeepsAgents, DeliveredOnce: ctest -L model tlc_turn_stop tlc_turn_stop_witness_interruptkills tlc_turn_stop_witness_endsunanswered" "drivers/rpc/turn_walk.py, models/TurnStopTrace.tla: ctest -L model tlc_turn_stop_trace_* (the rpc driver bound to TurnStop.tla; faults ends-unanswered, interrupt-kills, tool-survives rejected)" "drivers/rpc/test_driver.py: test_native_steer_goes_into_the_running_turn, test_native_steer_refused_stays_queued; fixtures codex-0.167.2-steer-*, muse-1.4.25-steer-*, grok-1.0.88-interject-*, antigravity-1.5.16-subagent-prompt-during (recorded on mini-m5)"))
  (:id "t-copy-buttons" :type :task :title "Copy message key (the copy buttons were removed, Glenn 2026-11-29)" :state :done
   :note "copy_message_keys; ChatParagraph::codeBlock; window_input copyButtons (no copy button is drawn or hit)."
   :evidence ("tests/window/test_input.cpp: window_input copyButtons"))
  (:id "t-compaction-bubble" :type :task :title "The compaction bubble: Compacting… then Compacted, light blue, bold white" :state :done
   :note "docs/compaction.md. The driver protocol's compaction line (docs/driver-protocol.md \"Compaction\"); Supervisor::compacting in memory, cleared by the turn's end, the driver's end and the server's; one entry per ok end; SessionChange.compacting and EntryChange.compaction; transcript_style.compaction. Claude from its status messages, Codex from its contextCompaction item."
   :evidence ("models/Compaction.tla AtMostOne, NeverStuck, OneEntryPerCompaction, OneBubble: ctest -L model tlc_compaction tlc_compaction_witness_*" "tests/server/compaction_walk.cpp, models/CompactionTrace.tla: ctest -L model tlc_compaction_trace_*" "tests/server/supervisor_test.cpp: supervisor_unit_compaction" "tests/driver/protocol_test.cpp: driver_unit_compaction" "tests/sync/sync_test.cpp: sync_unit compaction_reaches_the_window" "tests/store/durable_test.cpp: durable_unit_compaction_reconnect" "tests/window/test_input.cpp: window_input compactionBubble compactionRunIsOneBubble compactionStyleIsPolicy" "drivers/claude/test/unit/compaction.test.ts" "drivers/rpc/test_driver.py: test_codex_reports_its_compaction"))
  (:id "t-compaction-bubble-acp" :type :task :title "The compaction bubble for Muse, Grok and Antigravity" :state :todo
   :note "Each harness's ACP stream says nothing of a compaction that the repo has seen. Grok 1.0.92's binary holds auto_compact_started, auto_compact_completed, auto_compact_failed and auto_compact_cancelled; Muse's and Antigravity's show compaction only inside. One recording of each compacting, kept as a fixture, settles the form; never guessed.")
  (:id "t-transcript-find" :type :task :title "Find bar over the transcript" :state :done
   :note "src/transcript_find.h (matches by displayed units, cursor by identity), view.cpp findBar and lightMatches, find_keys and find_bar_keys. No server search: the link fetches the whole history (requestHistory), and the count says when it is still loading. models/FindCursor.tla with witness WFindOrdinal, bound by tests/model/find_walk.cpp; reading_unit; window_input findInTranscript."
   :evidence ("tests/window/reading_test.cpp: reading_unit" "models/FindCursor.tla: tlc_find_cursor_spec, WFindOrdinal and find_walk traces" "tests/window/test_input.cpp: window_input findInTranscript"))
  (:id "t-quoted-ai-paste" :type :task :title "Enter from a focused AI-output selection, or paste a copied AI selection, inserts a quoted block followed by two newlines; show a distinct quote in the editable prompt and the sent human bubble" :state :todo
   :note "Enter from a focused selection is built: output_selection_keys quote inserts it at the prompt's caret as Markdown `> ` lines and two line feeds through Model::insert_text, focuses the prompt with the caret after it and sends nothing; the sent bubble draws the quote in its outlined quote box (window_input quoteSelectionIntoPrompt). Left: a pasted copy of an AI selection becoming a quote (the paste path), and a quote's look in the editable prompt. Partial implementation is preserved on codex/work-bubbles; it has not completed qualification or client deployment. Retain literal double-quote delimiters in the submitted text, with Markdown-aware visual treatment. After transferring the quote, focus the prompt and place the caret after the two newlines, ready for a response. The transfer itself never sends the message. Preserve formatting, editing and the prompt-focused Enter-Enter and Command-Enter submission behavior.")
  (:id "t-scanner-afterglow" :type :task :title "Make the Knight Rider afterglow stronger and decay more slowly; wire scanner_decay_seconds into the actual rendering" :state :done
   :note "Each lamp the head lights keeps that light and dies away to 1/e in ui_style scanner_decay_seconds (shipped 0.7 s, was 0.55 and unread; at most 3). A pure function of time, so no frame carries state; reduced motion keeps no glow; the prompt cursor pulse is untouched. Renders: item3-before-scanner-sweep.png and item3-after-scanner-sweep.png in the 2026-11-30 polish folder (nexus_input_tests --scanner-shot)."
   :evidence ("src/scanner_glow.h: ScannerSweep::lights, consumed by view.cpp's scanner lamps" "tests/window/scanner_glow_test.cpp: scanner_glow_unit, decay settings compared at the same times and 60 Hz still frames" "tests/window/test_input.cpp: window_input scannerDecaySettingIsDrawn" "tests/window/stock_window_test.cpp: stock_window_unit, the shipped decay consumed"))
  (:id "t-output-panel-outline" :type :task :title "Add a subtle outline to the output panel, matching the prompt outline relative to its different interior color" :state :done
   :evidence ("src/view.cpp: the fixed transcript viewport paints the configured rounded border" "tests/window/test_input.cpp: window_input checks the inset stroke, equal gaps for short history, and square upper corners at the divider on overflow"))
  (:id "t-native-markdown-tables" :type :task :title "Render Markdown tables with native Prax table layout, aligned columns, readable headers and preserved inline formatting and links" :state :done
   :note "Native Prax tables with automatic layout: columns sized to their content (a short table stays short), each column aligned by its marker, the header row on the code fill in a heavier face keeping each cell's own look, body cells keeping bold, italic, code and links. Words wrap whole while every column's longest word fits the reply; in a narrower window only the columns with the longest words break words, so a table never passes the reply's edge. Command-C copies a table as Markdown with its formatting, links, escaped pipes and alignment markers (chatTableMarkdown). Renders: nexus_input_tests --tables-shot DIR (1200, 680 and 460 points wide)."
   :evidence ("tests/window/test_input.cpp: window_input markdownTablesSizeColumnsToContent markdownTablesKeepFormattingAndCopy markdownTablesFitANarrowWindow (red on main), markdownTablesKeepColumns markdownTableRowsMeetAndWrap" "src/chat_markdown.cpp: chatTableMarkdown; src/view.cpp: markdownTable, tableWholeWordColumns" "docs/policy.md: A Markdown table is a native table"))
  (:id "t-compact-header" :type :task :title "Reduce the header height by six points while preserving notch avoidance, clock alignment and tab hit targets" :state :done
   :evidence ("tests/window/test_input.cpp compactHeader: ctest -L functional window_functional_compact_header" "tests/window/stock_window_test.cpp: ctest -L unit stock_window_unit")
   :note "The strip is 80.8 points (tab_style.height in policy/rules/config.json and style::kStripHeight), six less than 86.8; the pills keep tab_height 45.5. window_functional_compact_header checks the height, the pills' size and hit targets, clock centring, notch lanes (beside and below the housing) and still frames at two text scales; stock_window_unit checks the shipped values.")
  (:id "t-mobile-full-width-replies" :type :task :title "Use full-width conversation bubbles and warnings on both phones and tablets" :state :todo
   :note "Partial implementation is preserved on codex/work-bubbles; it has not completed qualification or client deployment. Preserve the desktop two-thirds rule. Verify mobile wrapping, scrolling, work-detail sizing and animation scheduling without perpetual layout invalidation.")
  (:id "t-terminal-hdr-cursor" :type :task :title "Prax feedback: expose terminal cursor painting with HDR color and host-controlled pulse timing" :state :todo
   :note "The pinned terminal exposes its cursor color as PrColor8 and applies an internal on/off blink. Matching the prompt cursor requires a native rendering hook that preserves cursor visibility, shape, wide cells, composition, focus and scrollback. Do not patch the Prax dependency or mutate the shell cursor state to imitate a rendering hook.")
  (:id "t-policy-deployment-identity" :type :task :title "Stage and verify a binary and policy from one immutable commit; support compatible live previews and close them with warning-free matching packages" :state :todo)
  (:id "t-personal-policy" :type :task :title "Move further client and server decisions into fork-owned Starlark" :state :todo)
  (:id "t-client-config" :type :task :title "Client config as documented, versioned JSON in git, relayed by the server, never stored by it" :state :todo)
  (:id "t-client-template" :type :task :title "Client-config template on the server: pending updates applied at each client's next connect" :state :todo)
  (:id "t-client-promote" :type :task :title "Promote one machine's client config to the template" :state :todo)
  (:id "t-nexus-ui-tool" :type :task :title "nexus_ui: change the look and client rules by talking to an AI, live, validated, undoable" :state :todo
   :note "Built so far: a client policy edit is adopted live at the next frame, and an invalid one is refused whole with the last good kept (docs/ui-configuration.md, \"Changing the UI live\"; live_policy_unit). Then the person's layer (~/.nexus/client/ui-layer.json, merged live by the window's reader) with show, set, unset, undo and history, checked by the window's own validator before it is written, the AGENTS.md locked list refused, every change logged (`nexus ui`, a word of the one program: src/ui_tool.cpp, src/ui_layer.h, policy/native/src/ui_layer.rs; ui_layer_unit). Next layers, bottom up: the relay through the server (a wire action and its answer, to the window that asked); the nexus_ui MCP tool over it, served by the server in the catalog every driver attaches, never a program an AI runs (Glenn, 2026-11-30: \"mcp is the way\"); edit, a Starlark rule in the layer; the layer in git with the client config. 2026-11-30, Glenn: \"Please add all these to roadmap\": the nexus_ui MCP tool and the server relay are the next layers above, still open.")
  (:id "t-look-settings-sweep" :type :task :title "Move every remaining hard-coded look value, timing, sound cue and client rule into config or Starlark" :state :todo
   :note "Started with scanner_motion and caret_motion (2026-11-30). The list of what remains, with file and line, was made by a sweep of src/view.cpp, window_app, frame_host, main, cursor, credits_bubble, ui_audio and the rest. 2026-11-30, Glenn: \"Please add all these to roadmap\" (this sweep, still open; not duplicated in fleet-nexus).")
  (:id "t-ui-rules-to-config" :type :task :title "Sprint tab at Command-1, AI tabs and terminals move into the client config" :state :todo)
  (:id "t-server-config-json" :type :task :title "Server key-value config and drivers file as documented JSON in nexus-config" :state :todo)
  (:id "t-config-remote-signin" :type :task :title "In-app GitHub sign-in for config pushes" :state :todo)
  (:id "t-config-history-pruning" :type :task :title "Config history pruning: whether and how" :state :todo)
  (:id "t-limited-ai-github" :type :task :title "Brokered git and GitHub for a limited AI: push, pull requests, CI status; no token in any AI process" :state :todo)
  (:id "t-v10-native-goals" :type :task :title "v1.0: per-harness goals, native where the harness has one" :state :doing :note "Glenn, live, 2026-12-02: \"Per-harness. Goals are supposed to use the native goal support, and only do it via text, if the harness doesn't have goal.\" and \"This is also v1.0\"; of the overlay: \"Advertising a goal feature and drawing it in big gold bar ... then it does nothding... is pretty lame.\" Claude drives its own /goal (docs/goals.md, Per harness). Codex 0.167.2 drives thread/goal/set, get and clear and follows confirmed changes on its app-server (drivers/rpc/fixtures/codex-0.167.2-goal.json). Grok 1.0.92 drives its own /goal from its ACP recordings (drivers/rpc/fixtures/grok-1.0.92-goal.json, grok-1.0.92-goal-pause.json): a goal shows from goal_updated status active or user_paused and clears on cleared or complete. Muse (goal/set, goal/clear, session/goalChanged) and Antigravity (a /goal command in its changelog, no ACP method found) each have a goal of their own, read from their installed binaries; each still gets the text until its driver drives the native goal, from a recording of that harness (drivers/rpc/fixtures), never from a guess.")
  (:id "t-v11-commands-policy" :type :task :title "v1.1: slash commands decided in window.star" :state :todo :note "Glenn, live, 2026-12-02: \"The more minimal the binary is on client and server, the more customizable we can be, without having to redeploy it.\" / \"if it’s so large then push it to roadmap for v1.1\". Today view.cpp promptKey (~4260-4390) interprets /secrets, /logout, /restart, /stop, /close, /quit, /select and /help. Defaults reproduce today exactly.")
  (:id "t-v11-dashboards-config" :type :task :title "v1.1: per-dashboard style and script in config" :state :todo :note "Glenn, live, 2026-12-02 (see t-v11-commands-policy). Today sprint.h 73-93, sprint.cpp 46-247 and board.cpp inject the sprint board’s CSS and JS into every dashboard.")
  (:id "t-v11-terminal-config" :type :task :title "v1.1: terminal tabs from config" :state :todo :note "Glenn, live, 2026-12-02 (see t-v11-commands-policy). Today terminals.cpp 186-216 and terminal_launch.cpp 11.")
  (:id "t-v11-find-hide-attach" :type :task :title "v1.1: find options, hide-mode kinds and attachment reference in policy" :state :todo :note "Glenn, live, 2026-12-02 (see t-v11-commands-policy). Today transcript_find.cpp, view.cpp 2877-2879 with hideModeHides, and frame_host.cpp 1556-1560. FindCursor.tla extended for the options.")
  (:id "t-v11-link-pq" :type :task :title "v1.1, first: a post-quantum layer on the nexus link" :state :todo :note "Glenn, live, 2026-12-02, asked whether to ship v1.0.0 with the link on Tailscale's X25519: \"Ship, fix in v1.1\". Why: the NSA advisory of 2026-12-02, read by Filippo Valsorda (words.filippo.io/nsa-advisory) as 256-bit elliptic curves likely classically weak; Tailscale KB 1460 says its WireGuard is not post-quantum and takes no pre-shared keys. Today the link's mosh session key and every byte cross tsnet's X25519, and mosh uses AES-128-OCB (cmake/mosh.cmake). Target: an ML-KEM hybrid (X25519MLKEM768 or ML-KEM-1024) key exchange inside the link, AES-256 for the session, modelled in TLA with reversed witnesses and bound by trace checks. Security roadmap rows q-tailnet and q-mosh (mas-bandwidth/security).")
  (:id "t-sprint-tab-from-config" :type :task :title "Dashboard tabs from nexus-server's config, none by default, every address validated, nothing lost on upgrade" :state :doing
   :evidence ("tests/sync/sync_test.cpp: sessions_dashboards_appended" "tests/server/home_test.cpp: dashboard lines" "tests/window/test_frame_host.cpp: dashboards"))
  (:id "t-ai-default-names" :type :task :title "Default names by harness product; the setting-up AI's own name through setup --name" :state :done
   :evidence ("src/accounts/product_names.h kProducts" "tests/sync/sync_test.cpp: primary_tab_named_for_its_harness_or_its_ai" "tests/accounts: accounts_unit_hub_unnamed_ais, accounts_unit_hub_primary_name" "tests/server/setup_test.cpp: setup_unit_name" "tests/window/test_input.cpp: primaryChatUsesTheOrdinaryComposer, the sign-in card's \"Please sign in to ChatGPT\"" "tests/server/setup_functional.cpp: setup_functional_docs (About you)"))
  (:id "t-ai-rename" :type :task :title "Rename an AI as one change: sessions, tab, saved order and draft" :state :todo)
  (:id "t-tab-kinds-data" :type :task :title "Tab kinds as data, chosen per machine in the client config" :state :todo)
  (:id "t-tab-groups" :type :task :title "Tab groups (dashboards, AIs, terminals; later more) as config, each with its own close, new-tab and drag rules" :state :done
   :evidence ("policy/rules/config.json tab_groups, docs/plugins.md \"Group order and closing tabs\"" "tests/policy/group_close.cmake, tests/policy/group_drag.cmake: ctest window_group_close window_group_drag"))
  (:id "t-editor-tab":type :task :title "Editor tab after Sublime Text 3" :state :todo)
  (:id "t-files-tab" :type :task :title "File explorer tab" :state :todo)
  (:id "t-server-terminals" :type :task :title "Terminals on the server, and terminal tabs on iPhone and iPad" :state :doing
   :evidence ("models/ServerTerminals.tla: ctest -L model tlc_terminals_*" "tests/model/terminals_walk.cpp, models/ServerTerminalsTrace.tla: ctest -L model tlc_terminals_trace_*" "tests/server/terminals_test.cpp: ctest -L unit terminals_unit_*" "tests/server/terminals_functional.cpp: ctest -L functional terminals_functional_*" "tests/window/test_remote_terminals.cpp: ctest -L unit remote_terminals_unit" "docs/terminals.md"))
  (:id "t-server-terminal-scrollback" :type :task :title "Scrollback for a server terminal" :state :todo)
  (:id "t-server-terminal-pointer" :type :task :title "Mouse reports to a server terminal's program" :state :todo)
  (:id "t-server-terminal-key-option" :type :task :title "A key that may not open terminals" :state :todo)
  (:id "t-desktop-server-terminals" :type :task :title "The desktop windows' terminal tabs on server terminals" :state :todo)
  (:id "t-chat-tab" :type :task :title "Chat tab: a Chatto client" :state :todo)
  (:id "t-mail-tab" :type :task :title "Mail tab" :state :todo)
  (:id "t-social-tab" :type :task :title "Social tab" :state :todo)
  (:id "t-windows-wsl2" :type :task :title "Windows: native window to nexus-server in WSL2 through nexus-link-relay, tested across the boundary in CI; terminal tabs are WSL2 shells" :state :done
   :evidence ("src/relay/relay_wire.h, src/relay/relay_life.h, src/relay/relay_port.h, src/link/relay_main.cpp" "tests/relay/relay_test.cpp: ctest -L unit relay_unit" "models/RelayLife.tla: ctest -L model tlc_relay_* (spec, eight reversed witnesses, tests/relay/relay_walk.cpp traces and three faulty walks rejected)" "tests/window/test_frame_host.cpp: ctest -L unit frame_host_unit (cutActionsAreShown)" "tests/link/link_unit.cpp: ctest -L unit link_unit (bootstrap_command_local)" "tests/relay/wsl2_link.cpp, tests/relay/wsl2_link.sh: .github/workflows/nightly.yml wsl2-link" ".github/workflows/windows.yml windows: nexus.exe at MSVC /W4 /WX" "tests/window/test_wsl2_terminal.cpp: .github/workflows/nightly.yml wsl2-terminal")
   :note "2026-11-25: Prax's Win32 lib/app compiles at the pin (87bcd16); what kept the window off Windows was nexus's own code at /W4 /WX, now fixed. mosh's transport, compiled unmodified, cannot run natively on Windows (its sender reads /dev/urandom for every datagram's chaff, src/crypto/prng.h), so the window's link runs as the Linux build inside WSL2 (nexus-link-relay) and the native window talks to it over wsl.exe's pipes: private to the two processes, no port, no key, no network setting. The Link and Reconnect models are unchanged: the relay's link is the window's link. The relays' life is models/RelayLife.tla, bound to RelayLife by trace: one relay at a time, a backoff of 1 s doubling to 10 s, the window's numbers across relays, and a relay that ends is a new link, as a new launch of the window is: its unacknowledged actions are cut, never sent again (nothing applied twice) and shown to the person, a message among them back in its tab. wsl2-link kills the relay across the real boundary and checks the window shows it, starts the next, and goes on. Not yet on Windows: attachment upload (ssh from Windows). 2026-12-02: drafts are kept across launches on Windows (src/tab_order.cpp, LockFileEx and MoveFileEx).")
  (:id "t-terminal-tabs" :type :task :title "Terminal tabs: a shell per tab after the AIs" :state :done
   :evidence ("tests/window/test_terminal.cpp" "tests/model: tlc_witness_add_before_ai, tlc_trace_faulty_close_rejected"))
  (:id "t-transcript-entry-virtualisation" :type :task :title "A long entry laid out by its pieces, so a 32 KB entry coming into sight lays out only what shows" :state :done
   :evidence ("tests/window/test_frames.cpp: window_frame_budget long_reply, big_table, find_in_a_long_transcript, with no known frames" "tests/window/test_input.cpp: window_functional_long_entries (every word where the whole entry sets it)" "tests/window/reading_test.cpp: reading_unit findMakesUnitsOverFrames"))
  (:id "t-prax-render-after-show" :type :task :title "Prax request: the first frame after a show from hidden renders in 17 to 52 ms" :state :todo)
  (:id "t-prompt-block-markdown" :type :task :title "Not planned for now: headings, code blocks, rules and tables drawn in the prompt as typed" :state :todo)
  (:id "t-window-reattach-takeover" :type :task :title "Window: reconnect by itself when its server stops or crashes" :state :done
   :evidence ("models/Reconnect.tla: ctest -L model tlc_reconnect_*" "tests/sync/redial_test.cpp: ctest -L unit sync_unit_redial" "tests/link/link_e2e.cpp: ctest -L functional link_e2e_takeover"))
  (:id "t-sprint-tab" :type :task :title "Dashboard tabs first and Cmd-1, pinned (the sprint board is a dashboard)" :state :done
   :evidence ("src/server/home.cpp dashboard lines, tests/server/home_test.cpp; tests/sync/sync_test.cpp sessions_dashboards_appended" "policy/rules/client/window.star: Command+1 to Command+0 select_tab; AGENTS.md: dashboard tabs come first and never move or close"))
  (:id "t-model-effort-keys" :type :task :title "Hotkeys to choose an AI's model and effort: Command-M and Command-E open the model and effort pickers for the selected AI, a repeat steps to the next choice, the draft is kept; model_effort_keys in policy/rules, listed by /help" :state :done
   :evidence ("policy/rules/client/window.star, policy/rules/config.json: model_effort_keys" "tests/window/model_effort_keys_test.cpp: ctest -L unit model_effort_keys_unit" "src/view.cpp: the picker keeps a draft the key found"))
  (:id "t-hdr" :type :task :title "HDR and wide gamut: Prax's HDR swap chain, once its display pass keeps a see-through window's alpha" :state :todo)
  (:id "t-upload" :type :task :title "Upload: the plus button sends a file to the selected AI's incoming/, images to the chat too" :state :done
   :evidence ("src/attachments.h, models/PromptAttachments.tla, models/witnesses/WPromptAttachments*.tla, tests/model/attachments_walk.cpp: ctest -L model tlc_prompt_attachments_*" "tests/model/attachments_test.cpp: ctest -L unit attachments_unit" "tests/window/test_input.cpp pasteReturnsBeforeItsLoad, typingDuringALoadKeepsTheDraft, severalPastesInFlight, sendCarriesTheLoadingOnesOver, nothingStagedOnceLocked: ctest window_input"))
  (:id "t-upload-store" :type :task :title "Upload storage: blobs by content hash in the store, chunks that resume, atomic placement in incoming/" :state :todo)  (:id "t-window" :type :task :title "Window: tabs, transcript and prompt draw and take input" :state :done
   :evidence ("models/Window.tla: ctest -L model" "tests/window/test_input.cpp: ctest window_input"))
  (:id "t-server-sync" :type :task :title "Server and sync: server holds the state; mosh-style sync; nothing typed lost or applied twice" :state :done
   :evidence ("models/Link.tla, tests/sync/link_walk.cpp: ctest -L model tlc_link_*, tlc_link_trace_*" "tests/link/link_e2e.cpp: ctest -L functional link_e2e_*" "#14, #15: durable state on a journal; nexus-server and the window over mosh's transport"))
  (:id "t-wire-version" :type :task :title "Wire version: the window names the wire it speaks in its new request, and the server refuses another with which side to update (today an older window against a newer server fails its diffs)" :state :done
   :evidence ("src/sync/formats.h, src/sync/formats.cpp: format 6 as the window's floor (kActsFormat, kOldestServer), kSchemaBuild tied to schema's build version by static_assert, Hello.schema, sideToUpdate, refusalIn, schemaDifference" "models/Hello.tla, models/MCHello.cfg, models/witnesses/WHello*.tla: ctest -L model tlc_hello_spec tlc_hello_witness_no_floor tlc_hello_witness_no_raise tlc_hello_witness_wrong_side" "tests/sync/hello_walk.cpp, models/HelloTrace.tla: ctest -L model tlc_hello_trace_seed_* tlc_hello_trace_faulty_floor_rejected tlc_hello_trace_faulty_side_rejected" "tests/sync/formats_test.cpp: ctest -L unit sync_unit_formats" "tests/window/test_disconnected.cpp: ctest -L unit disconnected_unit (aRefusalShowsItsLineCentred)" "docs/formats.md: format 6, rule 5, the Hello"))
  (:id "t-writer-thread" :type :task :title "Writer thread: store write and flush off the loop thread; an app-level durable counter in the server's state, the window trimming by it; Link model, Applier and trace binding" :state :todo)
  (:id "t-loop-trace" :type :task :title "Server loop bound to a model: a spec of one pass (hold, flush, release, tick, crash) and the real loop's traces checked against it in CI" :state :done
   :evidence ("models/LoopPass.tla, models/MCLoopPass.tla, models/witnesses/WLoop*.tla: ctest -L model tlc_loop_pass_spec tlc_loop_pass_two tlc_loop_pass_witness_* (11 witnesses, including release, state and tick before flush); -L model_nightly tlc_loop_pass_wide tlc_loop_pass_three" "src/server/pass.h, src/server/server.cpp, src/server/drivers.h, tests/server/pass_walk.cpp, models/LoopPassTrace.tla: ctest -L model tlc_loop_pass_trace_seed_* tlc_loop_pass_trace_faulty_*_rejected" "tests/server/pass_test.cpp: ctest -L unit server_unit_pass" ".github/workflows/ci.yml: model (loop-pass), sanitizers, sanitizers-linux"))
  (:id "t-session-close" :type :task :title "Closing a session: sessions are never removed, so the limit of 16 counts every session ever made; a closed session frees its place, its id still never reused" :state :done
   :evidence ("models/SessionLife.tla, models/witnesses/WSession*.cfg: ctest -L model tlc_session_life_spec tlc_session_life_*_rejected" "tests/store/session_close_walk.cpp, models/SessionLifeTrace.tla: ctest -L model tlc_session_life_trace_seed_* tlc_session_life_trace_count_rejected tlc_session_life_trace_volatile_rejected" "tests/store/durable_test.cpp: ctest -L unit durable_unit_close durable_unit_close_batch" "tests/store/store_test.cpp: ctest -L unit store_unit_closed" "tests/sync/sync_test.cpp: sync_test hub_close_frees_the_place close_actions_rules mirror_follows_a_closed_session" "tests/policy/close_command.cpp: ctest -L unit policy_unit_close" "docs/formats.md: Closed sessions (no format number changes)"))
  (:id "t-session-reopen" :type :task :title "Reopening a closed session, and a way to read its kept transcript (the store keeps it whole; nothing shows it yet), and removing kept sessions the person no longer wants (the snapshot carries every closed transcript)" :state :todo)
  (:id "t-ais" :type :work-set :children ("t-ais-protocol" "t-ais-supervisor" "t-ais-wire"
                                               "t-ais-sessions" "t-ais-claude" "t-ais-claude-model"
                                               "t-ais-accounts"
                                               "t-ais-window"))
  (:id "t-ais-protocol" :type :task :title "1. Driver protocol and a fake driver: the line protocol, its reader, and a scripted driver for the server's tests" :state :done
   :evidence ("tests/driver/protocol_test.cpp: ctest -L unit driver_unit_*" "tests/driver/fake_driver_test.cpp: ctest -L functional driver_fake_*" "docs/driver-protocol.md"))
  (:id "t-ais-supervisor" :type :task :title "2. Driver supervisor in the server: starts, restarts and resumes each tab's driver; modelled in TLA+ with the protocol's sequence rules" :state :done
   :evidence ("models/Supervisor.tla: ctest -L model tlc_supervisor*" "tests/server/supervisor_test.cpp: ctest -L unit supervisor_unit_*" "tests/server/drivers_functional.cpp: ctest -L functional ais_functional_*" "tests/link/link_e2e.cpp: ctest -L functional link_e2e_loopback"))
  (:id "t-ais-wire" :type :task :title "3. Wire and transcript: turns, text blocks, tools and outcomes carried to the window" :state :done
   :evidence ("models/Link.tla, models/Window.tla, models/Supervisor.tla: ctest -L model tlc_link_* tlc_witness_take_newest tlc_supervisor_*" "tests/sync/link_walk.cpp: ctest -L model tlc_link_trace_*" "tests/sync/sync_test.cpp: ctest -L unit sync_unit" "tests/store/store_test.cpp, tests/store/durable_test.cpp: ctest -L unit store_unit_dequeue durable_unit_take" "tests/server/supervisor_test.cpp: ctest -L unit supervisor_unit_queue supervisor_unit_stop supervisor_unit_stop_hammered" "tests/server/drivers_functional.cpp: ctest -L functional ais_functional_queue ais_functional_queue_unconfigured ais_functional_restart_unconfigured ais_functional_stop ais_functional_stop_hammered"))
  (:id "t-ais-sessions" :type :task :title "3b. Sessions: the server mints session ids (never reused) and keys store, wire and drivers by them; create, ensure and set account, model or effort are decided on the server; an account change restarts the session's driver with its id and transcript; AI-tab stores open as one session per AI" :state :done
   :evidence ("models/Link.tla: ctest -L model tlc_link_sessions tlc_link_ensure tlc_link_witness_id_reuse tlc_link_witness_ensure_again tlc_link_witness_show_newest" "tests/sync/link_walk.cpp: ctest -L model tlc_link_trace_* tlc_link_trace_faulty_ensure_rejected" "models/Supervisor.tla: ctest -L model tlc_supervisor_switch_temporal_1 tlc_supervisor_switch_temporal_2 tlc_supervisor_switch_rest tlc_supervisor_witness_setting_* tlc_supervisor_witness_account_* tlc_supervisor_trace_faulty_setting_rejected tlc_supervisor_trace_faulty_account_rejected" "tests/sync/sync_test.cpp: ctest -L unit sync_unit" "tests/store/store_test.cpp: ctest -L unit store_unit_ids store_unit_migrate" "tests/store/durable_test.cpp: ctest -L unit durable_unit_restart durable_unit_migrate" "tests/server/drivers_functional.cpp: ctest -L functional ais_functional_account" "tests/link/link_e2e.cpp: ctest -L functional link_e2e_*"))
  (:id "t-ais-claude" :type :task :title "4. Claude driver on the Agent SDK" :state :done
   :evidence ("drivers/claude/test/unit: npm test (scripted query: turns, stop, resume, session-not-found, settings, subscription refusals, protocol refusals)" "tests/driver/conformance_test.cpp: ctest -L claude_driver driver_conformance_claude_* (and -L functional driver_conformance_fake_*)" "tests/driver/protocol_test.cpp: ctest -L unit driver_unit_* (settings)" "drivers/claude/test/live/live.ts: npm run test:live, opt-in, on the subscription" "docs/driver-protocol.md: settings"))
  (:id "t-ais-claude-model" :type :task :title "Claude driver's turn state machine (credential check, push, stop and interrupt, settings, resume) in TLA+, bound by trace checks of the driver's unit walks" :state :done
   :evidence ("models/ClaudeDriver.tla: ctest -L model tlc_claude_driver tlc_claude_driver_witness_*" "drivers/claude/test/walk.ts, drivers/claude/test/unit/driver.test.ts: ctest -L model tlc_claude_driver_trace_*"))
  (:id "t-ais-accounts" :type :work-set :children ("t-accounts-server" "t-accounts-secret-dialog"
                                                       "t-accounts-sign-in-claude" "t-accounts-sign-in"
                                                       "t-accounts-drivers"
                                                       "t-accounts-window" "t-accounts-remote-instance"
                                                       "t-accounts-ai-limit"))
  (:id "t-accounts-server" :type :task :title "5a. Accounts and AIs on the server: providers have accounts; AIs link to any number of accounts of any providers, with a default; an AI has instances (a machine and a working directory each), and a session belongs to one of them; a session runs on one of its AI's accounts, set by the person or rotated by the server at a usage limit; accounts.json and ais.json in a git repository of their own, edited through the person's AI with `nexus-server config check`, `reload`, `history`, `restore` and `remote`" :state :done
   :evidence ("models/Accounts.tla: ctest -L model tlc_accounts tlc_accounts_witness_*" "tests/accounts/accounts_walk.cpp: ctest -L model tlc_accounts_trace_*" "tests/accounts/accounts_test.cpp: ctest -L unit accounts_unit_*" "tests/accounts/config_repo_test.cpp: ctest -L functional accounts_functional_config_repo"))
  (:id "t-accounts-secret-dialog" :type :task :title "5b. Secret dialog: the window's own dialog for a credential, sent to the server and written 0600 under ~/.nexus/server/accounts/<name>/; never shown, logged, or seen by an AI" :state :done
   :evidence ("models/Secrets.tla: ctest -L model tlc_secrets_spec tlc_secrets_spec_one tlc_secrets_spec_bad tlc_secrets_witness_* (17 witnesses, ReceivedNeverDropped among the properties: a pasted value is never lost while the server runs); -L model_nightly tlc_secrets_spec_two tlc_secrets_spec_wide tlc_secrets_spec_mixed" "tests/sync/secrets_walk.cpp, models/SecretsTrace.tla: ctest -L model tlc_secrets_trace_seed_* tlc_secrets_trace_faulty_*_rejected" "tests/server/secrets_test.cpp: ctest -L unit secrets_unit_* (secrets_unit_leak: a fake value searched for in every output), -L functional secrets_functional_files_disk secrets_functional_login_files" "src/server/login_life.h: ctest -L unit secrets_unit_login_life (a claude login's year, its notices, when a paste is asked for)" "tests/window/test_frames.cpp: ctest -L functional window_frame_budget (secret_dialog)" "tests/driver/protocol_test.cpp: ctest -L unit driver_unit_secrets" "tests/server/supervisor_test.cpp, supervisor_walk.cpp: ctest -L unit supervisor_unit_signin; -L model tlc_supervisor_trace_* (SignIn)" "docs/secrets.md, docs/formats.md (state format 3), docs/driver-protocol.md (server, ask-secret, secret)"))
  (:id "claude-ask-secret-tool" :type :task :title "Claude driver: the nexus_ask_secret(account, what, why) tool for its AI, writing ask-secret after a server line naming secrets and returning stored or refused: <reason> from the secret line (docs/secrets.md); its turn state machine (ClaudeDriver.tla) and trace check change with it" :state :done
   :evidence ("models/ClaudeDriver.tla: ctest -L model tlc_claude_driver tlc_claude_driver_secrets tlc_claude_driver_witness_* (12 witnesses); -L model_nightly tlc_claude_driver_two_settings tlc_claude_driver_secrets_wide" "drivers/claude/test/walk.ts, models/ClaudeDriverTrace.tla: ctest -L model tlc_claude_driver_trace_unit tlc_claude_driver_trace_seed_* tlc_claude_driver_trace_faulty_*_rejected (4 faulty walks)" "drivers/claude: npm run check (secretMcpServer over MCP InMemoryTransport, server/secret protocol codec, isSecretWhy, leak scan, wall hook)" "drivers/claude/test/functional/wall.test.ts: npm run test:functional (mcp__nexus__nexus_ask_secret and nexus_ask_secret alias on the real Claude CLI under the wall and --limit cwd)" "tests/driver/conformance_test.cpp: ctest -L claude_driver driver_conformance_claude_secret_ask driver_conformance_claude_secret_without_server"))
  (:id "t-accounts-sign-in-claude" :type :task :title "5c, claude. In-app sign-in for a claude account: one browser sign-in from nexus's window, `claude setup-token` run unmodified by the server, the URL to the claiming window alone, the callback through the window's gate across machines, the token straight into the one-chance store; no AI sees the URL, the code or the token" :state :done
   :evidence ("models/SignIn.tla: ctest -L model tlc_signin_spec_one tlc_signin_spec_two tlc_signin_witness_*" "tests/sync/signin_walk.cpp, models/SignInTrace.tla: ctest -L model tlc_signin_trace_seed_* tlc_signin_trace_faulty_*" "tests/server/signin_test.cpp: ctest -L unit signin_unit_*" "tests/server/signin_functional.cpp (a fake claude): ctest -L functional signin_functional_*" "tests/window/test_signin_host.cpp: ctest -L unit window_unit_signin" "tests/window/test_frames.cpp: ctest -L functional window_frame_budget (sign_in)" "tests/link/link_e2e.cpp: ctest -L functional link_e2e_signin link_e2e_signin_leaky" "drivers/claude/test/unit/wall.test.ts: npm test (the login the sign-in leaves, under the token wall)" "docs/secrets.md (Sign-in), docs/formats.md (state format 5), docs/accounts.md (config sign-in, the claude key)"))
  (:id "prax-net-listen" :type :task :title "Prax feedback: a listening TCP socket in Prax's net (bind a loopback port, accept, read, write, close), so the window's sign-in gate needs no sockets of its own" :state :todo
   :note "Prax's net (pinned) connects but does not listen, so src/signin_gate.cpp binds 127.0.0.1 and ::1 with POSIX sockets, and Winsock's on Windows, on a thread of its own. Not yet checked by a second reader; that comes before it goes to Prax's author.")
  (:id "signin-gate-two-flows" :type :task :title "A window on another machine holding two sign-ins at once keeps a gate for each, so both pages can be open at once (today the second page waits, unopened, until the first's gate has taken its callback or closed: one gate per window)" :state :todo)
  (:id "t-accounts-sign-in" :type :task :title "5c. Sign-in: Grok and Muse from a window on any machine; claude, codex and antigravity already sign in from any window, and rotation picks only signed-in accounts (docs/accounts.md, How long a login lasts)" :state :doing)
  (:id "t-accounts-drivers" :type :task :title "5d. Drivers take the session's account (the environment each driver starts with) in place of the drivers file's --account, and tell their AI where the config lives and its verbs (configBrief); each driver reports a usage limit as the protocol's `usage-limit` error (the Claude driver now reports a rate limit as `harness`; its model, ClaudeDriver.tla, changes with it), so that the server rotates the session; a driver per provider; a switch the harness cannot resume, within or across providers, starts fresh seeded with a summary of the conversation so far" :state :done
   :evidence ("src/server/drivers.cpp: the session's account bound in its driver's line" "src/server/config_repo.cpp configBrief: tests/accounts/config_repo_test.cpp" "drivers/claude/src/protocol.ts, drivers/rpc/test_driver.py: usage-limit; drivers/rpc: codex, antigravity, grok and muse drivers" "src/server/supervisor.cpp: an account switch starts afresh with a summary; tests/server/supervisor_test.cpp"))
  (:id "t-accounts-window" :type :task :title "5e. Window: the account menu under an AI's tab (Command-Up/Down, /account) selects a session's account from its AI's, or auto leaves it to the server's rotation" :state :done
   :evidence ("models/AccountMenu.tla, models/AccountMenuTrace.tla: ctest -L model" "#107: the account menu under an AI's tab, and /account, /login, /logout; AGENTS.md (Command-Up/Down)"))
  (:id "t-accounts-remote-instance" :type :task :title "5f. A driver on the instance's machine: a session whose instance is on another machine than the server's gets its driver started there, in the instance's directory, over the fleet's ssh by the machine's name (today it gets a notice and no driver, and a session whose instance moves to another machine is told and its driver ends once no turn is open). Moving an instance within the server's machine is done: the driver restarts in the new directory, resuming there when it is the same directory, else starting afresh seeded with a summary of the conversation so far; on another machine the same, once the driver runs there" :state :todo)
  (:id "t-accounts-ai-limit" :type :task :title "5g. An AI limited to its directory: ais.json's \"limit\" (true for an AI added, false only by an edit), accounts.json's \"billing\" (an AI on an API-billed account is always limited), decided by the server at every driver start and passed as --limit cwd; the Claude driver enforces it with Claude's sandbox, Claude's working-directory limit and the hook, and refuses a start it cannot limit" :state :done
   :evidence ("models/Accounts.tla: ctest -L model tlc_accounts_limit tlc_accounts_witness_start_ignores_ai tlc_accounts_witness_start_ignores_billing tlc_accounts_witness_link_api_unlimited tlc_accounts_witness_add_ai_open tlc_accounts_witness_limit_silent" "tests/accounts/accounts_walk.cpp: ctest -L model tlc_accounts_trace_* (tlc_accounts_trace_faulty_limit_rejected)" "tests/accounts/accounts_test.cpp: ctest -L unit accounts_unit_limits" "tests/server/supervisor_test.cpp: ctest -L unit supervisor_unit_limit" "drivers/claude/test/unit: npm test (limitOf, the hook's limit, prepare's refusals, --limit)" "drivers/claude/test/functional/wall.test.ts: NEXUS_WALL_RUN=limited and limited-nohook, on macOS, Ubuntu and WSL2 in CI"))
  (:id "ai-github-own-login" :type :task :title "GitHub and ssh for an AI move from the person's own logins to a fleet login with fewer permissions: today every AI's git, nexus_github and nexus_ssh run on the person's GitHub login and ssh keys through its driver (docs/security.md, GitHub and ssh for an AI; Glenn 2026-11-29: until he creates it, the github they can use is his own); an AI's own ssh alias (github_ssh_alias) replaces the default for that AI" :state :todo
   :note "2026-11-30, Glenn: \"I would really like both ssh and github to go through nexus mcp.\" and \"This way we can centrally specify what keys to use (per-AI, default if not specified across all AIs)\". This task now points at t-fn-ssh-gh-mcp: keys and logins are chosen centrally (a default for all AIs plus a per-AI override, never per repo), for every AI, admin included. Security roadmap: g-nexus-own-login.")
  (:id "t-ais-window" :type :task :title "6. Window: an AI tab shows the conversation" :state :done
   :evidence ("#40: the window shows streamed text, tool lines, stop and the state cursor" "tests/window/test_input.cpp: ctest window_input (toolLinesAreOneCompactLine, stateCursorUnderTheLastText)"))
  ; Feedback for Prax's author (a gap nexus works around, AGENTS.md): no table renders it.
  (:id "prax-json-strict-utf8" :type :task :title "Prax feedback: a strict mode for lib/json and lib/core's UTF-8" :state :todo
   :note "prJsonParse reads ill-formed UTF-8 inside strings, and a \\u escape of a lone surrogate, as U+FFFD without an error; prUtf8Validate accepts encoded surrogates; neither has a strict option. nexus checks each driver protocol line itself (src/driver/protocol.cpp illFormedAt, loneSurrogateAt). Confirmed by a second reader on 2026-11-10.")
  (:id "prax-fixed-mask" :type :task :title "Prax feedback: a password field whose mask does not show the length" :state :todo
   :note "Prax's password edit (lib/ui/src/ui_text_edit.cpp) shows one U+2022 for each code point, so the dialog shows how long a secret is; docs/secrets.md wants a fixed row of dots whatever the length. Not yet checked by a second reader; that comes before it goes to Prax's author.")
  (:id "prax-wipe-password-buffers" :type :task :title "Prax feedback: a password field that overwrites its edit buffers when its text is cleared or replaced, and when it is destroyed" :state :todo
   :note "Prax's password edit (lib/ui/src/ui_text_edit.cpp) keeps a password out of the clipboard but frees its text without overwriting it, so the secret dialog's value stays in the window's memory until it is reused (docs/secrets.md, The dialog). nexus overwrites its own copies. Not yet checked by a second reader; that comes before it goes to Prax's author.")
  (:id "secrets-walk-drivers" :type :task :title "The secret dialog's trace walk drives the real Drivers too, over a fake harness, so each secret line a driver's standard input receives is in the trace's records" :state :done
   :evidence ("src/server/drivers.h: Drivers::Host in-memory process and pipe seam" "tests/sync/secrets_walk.cpp, models/SecretsTrace.tla: ctest -L model -R '^tlc_secrets_trace_' (tlc_secrets_trace_seed_*, tlc_secrets_trace_faulty_driver_rejected, tlc_secrets_trace_faulty_driver-echo_rejected)" "docs/secrets.md, models/README.md"))
  (:id "login-life-codex" :type :task :title "A codex account's login lives by itself: the Codex CLI's ChatGPT sign-in (auth.json) is refreshed by the CLI and its refresh token rotates, so nexus stores it once (through the secret dialog, or codex login --device-auth on the server) and lets the CLI keep it; a refresh the provider refuses asks again, saying why (docs/accounts.md, How long a login lasts)" :state :todo
   :note "Waits on a codex driver. Sources: the Codex authentication docs; openai/codex codex-rs/core/src/auth.rs (refresh about every 8 days and on a 401).")
  (:id "login-life-gemini" :type :task :title "A gemini account's login lives by itself: the Gemini CLI's Google sign-in (oauth_creds.json) is refreshed unattended from its refresh token, so nexus stores it once and lets google-auth-library keep it; a refresh the provider refuses asks again, saying why" :state :todo
   :note "Waits on a gemini driver. Sources: geminicli.com/docs/get-started/authentication; google-gemini/gemini-cli packages/core/src/code_assist/oauth2.ts (access tokens about an hour).")
  (:id "login-life-api-keys" :type :task :title "API keys (Anthropic Console, OpenAI, Gemini, xAI) last until revoked: stored once, never asked again but on a 401 the provider gives, saying so; an xAI key's optional expiry is read once and noticed 30, 7 and 1 days ahead as a claude login's year is" :state :todo
   :note "Waits on a provider of nexus that stores a key. Source for the optional expiry: docs.x.ai.")
  (:id "t-screen-observation" :type :task :title "Human-authorized screen observation for an AI" :state :todo)
  (:id "t-desktop-input" :type :task :title "Human-authorized desktop pointer and keyboard input" :state :todo)
  (:id "t-launcher-in-nexus" :type :task :title "A launcher inside nexus that replaces Quicksilver (Glenn, 2026-12-03: \"(we will eventually replace quicksilver with something in nexus)\")" :state :todo)
  (:id "t-heads-down" :type :task :title "Heads-down: server-side timer and queue, stop always gets through, one away-report" :state :todo)
  (:id "t-fleet" :type :task :title "Fleet: the machines and what runs on each" :state :todo)
  (:id "t-machines-from-server" :type :task :title "The fleet's machine list from the server, as the AIs are: the server sends the machines it knows in its state (nova-config an optional source on the server's side), and the window stops reading nova-config for the terminal tabs' machine labels (src/remote.cpp, the client config's nova-config key), its last outside tool" :state :todo)
  (:id "t-sprint" :type :task :title "Sprint: see and deal cards in the window" :state :todo)
  (:id "t-panels" :type :task :title "Panels: data rendered by nexus, never code loaded into it" :state :todo)
  (:id "t-nexus-ai-tools" :type :task :title "One nexus tool catalog for Claude, Codex, Antigravity, Grok and Muse" :state :done
   :evidence ("drivers/rpc/test_project_tools.py, drivers/rpc/test_harness_tools.py, drivers/rpc/test_codex_account.py: every listed tool approved" "#203: every listed tool run live on Studio from Codex, Grok and Muse; #172, #174"))
  (:id "t-nexus-ai-inbox" :type :task :title "nexus owns each AI inbox and its designated receiving session" :state :todo)
  (:id "t-nexus-reserve-slots" :type :task :title "Expose shared and exclusive host reservations via MCP" :state :done :evidence ("tools/reserve/main_test.go" "drivers/rpc/test_project_tools.py"))
  (:id "t-nexus-cairn-notes" :type :task :title "Expose session-scoped Cairn storage and keyword search via MCP" :state :done :evidence ("tools/cairn/call_test.go" "drivers/rpc/test_project_tools.py"))
  (:id "t-nexus-roadmap-tool" :type :task :title "Ship the roadmap renderer and drift checker over MCP" :state :done :evidence ("tools/roadmap/call_test.go" "drivers/rpc/test_project_tools.py" "drivers/claude/src/roadmap.ts"))
  (:id "t-nexus-ai-work" :type :task :title "Expose shared memory, roadmaps, reservations, registry, fleet, sandboxed work and credential-backed operations through the catalog, scoped to the calling AI and workspace" :state :done :evidence ("docs/nova-tools.md: every nova-cairn, nova-reserve, nova-config, nova-fleet, nova-sandbox and nova-secrets verb available or adapted (#186, #190, #194)" "tools/toolkit/check_ports.py" "tests/driver/toolkit_package.py" "tests/driver/toolkit_package.mjs"))
  (:id "t-nexus-ai-sprint" :type :task :title "Run the Sprint card lifecycle from nexus, including dependencies, reviews, merges, coordinator decisions, scheduling, monitoring and recovery" :state :done
   :evidence ("docs/service-migration.md: the sprint scheduler, watcher, worker and dashboard run under nexus-server on Studio" "tools/sprint/functional_test.go, tools/sprint/main_test.go: nexus_sprint, every verb an AI uses (#197)"))
  (:id "t-nexus-one-app-proof" :type :task :title "Qualify the standalone nexus installation and migrate existing data" :state :todo
   :note "Glenn, 2026-11-29 (relayed by the coordinator): \"I want actually for nexus to become fully self sufficient.\" Nexus.app carries everything it needs to run on a Mac. Only its data (~/.nexus/server's store and config, the AIs' homes) and the AI harness accounts live outside it. Measured from the drivers file, services.json, the launch agents and the running processes on 2026-11-29, these live outside today and must come inside, or be built and placed with each build:\n- the policy runtime venv (~/.nexus/server/policy-runtime), the sign-in helper venvs (signin-helpers/*) and grok in that venv;\n- the recovery wrappers in ~/.nexus/studio-recovery (node, with-push-guard, with-rowan-github, profile);\n- codex in harness-binaries, /opt/homebrew/bin/agy and ~/.local/bin/claude;\n- ~/.local/bin/nova-secrets, nova-bus, nova-sprint, sprint-landwatch and nova-config, which services.json names;\n- /opt/homebrew/bin/sops and redis-server.\nThe drivers file and services.json name all of these by absolute path. Fleet machines are out of scope: fleet plays build them up.")
  (:id "t-one-app" :type :task :title "nexus is the sole required background executable per host" :state :doing
   :note "Glenn, 2026-11-29 (relayed by the coordinator): \"if we use nova tools and nova sprint stuff, we have to run these all as child processes under Nexus.app\", \"nexus is the app. It's the OS\", and \"(I mean they could run under, for example, a child bash shell etc...)\". The rule: on the Mac every nexus and nova process is a child (direct or through a shell) of Nexus.app in server mode, and nothing runs as its own launch agent or detached process. The one launch agent for the server is com.robotgamedevelopers.nexus-server (nexus server supervise --launchd), plus the client's own. The sprint run, the worker, landwatch, the bus hooks and redis are service-child processes from services.json. Order: (1) one program (t-mh-one-binary, done); (2) every process under Nexus.app's tree, with the stray launch agents gone; (3) the helpers shipped inside Nexus.app, not in ~/.local/bin; fold into the one binary only where it is cheap (t-mh-tools-verbs). Fleet machines are out of scope: fleet plays build them up (2026-11-30: the fleet worker plan brings benches in, t-fn-l1). 2026-11-30, Glenn: \"Nexus.app. No exceptions.\" and \"mcp is the way\". Everything nexus runs (the Go helpers, the Python drivers and their interpreter, the Node driver, the stand-ins) folds into the one executable, and every function is an MCP tool served by it; nexus-ui folds in first (t-fn-one-exe); a CI check refuses a new executable (t-fn-one-exe-ci).")
  (:id "t-android-sounds" :type :task :title "Android: the window's sound cues, as on every client: the shared voice over an AAudio playback stream of the system's own sounds, so its volume and silent modes apply" :state :done
   :evidence ("src/ui_audio_aaudio.h, src/ui_audio_android.cpp: an AAudio output stream, float, shared, usage ASSISTANCE_SONIFICATION and content SONIFICATION, never input; ui_audio_aaudio_unit drives it over a fake AAudio" "src/main_android.cpp attaches its View to UiSounds (src/ui_sounds.h), /quiet kept per server; ui_audio_output_unit checks each client's main attaches" "cmake/ui_audio_packaged.cmake: build_unit_ui_audio_packaged_android, and after every link of libnexus.so; MISSING on main before this change"))
  (:id "t-android-client" :type :task :title "Android client: a third client of the server, the iOS client's view, frame host, board and link over a Prax Android backend, with the same in-app ssh and nothing weaker" :state :todo
   :note "A proof build on 2026-12-03 compiled every platform-neutral client library and Prax's core, text, layout, ui, draw and Vulkan libraries for arm64-v8a with NDK r30 at API 33. Missing: Prax's Android app backend, its Android Vulkan surface, a font source and an audio output on Android; OpenSSL's libssl for Prax's TLS; the Starlark runtime built for aarch64-linux-android.")
  (:id "t-ios-client" :type :task :title "iOS client: one universal iPhone and iPad app, a second client of the server (docs/ios.md): the window over Prax's UIKit backend, the link with an in-app ssh, signed for a device by tools/ios-device-run" :state :doing
   :note "Built and tested in CI (.github/workflows/ios.yml): tests/ios (window_ios_state_shot_*, window_ios_status_no_tabs, ios_ssh_unit, ios_ssh_gate, ios_ssh_functional). Next: the iPhone's form (a menu of tabs), voice in and out, and the iPhone's side of the watch's relay (docs/watch.md).")
  (:id "ios-ssh-edges" :type :work-set :children ("t-edge-1" "t-edge-3" "t-edge-4" "t-edge-18"))
  (:id "t-edge-1" :type :task :title "EDGE-1: the in-app ssh accepts a host key of a type it has not pinned yet for a host it already knows; pin per host, not per key type" :state :todo)
  (:id "t-edge-3" :type :task :title "EDGE-3: nexus-ios-gate admits any argument and any NEXUS_ variable; admit only the exact command shapes and the variables the link sends" :state :todo)
  (:id "t-edge-4" :type :task :title "EDGE-4: the device's ssh key is a plain file that goes into backups; keep it in the Keychain, this device only" :state :todo)
  (:id "t-edge-18" :type :task :title "EDGE-18: the device's key file is written without O_NOFOLLOW, fchmod, a full-write loop or fsync; write it the way the journal writes" :state :todo)
  (:id "t-windows-per-pr" :type :task :title "windows.yml per pull request inside 2 minutes" :state :todo
   :note "2026-12-03: main builds again under MSVC /W4 (#803); cache-warm's windows-release green on both of captain's runners (run 47184427745). ci.yml's windows job, dispatched right after on a warm directory (run 47186302075), passed Prax's C++ libraries in 32 s, then compiled lib/draw's .slang shaders until the 2 minutes ran out. The likely cause, read from the code and not yet tried on captain: Prax's pr_slang writes its header with file(CONFIGURE), which leaves it untouched when unchanged; Ninja's restat takes that, MSBuild's timestamps do not, so the shaders compile on every build. The fix is Prax's (the fork, offered to pdoane/prax), then a pin. Until then the job is windows.yml, by hand only, so no pull request shows it skipped. 2026-12-03, later: the cause was that one, and the fork's slang-stamp fixed it (pin #822). A warm no-op build is 28 s with no shader compiled (run 47196304701). What is left is the tests. On captain the tier_pr tier takes 5 to 11 s on test programs that have run before, and 35 to 57 s on their first run after a link. That was measured in CI (runs 47196304701, 47199170283, 47201751235) and by hand on the same directory: 35.3 s, then 10.7 s. A change to a library that most test programs link (nexus_sync, Prax's core) relinks about 50 of them, and the first launch of each is slow. That is not the runner's account (NETWORK SERVICE): the by-hand runs were as the signed-in user. It is not the programs' own work: alone, bus_envelope_test runs in 0.09 s and phone_layout_test in 0.43 s. Copies made with cp do not show it. So the cost is in Windows' first run of a program the linker has just written, most likely Defender's on-access scan. An exclusion for D:\\nexus-ci on captain is a security setting on the owner's machine and needs the owner. Without one, a pull request that touches src is about 8 s checkout, 25 to 47 s build and 35 to 57 s tests, which is past the 1-minute average. Fewer test programs (one program per tier, its cases chosen by argument) would also cut it.")
  (:id "t-platforms-back" :type :task :title "Windows, iOS and watch back on per-pull-request CI after nexus is feature complete on macOS" :state :todo)
  (:id "t-real-isolation" :type :task :title "Real isolation: AIs, API-billed fleet workers and CI workers in a sandboxed microVM, VM or container (local hypervisor, or GCP or AWS)" :state :todo)
  (:id "t-sanitizers-fuzzing" :type :task :title "Sanitizers over every test program (derived, not listed), ThreadSanitizer, and fuzz targets for the hand-written parsers" :state :todo)
  (:id "t-client-module-load" :type :task :title "EDGE-5: the window's hot reload loads the copy of the client module it verified, checked by the system at load, not only before it" :state :todo
   :note "2026-11-30 audit, verified on main. The window copies the installed app into a 0700 mkdtemp directory in the per-user temporary directory, checks the copy's signature (validPackage), then dlopens it by path (src/client_reload.mm). Another user cannot reach that directory. What is left: a process running as the same user can swap the copy between the check and the load. Loading through the descriptor that was checked is not possible: macOS refuses dlopen of /dev/fd/N on an unlinked file (\"library load disallowed by system policy\", measured). The design that closes it: the hardened runtime's library validation, so the kernel checks the module's signature against the app's team as it maps it and refuses a swapped copy, for every team-signed build; an ad-hoc build cannot use it (it has no team), and stays open to its own user, which docs/builds.md states beside the cost of signing ad hoc (nexus-update-client skips its signer check for an ad-hoc app too).")
  (:id "edge-low" :type :work-set :children ("t-edge-12" "t-edge-13" "t-edge-17" "t-edge-20" "t-ts-6" "t-ts-7"))
  (:id "t-edge-12" :type :task :title "EDGE-12: link robustness: a deadline and a cap on the in-app ssh read loop while data flows (iOS, inapp_ssh.cpp); a cap on command output (command.cpp); quit that cannot hang on the client port's futures (client.cpp, client_port.h); backoff on redial (redial.h); a recover in every shim goroutine; no callback after nts_watch(node, NULL)" :state :todo)
  (:id "t-edge-13" :type :task :title "EDGE-13: the sign-in opener: open the browser only once the sign-in gate's bind is known (frame_host.cpp, signin_forward.cpp); limit the offers and tabs a server can make; sameMachine compares host names by their first label only (sync::sameMachine, frame_host.cpp:319), by design today, to be compared whole" :state :todo)
  (:id "t-edge-17" :type :task :title "EDGE-17: the window starts ssh (frame_host.cpp:1466) and wsl.exe (Windows, terminal_launch.h:49) by bare name, found on PATH; start them by full path, and keep NEXUS_WSL_RELAY out of release builds (main.cpp)" :state :done :evidence ("ctest -L unit launch_paths_unit (src/launch_paths.cpp)" "robotgamedevelopers/nexus#689")
   :note "Done 2026-12-02: ssh is /usr/bin/ssh and wsl.exe is System32's (GetSystemDirectoryW), both checked before a start with a loud error naming the path (src/launch_paths.h); NEXUS_WSL_RELAY is compiled only into a test build (CMake option NEXUS_TEST_WSL_RELAY, a configure error in Release or multi-config builds).")
  (:id "t-edge-20" :type :task :title "EDGE-20: ~UrlOpener detaches its worker after 2 s (url_opener.cpp), and on macOS that thread still holds the app's pointer; end the worker without detaching it (a suspicion, no crash seen)" :state :done
   :note "2026-12-02 (rowan/v1-url-opener-join): the opener's browser reaches the window only inside OpenerCall::borrow, which ~UrlOpener closes (waiting out one in progress) before it waits for the thread; the thread is joined, and only an in-process system call stuck past the 2 s bound (Launch Services, ShellExecute) is left detached, holding its own browser and the shared state alone. macOS opens through LSOpenCFURLRef, so the call holds no PrApp; iOS borrows for prAppOpenUrl. On Linux the xdg-open wait sees the stop and returns at once; a handler still running is left (never killed: it may be the browser in the foreground) and reaped by the next start or by the opener's end, with no reaper thread. The clock and the handler processes are injectable; the unit tests run with no real time."
   :evidence ("tests/window/test_url_opener.cpp done running borrow handler stuckchild closing: ctest -R window_url_opener_"))
  (:id "t-ts-6" :type :task :title "TS-6: Tailscale peers: short peer names can be ambiguous (lifecycle/net.go, shim/net.go); listeners accept every peer the tailnet's ACL allows (shim/net.go); identity fields are cut to the buffer without saying so (shim.go); a whole Status is read for every datagram (net.go). The window does not use the shim yet; to be fixed before it does" :state :todo)
  (:id "t-ts-7" :type :task :title "TS-7: the Tailscale state directory adopts what is already in it and follows links (statedir.go, lock.go, output.go); on Windows its owner is not checked (statedir_windows.go). To be fixed before the window uses the shim" :state :todo)
  (:id "t-journal-batch-trailer" :type :task :title "Journal: a per-batch trailer, so damage to the last record is told from a torn tail" :state :todo)
  (:id "t-store-growth" :type :task :title "Store growth: what is kept, and what a compaction rewrites, over a long life" :state :todo)
  (:id "t-audit-lows-later" :type :task :title "Low findings of the 2026-11-30 code audit left for later" :state :todo
   :note "(1) The fleet records store (tools/config/local.go Write) writes every row and the whole history again on each change, with no bound on its size: keep the history whole in an append-only journal beside a snapshot of the rows. (2) Fleet play hygiene: the runner audit (audit.yml) puts a runner's whole environment on an env command line under sudo, where it shows in the process list, and should hand it over on standard input; services.yml sets mode 0755 on every directory a service row's log names, where it should only make a missing one; both plays come from the pinned nova-tools commit, so they change there and the pin moves; tools/fleet/stage.py checks the staged CPython by its version string only and runs the uv it is given unchecked, where both should be checked by digest. (3) Claude's settings files under --setting-sources project or local (off unless a drivers-file line asks): a walled AI cannot write its project's .claude/settings.json, settings.local.json or .mcp.json by those paths (wall.ts configFiles), but can rename or link the .claude directory, and an apiKeyHelper, env or MCP server in those files runs outside the sandbox; check at each start that the files Claude will load are the person's, before it loads them. (4) Claude names a project's state folder by its directory with every character but letters and digits made '-', so two directories on one account that differ only there (AIs named a.b and a-b in ~/NexusWorkspaces) share one folder, its memory and transcripts, and a limited AI reads the other's (wall.ts projectStateOf); the registry check should refuse such a pair on one account, naming which to rename. (5) The Claude driver takes 'No conversation found with session ID' in any failed turn of a resumed session as its --resume id lost, and starts a new session without the earlier history; only a session not yet answered should be: a change to models/ClaudeDriver.tla (resume ends at the first answered turn) checked by TLC and the trace checks together with the code. (6) server.log and the services' logs only grow, and each driver's standard error goes into server.log as written: rotate them by size, across a swap and a handover, and bound what one driver's standard error may write.")
  (:id "t-win-hold-until-hello" :type :task :title "Windows depth: hold actions until the relay's Hello is read and the phase is running (wantsWrite, relay_life.cpp:197; the model's Write requires running plus a witness), so a missing or mismatched relay cannot swallow sign-in steps and secrets" :state :done
   :evidence ("src/relay/relay_life.cpp: wantsWrite holds actions and history requests until the relay's Hello is read (Running); relay_port_win.cpp wakes the writer after each feed" "models/RelayLife.tla: Write requires running; HeldUntilHello, NoSwallow; ctest -L model tlc_relay_spec tlc_relay_spec_backoff tlc_relay_witness_swallow tlc_relay_witness_early_write" "tests/relay/relay_walk.cpp: another build's Hello and a shell's not found before the Hello; ctest -L model tlc_relay_trace_seed_*" "tests/relay/relay_test.cpp: ctest -L unit relay_unit (life_held_until_hello)"))
  (:id "t-win-handle-list" :type :task :title "Windows depth: start wsl.exe with PROC_THREAD_ATTRIBUTE_HANDLE_LIST (relay_port_win.cpp:136) so it does not inherit the pipes of other child processes" :state :todo)
  (:id "t-win-one-relay" :type :task :title "Windows depth: one relay at a time holds for wsl.exe, not for the Linux relay; fix the comments and OneRelay to say so, and bind the port's real check in the trace, which relay_walk.cpp:204 re-implements" :state :todo)
  (:id "t-win-trace-binding" :type :task :title "Windows depth: close the trace binding gaps (ten of seventeen review plants escaped the trace): constrain ranWell by the relay's run time (RelayLife.tla:171); model the tells as a sequence with a no-repeat invariant; unit tests for the acked_+1 re-cut, acked going down, and ended() after stop(); widen the CI seeds" :state :todo)
  (:id "t-win-watchdog-hooks" :type :task :title "Windows depth: a watchdog for a hung relay; keep the NEXUS_WSL_RELAY test hook out of shipping builds; show a notice when history requests are dropped; show a bubble for a message sent when nextAction()==0 (frame_host.cpp:779-783)" :state :todo)
  (:id "t-iphone-scroll-model" :type :task :title "iPhone depth: a TLA+ layout model and trace check for the momentum list scroll (finger_scroll), as the rules for index arithmetic ask" :state :todo)
  (:id "t-ios-lock-trace" :type :task :title "iOS lock depth: a trace check binding the iOS lock glue to ClientLock.tla, so the lock the phone shows is the lock the model proves" :state :todo)
  (:id "t-watch-live-lock" :type :task :title "Live, not latched, wrist and lock state: nothing is spoken while locked, including cues and notices (NexusWatchApp.swift:16-20, Client.swift:94-120)" :state :todo)
  (:id "t-watch-listening-timeout" :type :task :title "A core timeout on Listening, so a voice turn that hears nothing ends (voice_turn.cpp:263)" :state :todo)
  (:id "t-watch-two-prompts" :type :task :title "Two prompts to the same AI lose the first reply: keep both (relay.cpp:483, 414-419)" :state :done
   :evidence ("watch/tests/core_test.cpp: watch_unit_twoprompts (#246)"))
  (:id "t-watch-persist" :type :task :title "Persist across restarts: the relay's events_ and awaits_ over a phone restart (relay.h:225,232); epoch_ and ack_ over a watch restart (relay.cpp:282-292); unapplied_ so lost prompts are told (nexus_watch.cpp:46)" :state :todo)
  (:id "t-watch-mac-host" :type :task :title "Mac relay host: a per-launch token and a Content-Type check on every request (watch/host/main.swift:134-171)" :state :todo)
  (:id "t-watch-other-id" :type :task :title "A frame from another watch id must not reset state, nor be accepted while locked (relay.cpp:335-348)" :state :todo)
  (:id "t-watch-model-extend" :type :task :title "Extend Relay.tla and relay_walk to the lock, events and replies, audio, a watch switch and an unknown AI; three review plants escaped (relay.cpp:452, 360, 272)" :state :todo)
  (:id "t-watch-audio" :type :task :title "Speak recorder failures aloud, and validate the audio format; the model tests are too slow under load" :state :todo)
  (:id "t-watch-mac-xcode" :type :task :title "A fleet Mac with Xcode (mini-m5) for the nightly speech test" :state :todo)
  (:id "t-lock-trace-real-view" :type :task :title "Bind the lock trace check to the view's real lock screen and input gate: the walk drives WindowLock and FrameHost::event, not ClientLock alone." :state :todo)
  (:id "t-login-switch-trace" :type :task :title "Login switch bound to its model: the hub's sign-in-then-switch (SignInClaim naming a session and another account, switchTo, switchSignedIn, dropSwitches, the learned email) driven by a random walk of sign-ins that succeed, fail, are declined or are refused as another account's identity, and logouts, its trace checked by TLC as a behaviour of models/LoginSwitch.tla in CI beside its witnesses" :state :todo)
  (:id "t-place-refuses-lock-stand-in" :type :task :title "builds place refuses a nexus.app holding the client lock's stand-in authenticator (the strings cmake/no_test_authenticator.cmake looks for), so a Debug NEXUS_TEST_AUTHENTICATOR build cannot be placed and handed out; today only CMake stops it" :state :done :evidence ("cmake/stand_in_markers.cmake" "robotgamedevelopers/nexus#680")
   :note "Found by the cold reader of #97's landing, 2026-11-26 (src/server/builds.cpp place).")
  ; The meta-harness track (Glenn, 2026-11-29): every harness the same under nexus, nova-sprint and nova-tools moved inside, and in the end one application.
  (:id "meta-harness" :type :roadmap :title "Meta-harness: every harness the same, then one nexus"
   :rows (
     ("mh-uniform" "1. Complete uniformity across harnesses: start, stop, status, delivery, health and goals behave the same under every driver, so nothing above a session depends on which harness runs it")
     ("mh-conformance" "2. A driver conformance suite every driver passes in CI: start and hello, readiness, stop within 2 s with its tools killed, mid-turn delivery exactly once, the foreground limit with check-ins, harness death and slow resume, bus send and receive, /goal")
     ("mh-retire-nova-bus" "3. The nova-bus hooks retired for AIs living in nexus: nexus's inbox and bus are their only delivery path")
     ("mh-sprint-workers" "4. nova-sprint workers run as nexus sessions, so the meta-harness gives them stop, status, delivery and health")
     ("mh-sprint-events" "5. Lane-ready and stage events for nova-sprint: the server says when a lane is free and which stage each card's session is in")
     ("mh-sprint-coordinator" "6. The sprint coordinator as a server subsystem: `nova-sprint run` and sprint-landwatch, today service-children of nexus-server, become part of the server")
     ("mh-sprint-board" "7. The sprint board as a client tab fed by the server's state, in place of the dashboard tab that loads nova-sprint's page")
     ("mh-sprint-store" "8. Card, lane and stage state live in the server's store, under its formats rule")
     ("mh-sprint-verb" "9. `nexus sprint ...`: the nova-sprint CLI becomes a verb of nexus")
     ("mh-nova-mcp" "10. Every nova-tools command an AI uses is a nexus MCP tool, the same under every harness, and sessions are steered off the nova-* commands (the native Starlark step is row 14)")
     ("mh-tools-verbs" "11. Each nova-tools piece a verb of nexus: cairn, roadmap, reserve, config, secrets, fleet and sandbox built into the one binary as `nexus <verb>`")
     ("mh-one-binary" "12. One application, `nexus`: client mode (the window) and server mode (today's nexus-server), one binary, one install, one release")
     ("mh-freeze-nova" "13. Once parity is proven inside nexus (the schema benchmark run entirely in it), nova-sprint and nova-tools are frozen and archived: no further maintenance, a README pointing to nexus, the repositories read-only")
     ("mh-starlark-tools" "14. nova-tools and nova-sprint behaviour as hot-reloaded server Starlark over C++ primitives (docs/nova-tools.md, \"After the thin wrapper\")")
     ("mh-bus-store" "15. The bus held in nexus's own store, retiring Redis")
     ("mh-sprint-state-store" "16. Sprint state held in nexus's own store, retiring Postgres")
     ("mh-claude-no-node" "17. The Claude driver without Node.js")
     ("mh-lockdown" "18. Sandbox lockdown steps 2 and 3, each gated by the per-AI readiness check (nexus-server check-ais): network limited to the harness's own model API and package registries, and writes only in the AI's own directory and temporary directories (step 1, credential stores out of reach, is built: docs/secrets.md \"Lockdown\")")
     ("mh-wake" "19. Nothing depends on an AI or a person remembering to wait or check back: the system wakes them (sub-agents and background programs outlive the turn, and their results open a turn): the TLA+ model and the rule in docs/policy.md")
     ("mh-sandbox-loopback" "20. nexus_sandbox and local services: a command run without netDeny still reaches every TCP service listening on loopback (a database, a dev server, another session's listener). Reach only the loopback ports the command names, as netAllow does under netDeny, on macOS and Linux")
     ("mh-file-tool-race" "21. Claude's file tools judged at the open, not before it: one OS wall around Claude's whole process, so a link swapped in between the hook's check and the open is refused by the kernel (docs/secrets.md, the file tools' race)")
     ("mh-own-dir-only" "22. Lockdown step 3 for every AI: an AI that is not the admin writes only its own directories and the temporary ones, never another AI's under the work root; the default only once nexus-server check-ais proves it on every AI")
     ("mh-memory-other-harnesses" "23. An AI's one memory directory for every harness, as Claude's is (docs/accounts.md, \"Where an AI's memory lives\"): Codex, Grok, Antigravity and Muse keep theirs in each account's harness home today")
     ("mh-native-goal" "24. A session goal handed to each harness's own goal feature where it has one (Claude, Codex, Grok, Muse), set and cleared through it, and typed verbatim every five minutes only where it has none (Antigravity)")
     ("mh-seed-continuity" "25. nexus-assisted memory and continuity: nexus keeps the factual cairn, gives a closing turn before every ending, a return view on waking, and prepares roll-ups; the AI writes the meaning")
     ("mh-usage-reports" "26. Token counting and usage reports: per AI and in total, per session, day and month, with automated monthly reports (for the Patreon)")
     ("mh-one-home" "27. One home: each AI lives in ~/nexus/<name> (its work, its checkout, its memory and its cairns), reads its old homes until it says it has moved, and can turn memory off; a plain AI needs no seed, no name of its own and no config (docs/one-home.md)")
     ("mh-seed-ai" "28. Seed an AI in nexus: one step creates a nova-seeded AI in its own home")
     ("mh-memory-off-antigravity" "29. Antigravity's own memory off when an AI's memory is off (docs/accounts.md, \"Memory off\")")
     ("mh-harness-updates" "Harnesses kept up to date: the server checks each harness an AI uses for a newer version at most once a day (and once a version when a start is refused as too old), installs it only when no AI on it works, holds new starts to the version before while it runs, checks every AI after and goes back if one stopped; on by default, a policy interval and per-harness pins")
     ("mh-own-claude" "The Claude driver runs the person's own claude; no bundled copy: setup names it (--claude, the same path as the config's), installs the driver without the Agent SDK's optional per-platform Claude (318 of the 379 MiB), and the driver refuses a start without it or on one older than the version its walls were measured on; a drivers file without --claude runs the claude found on the PATH or in its standard places")
     )
   :columns (("done" "done"))
   :cells (
     ("mh-uniform" "done" "t-mh-uniform")
     ("mh-conformance" "done" "t-mh-conformance")
     ("mh-retire-nova-bus" "done" "t-mh-retire-nova-bus")
     ("mh-sprint-workers" "done" "t-mh-sprint-workers")
     ("mh-sprint-events" "done" "t-mh-sprint-events")
     ("mh-sprint-coordinator" "done" "t-mh-sprint-coordinator")
     ("mh-sprint-board" "done" "t-mh-sprint-board")
     ("mh-sprint-store" "done" "t-mh-sprint-store")
     ("mh-sprint-verb" "done" "t-mh-sprint-verb")
     ("mh-nova-mcp" "done" "t-mh-nova-mcp")
     ("mh-tools-verbs" "done" "t-mh-tools-verbs")
     ("mh-one-binary" "done" "t-mh-one-binary")
     ("mh-freeze-nova" "done" "t-mh-freeze-nova")
     ("mh-starlark-tools" "done" "t-mh-starlark-tools")
     ("mh-bus-store" "done" "t-mh-bus-store")
     ("mh-sprint-state-store" "done" "t-mh-sprint-state-store")
     ("mh-claude-no-node" "done" "t-mh-claude-no-node")
     ("mh-lockdown" "done" "t-mh-lockdown")
     ("mh-wake" "done" "t-mh-wake")
     ("mh-sandbox-loopback" "done" "t-mh-sandbox-loopback")
     ("mh-file-tool-race" "done" "t-mh-file-tool-race")
     ("mh-own-dir-only" "done" "t-mh-own-dir-only")
     ("mh-memory-other-harnesses" "done" "ai-memory-other-harnesses")
     ("mh-native-goal" "done" "t-mh-native-goal")
     ("mh-seed-continuity" "done" "t-mh-seed-continuity")
     ("mh-usage-reports" "done" "t-mh-usage-reports")
     ("mh-one-home" "done" "ai-one-home")
     ("mh-seed-ai" "done" "ai-seed-in-nexus")
     ("mh-memory-off-antigravity" "done" "ai-memory-off-antigravity")
     ("mh-harness-updates" "done" "t-mh-harness-updates")
     ("mh-own-claude" "done" "t-mh-own-claude")
     ))
  (:id "t-mh-harness-updates" :type :task :title "Each harness kept up to date by the server, safely" :state :done
   :note "The owner, 2026-12-01: \"OK I think i would like nexus to do the claude update (and equivalent updates for command line harnesses automatically).\" The Studio's claude sat at 2.1.289 while PR #596 needs 2.1.322. Rowan, 2026-12-01: Claude (claude install <version>, checked against the release server's latest) and Codex (codex update, checked against its latest GitHub release) are checked without installing, Grok (grok update) and Antigravity (agy update) can only install their newest, so the updater runs at a safe moment and a refused version holds them, Muse has no known updater and reports its version. Going back flips the links the update changed, or puts back the copy kept in harness-keep. Needs PR #588 (the canary), Claude's starts are held to the version before only once its drivers line names its program (PR #596), and until then its update waits. Not verified: no vendor's updater or check was run; the release server's latest as the channel claude update follows, whether codex update keeps earlier releases, agy update's own background updater."
   :evidence ("docs/harness-updates.md" "src/server/harness_update.h" "models/HarnessUpdate.tla: ctest -L model tlc_harness_update_spec_* tlc_harness_update_witness_*" "tests/server/harness_update_walk.cpp, models/HarnessUpdateTrace.tla: ctest -L model tlc_harness_update_trace_*" "tests/server/harness_update_test.cpp: ctest -L unit harness_update_unit_*" "tests/server/harness_update_functional.cpp: ctest harness_update_functional" "tests/policy/harness_updates.cpp: ctest policy_unit_harness_updates"))
  (:id "t-mh-own-claude" :type :task :title "The Claude driver runs the person's own claude; no bundled copy" :state :done
   :note "Glenn, 2026-12-01: \"so we can be dependency free\" \"simpler, minimal. more portable.\" \"that's super fat.\" The staged driver's node_modules was 379 MiB (61 MiB after, macOS arm64, du), 318 MiB of it the second copy of Claude Code the Agent SDK bundles as an optional dependency, which a plain setup ran. Now setup finds the person's claude, refuses one that does not run or is older than 2.1.322 (the pinned SDK's claudeCodeVersion, the version the walls and the stream fixtures were measured on) as missing with `claude update`, writes --claude <path> in the drivers lines and the same path as the config's claude (sign-in), and installs with npm ci --omit=dev --omit=optional. The driver runs --claude; without it (the drivers files from before, the studio's among them) the configured claude, else the one on its PATH, in ~/.local/bin, ~/.claude/local, /opt/homebrew/bin, /usr/local/bin or /usr/bin (claude.ts claudeToRun, findClaude). It refuses a start or a check with none, with one that does not answer --version with a version it reads, one older than measured, or a verified account's --auth-claude naming another; the limit now holds on that Claude. The person's claude, its real file and its folder are programs no tool may write (wall.ts programsOf). Newer Claude versions start and are unmeasured."
   :evidence ("drivers/claude/src/claude.ts" "drivers/claude/test/unit/claude.test.ts: npm test" "drivers/claude/test/unit/check.test.ts: npm test" "tests/server/setup_test.cpp drivers, claude: ctest setup_unit_drivers setup_unit_claude" "tests/server/setup_functional.cpp first: ctest setup_functional_first" "docs/setup.md" "docs/driver-protocol.md harness"))
  (:id "t-mh-native-goal" :type :task :title "A session goal through each harness's own goal feature" :state :todo
   :note "Glenn, 2026-12-02, after his first goal: \"Seems like we might need to hook into the goal per-harness still\", \"so each harness gets an actual goal impl\", \"and if the harness doesn't have /goal\", \"then we make our own!!!\" and \"which is that we literally stick it in like I type it, every 5 minutes.\" Today every harness gets the goal as an ordinary prompt, sent at once and again every five minutes (Hub::serveGoals, Drivers::remind), steered into a running turn. Read off the vendor programs on the Mac Studio (strings only, no session): Claude 2.1.333 has /goal <condition> (it checks after each turn and keeps working; refused when hooks are restricted or the workspace is untrusted); Codex 0.153.4 has thread/goal/set, get and clear in its app-server (features.goals); Grok 1.0.92 advertises an ACP command goal (<objective> | status | pause | resume | clear); Muse has goal/set, edit, clear, pause and resume, and the driver now removes its goal tools (muse_account.py); Antigravity shows none. A harness whose own goal persists and repeats by itself is not also sent the five-minute text, or it gets the goal twice: the server keeps the schedule only for a harness without one. Each needs a live recording of its goal requests before it is wired (none exists offline). Measure: in drivers/rpc's and drivers/claude's tests, a set, a reminder and a clear reach each harness exactly once by its own mechanism, and Antigravity's by the verbatim text, with the display and /goal unchanged.")
  (:id "ai-one-home" :type :task :title "One whole home for every AI, and the plain case first" :state :doing
   :evidence ("models/OneHome.tla, witnesses WOneHomeKeepRead and WOneHomeMemoryPerAccount: ctest -L model tlc_one_home_*" "tests/model/one_home_walk.cpp, models/OneHomeTrace.tla: tlc_one_home_trace_seed_*, tlc_one_home_trace_faulty_*_rejected" "tests/server/one_home_test.cpp: server_unit_one_home (plain AI, no memory, plan, refusals), server_functional_one_home (a real make: the old home byte for byte the same)" "tests/accounts: accounts_unit_one_home, accounts_unit_no_memory, accounts_unit_hub_unnamed_ais" "tools/cairn/home_test.go; drivers/claude test/unit/memory.test.ts (memory off)" "docs/one-home.md")
   :note "Friends asked (Emma, Rowan, Johnny); Glenn's rulings, 2026-12-01: everybody moves to ~/nexus/<name>, no bulk copy, old homes read only until the AI says it has moved, plain users first, memory off for anyone who wants it, a tab named for the product (Claude, ChatGPT, Gemini, Grok, Muse). Done in code: home_root, cairns, old_homes and memory true/false in ais.json; nexus-server home plan|make|moved|show; the old homes given read only (--read-dir), a drop stopping a running turn; cairns written into the AI's own store with the old store readable and an import offered; the opening naming one real path; an AI added with no name named for its product. Left: the rpc drivers' --no-memory and --read-dir (with #587), the default home moved from ~/NexusWorkspaces (a locked rule in AGENTS.md, Glenn's word), and each AI's move, run with that AI.")
  (:id "ai-seed-in-nexus" :type :task :title "Seed an AI in nexus: one step creates a nova-seeded AI in its own home" :state :todo
   :note "Glenn, 2026-12-01: \"it should be easy to create new nova seeded AIs inside it.\" A step up from the plain AI, never needed for one: one step makes the home (docs/one-home.md) from the public nova seed, points ais.json's memory and cairns into it, and the AI names itself in its first session. Not built yet. The hard rule for whoever builds it: germinating a seed is a birth, never a test; no test, fixture, CI job or dry run may ever germinate a real seed or start a real AI from one. Tests use an inert stand-in directory.")
  (:id "ai-memory-other-harnesses" :type :task :title "An AI's one memory directory for Codex, Grok, Antigravity and Muse" :state :done
   :evidence ("drivers/rpc/nexus_rpc/memory.py: --memory-dir opened and refused as drivers/claude/src/memory.ts does" "drivers/rpc/nexus_rpc/ai_dirs.py: MEMORY.md in the startup text, 16 KiB, cut at a line end" "drivers/rpc/test_driver.py: test_memory_is_the_same_directory_on_every_account (codex, antigravity, grok, muse; accounts sample then second), test_memory_directory_refusals" "drivers/rpc/test_check.py: test_the_memory_directory_is_checked_as_a_start_opens_it_and_never_made" "drivers/rpc/test_ai_dirs.py: the index cap, links not read, Codex's profile and the project shell's wall grant exactly the memory (write)" "src/server/home.h takesMemoryDir: server_unit_home, ais_unit_health (on main, 3d9d881d)" "docs/accounts.md: Memory on Codex, Grok, Antigravity and Muse")
   :note "Done 2026-12-01: no harness has a setting the AI's own directory can be given to (Codex's own memories, in CODEX_HOME/memories, are rewritten by its consolidation, MEMORY.md included; Grok, Antigravity and Muse have their file tools off), so the driver gives the index in the startup text and opens the AI's own sandbox (Codex's profile, the project shell's wall) to that one directory. Rowan living inside nexus, 2026-12-01: an AI woke with an empty memory after an account switch. Claude now takes the AI's own directory (--memory-dir, autoMemoryDirectory). The RPC harnesses run with HOME set to the account's harness home (drivers/rpc/nexus_rpc/account_runtime.py home_for, process_env), so whatever memory each keeps (Codex under CODEX_HOME, Antigravity's saved memory under ~/.gemini, Grok under GROK_HOME) is per account. Each needs its own way in: a setting or variable naming where its memory is, where the harness has one, else a link in each account's home to the AI's directory, made at the driver's start and never a copy; and its sandbox profile opened to that one directory. Measure: memory written on one account is read on the next, for each harness, in drivers/rpc's tests.")
  (:id "ai-memory-off-antigravity" :type :task :title "Antigravity's own memory off when ais.json turns an AI's memory off" :state :todo
   :note "Found writing --no-memory (2026-12-01): Codex's memories and Grok's are switched off (docs/accounts.md, Memory off), Muse has no memory tool in its session, and Antigravity's nexus agents have no memory tool; but agy's language server carries memory settings of its own (disable_memory, disable_auto_generate_memories) and no CLI setting reaching them was verified. Measure: an agy start with the setting, under the account's own .gemini, writes no memory across two conversations, in drivers/rpc's tests or a fixture.")
  (:id "t-mh-wake" :type :task :title "The wake: its TLA+ model and the rule in docs/policy.md" :state :done
   :evidence ("models/RpcWake.tla: ctest -L model tlc_rpc_wake tlc_rpc_wake_wide tlc_rpc_wake_witness_*" "drivers/rpc/wake_walk.py, models/RpcWakeTrace.tla: ctest -L model tlc_rpc_wake_trace_*" "drivers/rpc/test_driver.py: test_codex_result_of_an_agent_ended_in_the_turn_wakes_the_ai, test_codex_result_the_ai_waited_for_in_the_turn_is_not_given_again" "docs/policy.md: Nothing depends on remembering")
   :note "Glenn, 2026-11-29: \"yes this is very good because nobody has to remember\", \"Everybody should have this.\" The drivers keep a harness up while sub-agents it runs outlive the turn and write a wake when their results are ready (docs/driver-protocol.md, Waking the AI); landed first without its model (Glenn's call for speed). Then, done: models/RpcWake.tla beside models/RpcChildAgents.tla with running-after-turn and the wake (invariants: no sub-agent ended by a turn's end; exactly one wake per batch of finished results; no wake while a turn is open), TLC on a small instance on a bench, bound to the driver by a trace check; and the rule written into docs/policy.md: nothing depends on an AI or a person remembering to wait or check back; the system wakes them.")
  (:id "t-mh-sandbox-loopback" :type :task :title "nexus_sandbox reaches only the loopback ports a command names" :state :todo
   :note "Left open on purpose by the sandbox audit fixes (2026-11-30, #313): without netDeny the network stays open, which is a stated use, and on loopback that includes every local TCP service of the machine. Linux's Landlock checks a TCP connect by port only, on every address, so naming ports there needs more than Landlock (a network namespace, or a seccomp or eBPF check of the address); macOS can name localhost:port in the profile. Measure: a nexus_sandbox command without netDeny reaches the internet and the loopback ports it names, and is refused a local listener it did not name, on both.")
  (:id "t-mh-file-tool-race" :type :task :title "Claude's file tools judged at the open: one OS wall around Claude's whole process" :state :todo
   :note "Found by the wall audit (2026-11-30). Read, Edit and Write run in Claude's own process, outside the per-command sandbox: Claude's permission check and the nexus hook judge a path, then Claude opens it, so a link a command swaps in between can still race them. Narrowing the window does not close it; only the kernel judging the open does. Option A: an outer OS sandbox around Claude's process on Linux only (bwrap nests), keeping Claude's per-command sandbox inside it; macOS stays racy, since Seatbelt cannot nest and Claude's per-command sandbox (failIfUnavailable) refuses to start inside an outer profile. Option B: on both OSes, one outer wall around Claude's whole process granting exactly the process wall, with Claude's per-command sandbox off (the commands inherit the outer wall), and Claude's own traffic sent through the driver's egress proxy, so that the outer wall's only network is the proxy's loopback port and the proxy keeps deciding what is reached. My pick is B: one wall for the file tools and the commands alike, the same on macOS and Linux, and it closes the race instead of leaving macOS open. First a tracer bullet: Claude started under one outer profile with proxy-only network on macOS and Linux, a turn run end to end, and the functional wall run (drivers/claude/test/functional/wall.test.ts) passed under it, before anything is built.")
  (:id "t-mh-own-dir-only" :type :task :title "An AI that is not the admin writes only its own directories" :state :todo
   :note "Found by the wall audit (2026-11-30). Today the process wall gives an ordinary AI (not limited, not the admin) write access to the whole work root, so it can write another ordinary AI's directory; only the admin's directories are kept out (policy::adminKeptOut), and a limited AI already writes only its own (policy::limitedWall). The step: every AI but the admin writes its own directories (its instances on this machine, its drivers-table cwd) and the temporary ones, and still reads the work root. It becomes the default only once nexus-server check-ais proves it on every AI: a probe that each AI can still commit, pull and push in its own home, build and run its tests there, and cannot write a sibling's file, green for every AI on every machine before the switch.")
  (:id "t-mh-seed-continuity" :type :task :title "nexus-assisted cairns, wrap-ups and roll-ups: what nova seed is for, native in nexus" :state :todo
   :note "Glenn, 2026-12-02: \"perhaps we could provide nexus assisted cairn work, and wrap ups and roll ups. At a level above what was possible with nova-tools?\" and \"I mean that's sort of the whole point of nova seed right there.\" After continuity across driver restarts lands (no ghosts, no silent kills, memory carried). nexus sees every turn, tool call, restart, bus message and card state, which nova-tools never did. Four parts: (1) nexus keeps the factual record of a session (what ran, PRs, messages, restarts, jobs ended) by itself; (2) a closing turn: before a restart, compaction or install, the AI is given one short turn to write its wrap-up, and the ending waits for it; (3) a return view: on waking, the last wrap-up, open jobs, pending handoffs and what changed while away come first in the AI's first turn (Stella's ask); (4) roll-ups prepared, not written: nexus gathers the period's cairns and hands them to the AI as one task at a set time. The line held: nexus never writes an AI's memory; memory is what the AI learned in its own words, and canon keeps its own rules (one writer, the keeper, with Glenn live). Per AI and off by default: an AI with no memory system is not given one. Not started; nexus is held at 0.2.x.")
  (:id "t-mh-usage-reports" :type :task :title "Token counting, automated stats and monthly reports, per AI and in total" :state :todo
   :note "Glenn, 2026-12-02: \"We could also do really interesting token counting, and automated stats and reports. Per-AI and in total each month (like for our Patreon).\" nexus already sees every turn of every harness, so it can count tokens in and out, cache reads, turns, tool calls, sessions and restarts per AI, per model and in total, by session, day and month, from what each harness reports (no estimates presented as counts). A monthly report is generated by itself: a readable page per AI and one for the whole house. Publishing it anywhere (the Patreon) stays Glenn's call; nexus prepares, never posts. Counts only, never prompt or message text. Sits beside the seed continuity work (t-mh-seed-continuity): the same record feeds both. Not started; nexus is held at 0.2.x.")
  (:id "t-mh-starlark-tools" :type :task :title "nova-tools and nova-sprint behaviour as hot-reloaded server Starlark over C++ primitives" :state :todo
   :note "On the roadmap, not worked on yet (Glenn, 2026-11-29). The wait on every AI doing basic GitHub and ssh work in nexus ended with #174 and #203. Steps: a tool-call message from the driver to the server; server Starlark events that check each request and handle refusals and output; a C++ primitive that runs commands and handles secrets, so secret values never enter Starlark; a TLA+ model of the server and Starlark exchange; the same test cases run against the current tools and the Starlark ones before each switch-over. The layer list needs Glenn's approval before anything is built. Refines the native step of t-mh-nova-mcp.")
  (:id "t-mh-bus-store" :type :task :title "The bus held in nexus's own store, retiring Redis" :state :todo
   :note "On the roadmap, not worked on yet. The wait on basic GitHub and ssh work ended with #174 and #203. Messages for AIs in nexus are kept durably in the server's store: delivered at least once, none lost across a restart or handover, threaded by reply id, visible to Glenn as today. While anything outside nexus still uses nova-bus, the server mirrors both ways between its store and Redis with no duplicates and no loss; Redis goes when nothing uses it. Modelled in TLA+ (send, deliver, ack, restart, the mirror) and bound to the code. Builds on t-mh-retire-nova-bus.")
  (:id "t-mh-sprint-state-store" :type :task :title "Sprint state held in nexus's own store, retiring Postgres" :state :todo
   :note "On the roadmap, not worked on yet. The wait on basic GitHub and ssh work ended with #174 and #203. Card, lane and stage state, and the card lifecycle (deal, take, work, review, land, release, hold, recovery), run in the server, using nova-sprint's existing TLA+ model carried over and extended for restart and handover. A one-time read-only import of the live Postgres data, checked card for card; the dashboard served from nexus's state; nova-sprint's verbs served by nexus; Postgres removed when nothing uses it. Extends t-mh-sprint-store.")
  (:id "t-mh-claude-no-node" :type :task :title "The Claude driver without Node.js" :state :todo
   :note "On the roadmap, not worked on yet. The wait on basic GitHub and ssh work ended with #174 and #203. Node is in nexus only for the Claude driver. Port it into the Python driver family (a claude backend in nexus_rpc) speaking the native claude binary's JSON-lines protocol directly, keeping every behaviour: accounts and credentials, the nexus MCP tools, permissions, stop, steering mid-turn, resume, settings, goals, cost, plain-language errors. Steps: the Python backend behind a drivers-line switch; switch Rowan after live verification; delete drivers/claude and every Node reference. The driver's TLA+ model is carried over and trace-checked.")
  (:id "t-mh-lockdown" :type :task :title "Sandbox lockdown steps 2 (network) and 3 (files), each gated by a per-AI readiness check" :state :doing
   :note "Step 1, credential stores out of reach, and the admin exemption landed in #191; the process wall in #225 and #226. Step 3 is in flight. Once GitHub, ssh and command execution go through nexus MCP tools, tighten each AI's sandbox in small steps: (1) credentials out of reach (no ~/.ssh, keychain, git credential files or secrets store); (2) network limited to the harness's own model endpoints and package registries, measured per harness, with github.com and fleet hosts only through the tools; (3) writes only in the AI's own home and temp dir. Each step becomes the default only after the readiness check (nexus-server check-ais) passes for every AI, with probes that prove what is forbidden fails and what is needed works. Rowan's own session stays exempt.")
  (:id "t-mh-uniform" :type :task :title "Complete uniformity across harnesses" :state :todo
   :note "Why: nova-sprint and the person both want width across many sessions, which only works if a session behaves the same whatever harness is under it (Claude, Codex, Antigravity, Grok, Muse, pi). Measure: the conformance suite (t-mh-conformance) passes for every driver with no per-driver exceptions, and no code above the driver protocol branches on the harness. Builds on the tool catalog and inbox rows in Layers (nexus-ai-tools, nexus-ai-inbox).")
  (:id "t-mh-conformance" :type :task :title "A driver conformance suite every driver passes in CI" :state :todo
   :note "Why: uniformity is a claim until a test says it of every driver. tests/driver/conformance_test.cpp already checks the protocol (hello, turns, stop answered, steer, secrets) against the fake and Claude drivers; this extends it to behaviour and to every driver: start and hello; readiness; stop within 2 s with the turn's tool commands killed; a message delivered mid-turn exactly once; the foreground limit and its check-ins; the harness dying and a slow resume; bus send and receive; /goal. It asserts what is already built and does not rebuild it: the stop of #160 (merged), the bus back-off of #157 (merged), sending from a turn the harness began itself (rowan/bus-send-outside-turn, merged) and heads-down's stop (t-heads-down). Measure: every case green for every driver in CI on each push, a driver with a red case not shipped.")
  (:id "t-mh-retire-nova-bus" :type :task :title "Retire the nova-bus hooks for AIs living in nexus" :state :todo
   :note "Why: two delivery paths for one AI means duplicate or lost messages and two things to keep working. Measure: an AI in nexus has no nova-bus hook installed, every message reaches it through nexus (exactly once, across a server restart, per t-mh-conformance), and the existing listeners are handed off as nexus-ai-inbox requires.")
  (:id "t-mh-sprint-workers" :type :task :title "nova-sprint workers run as nexus sessions" :state :todo
   :note "Why: today sprint workers run harnesses on their own, without nexus's stop, status, delivery or health. As sessions they get all of it for free. Step 1 of moving nova-sprint inside nexus, usable on its own. Measure: a sprint run's workers are visible and stoppable as nexus sessions, and the schema benchmark's accepted cards per hour is no lower than with standalone workers.")
  (:id "t-mh-sprint-events" :type :task :title "Lane-ready and stage events for nova-sprint" :state :todo
   :note "Why: width means handing a lane to the next card the moment it waits (CI, a review), which needs the server to say so instead of the sprint polling. Measure: the sprint deals on the event, not on a timer; lane idle time between a wait starting and the next card taking the lane, measured before and after.")
  (:id "t-mh-sprint-coordinator" :type :task :title "The sprint coordinator as a nexus server subsystem" :state :todo
   :note "Step 2. `nova-sprint run` and sprint-landwatch are already supervised as nexus-server service-children (docs/service-migration.md); here they become part of the server itself. Measure: no separate sprint process on a host; a server takeover or restart keeps every card's state. Refines t-nexus-ai-sprint in Layers.")
  (:id "t-mh-sprint-board" :type :task :title "The sprint board as a client tab fed by server state" :state :todo
   :note "Step 3. The sprint_board tab exists; it reads the server's state instead of a page nova-sprint serves. Measure: the board shows the same cards and stages as `nexus sprint` with no web server running.")
  (:id "t-mh-sprint-store" :type :task :title "Card, lane and stage state in the server's store" :state :todo
   :note "Step 4. Under the store's formats rule (a format bump with its model, readable after a rollback). Measure: a sprint's state survives a takeover and a rollback, and no sprint database runs beside the store.")
  (:id "t-mh-sprint-verb" :type :task :title "nexus sprint: the nova-sprint CLI as a nexus verb" :state :todo
   :note "Step 5. Measure: every nova-sprint verb the coordinator and workers use has a `nexus sprint` equivalent, and the sprint's own tests run against it.")
  (:id "t-mh-nova-mcp" :type :task :title "nova-tools commands as nexus MCP tools for every AI (the native step is t-mh-starlark-tools)" :state :done
   :note "Glenn, 2026-11-29: \"I think we need to replace nova tools with mcp commands.\" The pattern is in docs/nova-tools.md. Landed: steering (policy/nova_steer.py: every session's instructions carry the mapping, and nova-* stand-ins on its PATH name the tool, #184), nexus_secrets exec against the server login's store (#186), nexus_registry for nova-config (#190). Fleet, sandbox and the remaining commands, and the sprint verbs, are separate streams. Then native: the behaviour in run-time Starlark modules over generic primitives, the same cases run against the wrapper and the native code before each switch."
   :evidence ("policy/test_policy.py: steering off nova-* (#184)" "docs/nova-tools.md: every command an AI uses as a nexus MCP tool (#186, #190, #194, #197, #203)" "tools/secrets/store_exec_test.go" "drivers/rpc/test_project_tools.py"))
  (:id "t-mh-tools-verbs" :type :task :title "Each nova-tools piece a nexus verb in the one binary" :state :todo
   :note "nova-tools is converging the same way: nexus-cairn, nexus-roadmap, nexus-reserve, nexus-config and nexus-secrets are already nexus builds of nova-tools pieces (tools/, nexus-ai-work in Layers). Here each becomes `nexus <verb>` in the one binary, with fleet and sandbox after them, and nova-bus replaced by nexus's bus (t-mh-retire-nova-bus). Measure: no nova-* binary needed on a host that runs nexus.")
  (:id "t-mh-one-binary" :type :task :title "One application, nexus, in client or server mode" :state :done
   :note "Glenn, 2026-11-29: \"In the end I want only one application, 'nexus' that runs in either client or server mode.\" and \"I want a single Nexus.app executable. It runs in client mode by default. It runs in server mode with a command line flag.\" Client mode is the window, server mode today's nexus-server; one binary, one install, one release. Goes beyond one-app in Layers (the sole resident process) to one program. Measure: a clean host installs one thing and runs `nexus` and `nexus server`. Done: Nexus.app/Contents/MacOS/Nexus (bin/nexus on Linux) is the window with no argument and the server with `server <verb>`; nexus-server, nexus-signin-open and nexus-link-relay are links to it; one signing identity, com.robotgamedevelopers.nexus, so one privacy grant to Nexus.app covers both (docs/builds.md \"One program\"). The Go helpers stay plain child programs until t-mh-tools-verbs."
   :evidence ("src/launch_mode.h, tests/build/launch_mode_test.cpp: ctest build_unit_launch_mode" "src/server/build_manifest.h programProblem, folderOfProgram: ctest builds_unit_program builds_unit_names builds_functional_one_program" "src/server/supervision.cpp launchdPlist, systemdUnit: ctest supervision_unit_units supervision_functional" "src/server/launch_agent.cpp runsServerFor: ctest launch_agent_unit"))
  (:id "t-mn-1" :type :task :title "Tool schemas defined once, served to every harness" :state :todo
   :note "2026-11-30, origin/main fd007082: the schema is written more than once: nova_tool.py:20-49, sprint_tool.py:11, driver.ts:455-472. Emma's hang on 2026-11-30 came from a duplicated schema. One definition (data), served to every harness; the schema check against RE2 (t-fn-schema-re2) runs on that one source.")
  (:id "t-mn-2" :type :task :title "Failure classification table in server Starlark" :state :todo
   :note "2026-11-30, origin/main fd007082: src/server/driver_messages.cpp:22-58 holds the table that classifies a harness failure in C++. Move it to server Starlark.")
  (:id "t-mn-3" :type :task :title "Quota and plan rules per harness as data" :state :todo
   :note "2026-11-30, origin/main fd007082: backends.py:36-70 and codex_account.py:14. One per-harness table of quota and plan rules in data.")
  (:id "t-mn-4" :type :task :title "Wake prompt text from one source" :state :todo
   :note "2026-11-30, origin/main fd007082: the wake text is in driver.ts:1155-1171 and in backends.py:1039-1045. One source, as data.")
  (:id "t-mn-5" :type :task :title "Resume and recovery text and limits as policy" :state :todo
   :note "2026-11-30, origin/main fd007082: supervisor.h:93 and 113-114, and the back-off in supervisor.cpp. The text and the limits move to policy; the supervisor keeps the mechanism.")
  (:id "t-mn-6" :type :task :title "The gh allowlist as data" :state :todo
   :note "2026-11-30, origin/main fd007082: broker_tools.py:62-130. Coordinate with the broker work that moves ssh and GitHub into the server (t-fn-ssh-gh-mcp, t-fn-l2); one allowlist, as data, owned by the server.")
  (:id "t-mn-7" :type :task :title "Per-harness branches become a per-AI table" :state :todo
   :note "2026-11-30, origin/main fd007082: driver.py:33, 43, 49 and 504-596; backends.py:694-860. Each branch on the harness name becomes a row in a per-AI table.")
  (:id "t-mn-8" :type :task :title "Sign-in per provider as data" :state :todo
   :note "2026-11-30, origin/main fd007082: enroll.py:43-56 and refresh_catalog.py:67-69. How each provider signs in is a row of data.")
  (:id "t-mn-9" :type :task :title "Check fixes and deadlines as data" :state :todo
   :note "2026-11-30, origin/main fd007082: driver.py:46-60. The fixes a check offers and its deadlines are data.")
  (:id "t-mn-10" :type :task :title "Server timers moved to policy" :state :todo
   :note "2026-11-30, origin/main fd007082: server.cpp:68 and 71; ai_health.h:53; signin_runner.cpp:33; sync/signin.h:42; bus_listener.cpp:39-42. Every timer value is policy; the C++ keeps the timer primitive.")
  (:id "t-mn-11" :type :task :title "Tool timeouts from one source" :state :todo
   :note "2026-11-30, origin/main fd007082: nova.ts:13, nova_tool.py:16, driver.ts:446. One value, one place, read by all three.")
  (:id "t-mn-12" :type :task :title "Hide-mode classification in policy" :state :todo
   :note "2026-11-30: what hide mode hides is decided in policy. It hides only AI-to-AI talk, chatter and AI command-line activity; it never hides an answer to the person's commands.")
  (:id "t-mn-13" :type :task :title "Slash-command table and model aliases in policy" :state :todo
   :note "2026-11-30: the slash-command table and the model aliases live in policy, not in C++ or a driver. Related: t-fn-cmd-never-eaten.")
  (:id "t-mn-14" :type :task :title "nexus-policy (the Rust Starlark engine) folded into the binary as a library" :state :todo
   :note "2026-11-30: the Starlark engine with hot reload is a primitive of the one binary, linked as a library, no separate nexus-policy executable. Refines t-fn-one-exe.")
  (:id "t-mn-15" :type :task :title "The Go helpers folded into verbs of the one binary" :state :todo
   :note "2026-11-30: nexus-nova, nexus-sprint, nexus-reserve, nexus-secrets, nexus-sandbox (its profile contents become data), nexus-roadmap, nexus-cairn, nexus-config and toolkit become verbs. Refines t-mh-tools-verbs and t-fn-one-exe.")
  (:id "t-mn-16" :type :task :title "nexus-ui folded into a verb" :state :todo
   :note "2026-11-30, origin/main fd007082: CMakeLists.txt:488 and src/ui_tool.cpp. First of the folds, as t-fn-one-exe says. Related: t-nexus-ui-tool.")
  (:id "t-mn-17" :type :task :title "The RPC driver ported to a native verb, removing the Python runtime" :state :todo
   :note "2026-11-30, origin/main fd007082: drivers/rpc, Python, 6.6k lines. Port to a native verb, with the per-AI tables in Starlark; no Python interpreter ships. Refines t-fn-one-exe.")
  (:id "t-mn-18" :type :task :title "Remove Node: the Claude driver becomes a native verb that drives the claude CLI over its own stream-json protocol, with no Agent SDK and no Node runtime; tables and text in Starlark" :state :todo
   :note "Glenn, 2026-11-30: \"We want to remove node actually.\" and \"Remember the dependency removal discussions we had already?\" (2026-11-29: \"Let's aggressively reduce our dependencies, where we can. Node.js definitely goes.\") The Claude driver becomes a native verb that drives the claude CLI over its own stream-json protocol: no Agent SDK, no Node runtime; its tables and text are in Starlark. The same goal as t-mh-claude-no-node, not a step before it.")
  (:id "t-mn-19" :type :task :title "nexus_policy.py, nova_steer.py and ai_identity.py ported to Starlark" :state :todo
   :note "2026-11-30: three Python policy files become Starlark.")
  (:id "t-mn-20" :type :task :title "The client UI behaviour still in C++ sized and moved" :state :todo
   :note "2026-11-30: not yet surveyed. First a size of the behaviour that is still C++ in the client, then the move to Starlark and data. Continues t-look-settings-sweep and t-personal-policy.")
  (:id "t-mn-21" :type :task :title "Linux and Windows ship the same single binary, and server hosts get only it" :state :todo
   :note "2026-11-30: nexus on Linux and nexus.exe on Windows, the same one-binary rule as Nexus.app. A server host installs that binary and nothing else (no Python, no Node, no helper executables). Windows is parked (see the parked area); the Linux half is not. Follows t-mh-one-binary.")
  (:id "t-mn-22" :type :task :title "Dead code removal and clean-up passes, area by area, after each move lands" :state :todo
   :note "Glenn, 2026-11-30: \"Also, do dead code removal and clean up passes.\" After each move above lands (a table to Starlark, a helper folded, a driver ported), the code it replaced is deleted in the same area, and a clean-up pass follows: unused files, tests, flags, dependencies and docs. Goes with the dependency removal Glenn asked for on 2026-11-29: \"Let's aggressively reduce our dependencies, where we can.\"")
  (:id "t-mh-freeze-nova" :type :task :title "nova-sprint and nova-tools frozen and archived once parity is proven inside nexus" :state :todo
   :note "Glenn, 2026-11-29: \"I don't want to maintain nova-sprint or nova-tools after we complete the merge into nexus. I think nexus is the only way I want to work now.\" Parity is proven by the schema benchmark running entirely inside nexus (nova-sprint's width benchmark) at no worse a score than standalone. Then: no further maintenance, each README points to nexus, the repositories set read-only. Archiving is Glenn's org-level action, his step. Before nova-tools is archived, the public Nova seed docs that reference it get an honest pointer to nexus (nova-tools' roadmap, t-nexus-seed-pointer). Matching entries: nova-sprint's and nova-tools' roadmaps.")
  (:id "t-tab-dlls" :type :task :title "Superseded by nexus 2: tabs as plugin DLLs, each hot reloaded while nexus stays up" :state :todo
   :superseded-by "nexus-2"
   :superseded "Glenn, 2026-12-04: \"Rather than. a plugin per-tab, got it?\" The per-tab DLL is replaced by one application layer (C++ on Prax) in its own processes, started, swapped and rolled back by nexus core, with Starlark inside it (docs/design/nexus-2.md). Kept as a record; not to be built."
   :said "maybe tabs become plugin dlls / we need the hot reload / taking nexus down and bakc up = super bad mojo / i would suggest, we should consider terminal as a dll / ai window support as a dll / dashboard as a dll / corresponding to tab groups / types / yeah there is a heirarchy / nexus core -> nexus dll -> tab dll / and then there is starlark, on the client for ui / and on teh server for policy/glue"
   :note "Glenn, 2026-12-04, while scoping nexus so it is finished ('it's just that i want to scope nexus so we don't work on it FOREVER'); a plugin is a whole app like the terminal tab ('a whole email app, like our current terminal app'), native first ('that's more native than anything else'), the layering of replicant on schema. Hot reload and nexus staying up are firm; the rest is a leaning ('yep. again. maybe.'). Today the window already hot reloads its whole client as one signed module through dyld (src/client_reload.mm, t-client-module-load); this splits that one module into a module per tab group and type, as tab_groups already names them (dashboards, AIs, terminals; later editor, files, chat, mail, social), behind one stable C interface, the terminal first because it already works. The hierarchy, his: nexus core -> nexus dll -> tab dll. Nexus core is the host that never goes down; the nexus dll is the one client module it already hot reloads; tab dlls are loaded by the nexus dll, one per tab group and type, each reloaded alone. Above them, Starlark on the client for the UI: what a tab shows and how it behaves is data and Starlark, changed live by asking an AI, with no DLL rebuilt (as the configuration roadmap already has it). And Starlark on the server for policy and glue: tools, sprint and the bus policy (minimal-nexus). Open: how a tab that crashes is kept from taking nexus with it, and how a tab's state crosses a reload (the space game's module pattern)."
   :doc ("docs/plugins.md" "src/client_reload.mm"))))
