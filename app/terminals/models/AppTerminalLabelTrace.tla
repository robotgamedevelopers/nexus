--------------------------- MODULE AppTerminalLabelTrace ---------------------------
(* Trace validation of AppTerminalLabel over the real TabLabel (tests/terminal_label_walk.cpp, which writes
   AppTerminalLabelTraceData.tla): each record holds one observation's arguments, the code's state after it, and the label
   the code draws for every title. *)
EXTENDS Integers, Sequences, TLC, AppTerminalLabelTraceData

VARIABLES remote, before, after, masking, tail, last, l

T == INSTANCE AppTerminalLabel WITH Titles <- TraceTitles, Remotes <- TraceRemotes, Bug <- "none"

\* the spec's state and labels equal what the code recorded at step k (step 1 is the code before any observation)
Matches(k) ==
    LET s == Trace[k] IN
    /\ remote = s.code.remote
    /\ before = s.code.before
    /\ after = s.code.after
    /\ masking = s.code.masking
    /\ tail = s.code.tail
    /\ \A t \in DOMAIN s.labels : T!Label(t) = s.labels[t]

TraceMatches == Matches(l)

traceVars == <<remote, before, after, masking, tail, last, l>>

TraceInit == l = 1 /\ T!Init

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ LET s == Trace[l + 1] IN
       /\ s.remote \in TraceRemotes \cup {T!NoRemote}
       /\ s.title \in TraceTitles
       /\ T!Observe(s.remote, s.title, s.late)

\* A step the model cannot take: the record moves on and the state stays, so TraceMatches judges it.
Stay ==
    /\ l = Len(Trace) \/ ~ENABLED TraceNext
    /\ l' = (IF l < Len(Trace) THEN l + 1 ELSE l)
    /\ UNCHANGED <<remote, before, after, masking, tail, last>>

TraceSpec == TraceInit /\ [][TraceNext \/ Stay]_traceVars

LabelSpec == T!Spec
TypeOK == T!TypeOK
TailMasks == T!TailMasks
SessionNamed == T!SessionNamed
TitleShows == T!TitleShows
SessionNamedAtOnce == T!SessionNamedAtOnce
EndRestores == T!EndRestores
TailRestores == T!TailRestores
MaskEnds == T!MaskEnds
BeforeIsOwn == T!BeforeIsOwn
BeforeIsLatest == T!BeforeIsLatest

=============================================================================
