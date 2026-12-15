------------------------------ MODULE UiBundle ------------------------------
(***************************************************************************)
(* The client UI bundle from the server (docs/ui-configuration.md,        *)
(* "The UI comes from the server"; src/sync/ui_bundle.h). Glenn,           *)
(* 2026-12-11: "we need to update the UI too when we deploy. the clients   *)
(* connecting to a server should all have the same UI".                    *)
(*                                                                         *)
(* The server holds one client bundle (srv: the applied one on its         *)
(* machine, else its packaged rules); a deploy changes it. Each window     *)
(* holds its own file (local), says its stamp in its Hello when it         *)
(* connects, and the server's state for that link carries the server's     *)
(* bundle once it differs from that stamp, and from then on for the life   *)
(* of the link (carry: sync::UiBundleLink, sticky). mosh hands a window    *)
(* the newest state, so a bundle not yet taken is overwritten by the next  *)
(* (inflight). The window decides on what arrives (sync::UiBundleWindow):  *)
(* in sync when its file already is that bundle; kept when its file        *)
(* changed since it last agreed with the server (base: the Hello's stamp,  *)
(* then each bundle it took), so a person's own apply on that machine      *)
(* stands until the next connect; refused when its own validator refuses   *)
(* it (Valid[w]: an older window may refuse a newer bundle), the file      *)
(* untouched; otherwise written, atomically, and base moves to it.         *)
(*                                                                         *)
(* Version skew: an older server sends no bundle (sends = FALSE, as does  *)
(* a server with no bundle applied on its machine), and an older window   *)
(* says no stamp and takes none (takes[w] = FALSE); each leaves the       *)
(* window on its own file. What a window takes is UI policy     *)
(* alone: no grant or identity is modelled because none rides here.       *)
(*                                                                         *)
(* Faults is {} for the design. The witnesses each name one, and TLC      *)
(* finds the property it breaks: "unsticky", a link that carries only     *)
(* while the stamps differ (InSync: a window left on an old bundle after   *)
(* a deploy back to its Hello's stamp); "no-check", a window that writes   *)
(* what arrives without its validator (NeverAdoptInvalid); "no-base", a    *)
(* window that writes over the person's own edit (WritesOnlyOverBase).    *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Windows, Bundles, Valid, None, Faults

ASSUME None \notin Bundles
ASSUME \A w \in Windows : Valid[w] \subseteq Bundles
ASSUME Faults \subseteq {"unsticky", "no-check", "no-base", "frame-only", "sample-only"}

VARIABLES
    srv,        \* the server's client bundle
    sends,      \* the server is of a build that sends it (FALSE: an older server)
    takes,      \* each window is of a build that takes it (FALSE: an older window)
    conn,       \* each window is linked
    local,      \* each window's policy.bundle.json
    hello,      \* the stamp each window said in its Hello on its link
    base,       \* the stamp each window last agreed with the server on
    refused,    \* the bundle each window last refused (in memory)
    carry,      \* the link's state carries the server's bundle
    inflight,   \* the bundle in the link's newest state the window has not taken in yet, or None
    edited      \* the person changed the window's file on its own machine since it connected

vars == <<srv, sends, takes, conn, local, hello, base, refused, carry, inflight, edited>>

TypeOK ==
    /\ srv \in Bundles
    /\ sends \in BOOLEAN
    /\ takes \in [Windows -> BOOLEAN]
    /\ conn \in [Windows -> BOOLEAN]
    /\ local \in [Windows -> Bundles]
    /\ hello \in [Windows -> Bundles]
    /\ base \in [Windows -> Bundles]
    /\ refused \in [Windows -> Bundles \cup {None}]
    /\ carry \in [Windows -> BOOLEAN]
    /\ inflight \in [Windows -> Bundles \cup {None}]
    /\ edited \in [Windows -> BOOLEAN]

\* Whether the link of w carries the server's bundle b, given what it carried before (UiBundleLink::carries).
Carries(w, b, before) == sends /\ takes[w] /\ (("unsticky" \notin Faults /\ before) \/ b # hello[w])

Init ==
    /\ srv \in Bundles
    /\ sends \in BOOLEAN
    /\ takes \in [Windows -> BOOLEAN]
    /\ conn = [w \in Windows |-> FALSE]
    /\ local \in [Windows -> Bundles]
    /\ hello = local
    /\ base = local
    /\ refused = [w \in Windows |-> None]
    /\ carry = [w \in Windows |-> FALSE]
    /\ inflight = [w \in Windows |-> None]
    /\ edited = [w \in Windows |-> FALSE]

\* A window links: its Hello says the stamp of its file, which is what it agrees on from now.
Connect(w) ==
    /\ ~conn[w]
    /\ conn' = [conn EXCEPT ![w] = TRUE]
    /\ hello' = [hello EXCEPT ![w] = local[w]]
    /\ base' = [base EXCEPT ![w] = local[w]]
    /\ LET c == sends /\ takes[w] /\ srv # local[w] IN
       /\ carry' = [carry EXCEPT ![w] = c]
       /\ inflight' = [inflight EXCEPT ![w] = IF c THEN srv ELSE None]
    /\ edited' = [edited EXCEPT ![w] = FALSE]
    /\ UNCHANGED <<srv, sends, takes, local, refused>>

\* The link ends (the window quits, sleeps, or the server drops it); what was not taken in goes with it.
Disconnect(w) ==
    /\ conn[w]
    /\ conn' = [conn EXCEPT ![w] = FALSE]
    /\ carry' = [carry EXCEPT ![w] = FALSE]
    /\ inflight' = [inflight EXCEPT ![w] = None]
    /\ UNCHANGED <<srv, sends, takes, local, hello, base, refused, edited>>

\* A deploy, or `nexus-policy apply client` on the server's machine: the server's bundle changes, and every link's
\* state is made again with it.
Deploy(b) ==
    /\ b # srv
    /\ srv' = b
    /\ carry' = [w \in Windows |-> conn[w] /\ Carries(w, b, carry[w])]
    /\ inflight' = [w \in Windows |-> IF conn[w] /\ Carries(w, b, carry[w]) THEN b ELSE inflight[w]]
    /\ UNCHANGED <<sends, takes, conn, local, hello, base, refused, edited>>

\* The person applies a bundle on the window's own machine (a preview, or a deploy of the window's side).
LocalEdit(w, b) ==
    /\ b # local[w]
    /\ local' = [local EXCEPT ![w] = b]
    /\ edited' = [edited EXCEPT ![w] = conn[w]]
    /\ UNCHANGED <<srv, sends, takes, conn, hello, base, refused, carry, inflight>>

\* The window takes in the bundle its link's newest state carries (UiBundleWindow::got, then ::checked).
Deliver(w) ==
    /\ conn[w]
    /\ inflight[w] # None
    /\ LET b == inflight[w] IN
       CASE local[w] = b ->                         \* in sync: nothing to write
                /\ base' = [base EXCEPT ![w] = b]
                /\ UNCHANGED <<local, refused>>
         [] refused[w] = b ->                        \* refused before: the same bytes, the same verdict
                UNCHANGED <<local, base, refused>>
         [] local[w] # base[w] /\ "no-base" \notin Faults ->                    \* the person's own edit stands until the next connect
                UNCHANGED <<local, base, refused>>
         [] b \notin Valid[w] /\ "no-check" \notin Faults ->                     \* the window's validator refuses it: its file stays
                /\ refused' = [refused EXCEPT ![w] = b]
                /\ UNCHANGED <<local, base>>
         [] OTHER ->                                 \* checked, written atomically, adopted live
                /\ local' = [local EXCEPT ![w] = b]
                /\ base' = [base EXCEPT ![w] = b]
                /\ UNCHANGED refused
    /\ inflight' = [inflight EXCEPT ![w] = None]
    /\ UNCHANGED <<srv, sends, takes, conn, hello, carry, edited>>

Next ==
    \/ \E w \in Windows : Connect(w) \/ Disconnect(w) \/ Deliver(w)
    \/ \E b \in Bundles : Deploy(b)
    \/ \E w \in Windows, b \in Bundles : LocalEdit(w, b)

\* Weak fairness on Deliver is an obligation on the code: a window takes in what its link carries whatever else it
\* is doing. 1.0.70 broke it: the bundle was handed over only from a frame (FrameHost::pollLink), and an overlay not
\* yet shown after a launch or restart draws none, so Deliver stayed enabled and was never taken (the MacBook,
\* 2026-12-12). The link's thread hands it over now (src/link/client.cpp, ClientLink::Options::uiBundleArrived),
\* checked by window_functional_client_bundle_hidden.
Spec == Init /\ [][Next]_vars /\ \A w \in Windows : WF_vars(Deliver(w))

----------------------------------------------------------------------------

Quiescent == \A w \in Windows : inflight[w] = None

\* Once quiescent, every linked window that takes bundles, from a server that sends them, holds the server's bundle,
\* unless its validator refuses that bundle or the person changed its file since it linked.
InSync ==
    Quiescent =>
        \A w \in Windows :
            (conn[w] /\ sends /\ takes[w] /\ srv \in Valid[w] /\ ~edited[w]) => local[w] = srv

\* A step in which window w wrote the bundle its link carried (Deliver's last arm): the one way the server's bundle
\* reaches a window's file.
Wrote(w) == inflight[w] # None /\ inflight'[w] = None /\ local'[w] # local[w]

\* A window never writes a bundle its own validator refuses.
NeverAdoptInvalid == [][\A w \in Windows : Wrote(w) => local'[w] \in Valid[w]]_vars

\* An older server, or an older window, leaves the window on its own file.
OlderLeavesLocal == [][\A w \in Windows : Wrote(w) => (sends /\ takes[w])]_vars

\* Nothing rides to a window that cannot take it.
CarriesOnlyToTakers == \A w \in Windows : carry[w] => (conn[w] /\ sends /\ takes[w])

\* A window writes the server's bundle only over the file it last agreed on: never over the person's own edit.
WritesOnlyOverBase == [][\A w \in Windows : Wrote(w) => local[w] = base[w]]_vars

\* What a window is handed it takes in: every bundle in flight is settled.
Settles == \A w \in Windows : (inflight[w] # None) ~> (inflight[w] = None)

----------------------------------------------------------------------------

\* Local reload in one window (WindowApplication, checked by UiBundleLive).
\* local[w] identifies the new file even after Host::reject restores the
\* previous program. Model each load as a fresh generation. "context" passes
\* the canned probes but fails app.window on the current tab layout.
\* Loading and emitting a verdict are one step as seen by any reader on the
\* host thread. The timer needs no frame, even before the first reveal.
LiveStart == [kind |-> "good", live |-> 0, previous |-> 0,
              verdict |-> "none", writes |-> 0, shown |-> FALSE]

LiveKinds == {"good", "bad", "context"}

LiveLoad(w, kind, app, after) ==
    /\ LocalEdit(w, local[w] + 1)
    /\ LET skip == "frame-only" \in Faults /\ ~app.shown
           accept == kind = "good" \/ ("sample-only" \in Faults /\ kind = "context")
       IN after = [kind |-> kind,
                   live |-> IF skip \/ accept THEN local'[w] ELSE app.live,
                   previous |-> app.live,
                   verdict |-> IF skip THEN "none" ELSE IF accept THEN "yes" ELSE "no",
                   writes |-> IF skip THEN 0 ELSE 1,
                   shown |-> app.shown]

\* A repeated timer tick or a frame consumes the checked generation without
\* another verdict. The old sample-only timer accepted a context-specific
\* failure and a previously shown window then refused it again on the frame.
LiveRead(w, frame, app, after) ==
    /\ UNCHANGED vars
    /\ LET again == frame /\ app.shown /\ "sample-only" \in Faults
                    /\ app.kind = "context" /\ app.live = local[w]
       IN after = [app EXCEPT !.shown = @ \/ frame,
                             !.live = IF again THEN app.previous ELSE @,
                             !.writes = IF again THEN @ + 1 ELSE @,
                             !.verdict = IF again THEN "no" ELSE "none"]
=============================================================================
