------------------------------ MODULE SandboxRelay ------------------------------
\* nova-sandbox --net-allow on Linux (tools/sandbox/netns.go): the hidden child, in a user
\* and network namespace of its own, sets lo up, makes a listener for each named pair, hands
\* each to the parent over a unix socket and closes its copy, sends the end, drops every
\* capability, applies the wall and execs the command. The parent takes listeners until the
\* end (or the socket's end, when the child stops early), relays them, and closes them all
\* once the child is gone. Any step before the exec may fail, and then no command runs.
\*
\* KeepsListener and CapsAtExec are the two orderings a bug would get wrong (the witnesses
\* turn each on and the invariants must catch them): the child not closing a listener it
\* sent, and the child execing before it drops its capabilities.
EXTENDS Sequences, FiniteSets

CONSTANTS Pairs,          \* the addresses --net-allow names (model values)
          KeepsListener,  \* witness: the child keeps its copy of each listener it sent
          CapsAtExec      \* witness: the child execs before it drops its capabilities

VARIABLES child,      \* the child's step
          made,       \* listeners the child has made
          held,       \* listeners the child holds a descriptor for
          caps,       \* the child still has its namespace capabilities
          channel,    \* messages in flight to the parent: a pair, or "end"
          parent,     \* the parent's step
          relayed,    \* listeners the parent holds and relays
          cmdHeld,    \* what the command was started holding: listeners
          cmdCaps,    \* and whether it had capabilities
          ran         \* the command started

vars == <<child, made, held, caps, channel, parent, relayed, cmdHeld, cmdCaps, ran>>

Steps == {"start", "lo", "listening", "ended", "dropped", "walled", "running", "exited", "failed"}

Init == /\ child = "start" /\ made = {} /\ held = {} /\ caps = TRUE /\ channel = <<>>
        /\ parent = "receiving" /\ relayed = {} /\ cmdHeld = {} /\ cmdCaps = FALSE /\ ran = FALSE

\* Any step before the exec may fail: the child exits and its end of the socket closes.
Fail == /\ child \in {"start", "lo", "listening", "ended", "dropped", "walled"}
        /\ child' = "failed" /\ held' = {}
        /\ UNCHANGED <<made, caps, channel, parent, relayed, cmdHeld, cmdCaps, ran>>

LoUp == /\ child = "start" /\ child' = "lo"
        /\ UNCHANGED <<made, held, caps, channel, parent, relayed, cmdHeld, cmdCaps, ran>>

\* One pair: listen, send, and (unless the witness) close the child's copy.
Hand(a) == /\ child \in {"lo", "listening"} /\ a \in Pairs \ made
           /\ child' = "listening" /\ made' = made \cup {a}
           /\ channel' = Append(channel, a)
           /\ held' = IF KeepsListener THEN held \cup {a} ELSE held
           /\ UNCHANGED <<caps, parent, relayed, cmdHeld, cmdCaps, ran>>

SendEnd == /\ child \in {"lo", "listening"} /\ made = Pairs
           /\ child' = "ended" /\ channel' = Append(channel, "end")
           /\ UNCHANGED <<made, held, caps, parent, relayed, cmdHeld, cmdCaps, ran>>

DropCaps == /\ child = "ended" /\ child' = "dropped" /\ caps' = FALSE
            /\ UNCHANGED <<made, held, channel, parent, relayed, cmdHeld, cmdCaps, ran>>

\* Landlock and seccomp; under the witness CapsAtExec the capabilities are not dropped first.
Wall == /\ \/ child = "dropped"
           \/ CapsAtExec /\ child = "ended"
        /\ child' = "walled"
        /\ UNCHANGED <<made, held, caps, channel, parent, relayed, cmdHeld, cmdCaps, ran>>

Exec == /\ child = "walled" /\ child' = "running"
        /\ cmdHeld' = held /\ cmdCaps' = caps /\ ran' = TRUE
        /\ UNCHANGED <<made, held, caps, channel, parent, relayed>>

Exit == /\ child = "running" /\ child' = "exited" /\ held' = {}
        /\ UNCHANGED <<made, caps, channel, parent, relayed, cmdHeld, cmdCaps, ran>>

ChildNext == \/ Fail \/ LoUp \/ \E a \in Pairs : Hand(a) \/ SendEnd \/ DropCaps \/ Wall \/ Exec \/ Exit

\* The parent takes one message; a pair it holds once, and the end ends the taking.
Recv == /\ parent = "receiving" /\ channel # <<>>
        /\ IF Head(channel) = "end"
              THEN parent' = "relaying" /\ relayed' = relayed
              ELSE parent' = parent /\ relayed' = relayed \cup {Head(channel)}
        /\ channel' = Tail(channel)
        /\ UNCHANGED <<child, made, held, caps, cmdHeld, cmdCaps, ran>>

\* The socket's end: the child stopped before the end message.
Eof == /\ parent = "receiving" /\ channel = <<>> /\ child \in {"failed", "exited"}
       /\ parent' = "relaying"
       /\ UNCHANGED <<child, made, held, caps, channel, relayed, cmdHeld, cmdCaps, ran>>

\* The wait returned: every listener and connection is closed.
Done == /\ parent \in {"receiving", "relaying"} /\ child \in {"failed", "exited"}
        /\ parent' = "closed" /\ relayed' = {} /\ channel' = <<>>
        /\ UNCHANGED <<child, made, held, caps, cmdHeld, cmdCaps, ran>>

ParentNext == Recv \/ Eof \/ Done

Finished == parent = "closed" /\ UNCHANGED vars

Next == ChildNext \/ ParentNext \/ Finished

Spec == Init /\ [][Next]_vars /\ WF_vars(ParentNext)

TypeOK == /\ child \in Steps /\ made \subseteq Pairs /\ held \subseteq Pairs /\ caps \in BOOLEAN
          /\ parent \in {"receiving", "relaying", "closed"} /\ relayed \subseteq Pairs
          /\ cmdHeld \subseteq Pairs /\ cmdCaps \in BOOLEAN /\ ran \in BOOLEAN

\* The command never holds a listener: only the relay accepts on them.
CommandHoldsNoListener == ran => cmdHeld = {}
\* The command never starts with a capability, even in its own namespace.
CommandHasNoCapability == ran => ~cmdCaps
\* The command runs only once every named pair is handed over.
CommandAfterEveryPair == ran => made = Pairs
\* The relay holds only what --net-allow named.
RelayOnlyNamed == relayed \subseteq Pairs
\* Closed is closed: nothing is relayed after the child is gone.
ClosedHoldsNothing == parent = "closed" => relayed = {}

\* Once the child is gone, the parent closes everything.
Closes == (child \in {"failed", "exited"}) ~> (parent = "closed")
================================================================================
