------------------------------- MODULE SshJob -------------------------------
\* A nexus_ssh run as a job on a fleet machine (drivers/rpc/nexus_rpc/broker_tools.py: JOB_SCRIPT, job_call,
\* job_command, job_reply; docs/security.md). The command runs detached from the ssh connection that started it, its
\* output and then its exit code written into ~/.nexus-jobs/<job>/ on the machine. A call (a run, or a wait on the job
\* id the run returned) waits on that directory for up to its seconds and tells the AI what it found: the exit code
\* (and the job is then collected), or that it still runs, or that there is no such job. A call can also end before
\* the machine answers (the harness's own deadline, a dropped connection, the driver stopping): that ends the call,
\* never the job. A job collected more than a day before is removed when the next job starts there.
\*
\* Johnny, 2026-12-01: "Comfort is trusting the next minute. I do not, when the minute is a build." Before this model
\* the command was the ssh call itself, so the call's end ended it (WSshJobAttached): a multi-minute build came back
\* "The call did not finish." with the remote make gone and its link half done. EndsOnlyByItself rejects that. A
\* cleaner that removed a job by its exit's age, collected or not, would lose an exit code no call had brought home
\* (WSshJobPruneExited); ExitNeverLost rejects that.
\*
\* One call at a time on a job: the AI's calls are each answered on their own (project_tools.answer_each), and two
\* calls on one job only read its directory, so their order is all that matters.
\*
\* A job's out file is bounded (re-23a887a4, 2026-12-18: three jobs on vision that tailed every ~/.nexus-jobs/*/out,
\* their own among them, fed their output into itself until 695G, 712G and 980G filled the 3.6T disk). The command
\* writes into a pipe; a capper copies it into the out file until it holds Cap, marks the job capped and reads the
\* rest away, so the command goes on and the disk does not fill (OutBounded; WSshJobUncapped). The exit is written
\* when the command ends, not when the pipe closes: a daemon it left holding the pipe (piped) keeps no exit from
\* home (ExitComesHome takes no fairness on Drain), and a wait that finds the exit tells whether the cap was reached.
\*
\* Bound to the code by drivers/rpc/ssh_job_walk.py (SshJobTrace.tla), which runs the real script under /bin/sh.
EXTENDS Naturals, FiniteSets

CONSTANTS Jobs, Codes, MaxSteps, Cap

VARIABLES
    job,       \* each job's directory on the machine: "none" (never made), "running", "exited" (its exit file
               \* written), "collected" (an exit was reported), "gone" (removed by a later run)
    code,      \* each job's exit code, once it exited
    endedBy,   \* ghost: what ended each job: "" (nothing yet), "command" (itself), "call" (a call's end)
    aged,      \* each job's collected mark is more than a day old (the walk plays the clock)
    told,      \* what the AI was last told of each job: "nothing", "running", "exit", "unknown"
    toldCode,  \* the exit code it was told
    reported,  \* ghost: an exit code of the job was told to the AI
    out,       \* the bytes in each job's out file
    capped,    \* each job's out file reached Cap: what it writes past it is dropped (its out.capped mark)
    piped,     \* the pipe from each job's command to its capper is open (its command, or a daemon it left, holds it)
    toldCapped, \* the AI was told the job's out file reached its cap
    steps

vars == <<job, code, endedBy, aged, told, toldCode, reported, out, capped, piped, toldCapped, steps>>

NoCode == 0

Init ==
    /\ job = [j \in Jobs |-> "none"] /\ code = [j \in Jobs |-> NoCode] /\ endedBy = [j \in Jobs |-> ""]
    /\ aged = [j \in Jobs |-> FALSE] /\ told = [j \in Jobs |-> "nothing"] /\ toldCode = [j \in Jobs |-> NoCode]
    /\ reported = [j \in Jobs |-> FALSE] /\ out = [j \in Jobs |-> 0] /\ capped = [j \in Jobs |-> FALSE]
    /\ piped = [j \in Jobs |-> FALSE] /\ toldCapped = [j \in Jobs |-> FALSE] /\ steps = 0

Tick == steps < MaxSteps /\ steps' = steps + 1

\* A run: the job's directory is made and the command started, detached; the call answers that it runs (the walk's
\* runs wait 0 seconds; a run that waits longer is this step and then a Wait). Every job collected more than a day
\* before is removed first.
Start(j) ==
    /\ Tick /\ job[j] = "none"
    /\ job' = [i \in Jobs |-> IF i = j THEN "running"
                              ELSE IF job[i] = "collected" /\ aged[i] THEN "gone" ELSE job[i]]
    /\ told' = [told EXCEPT ![j] = "running"] /\ piped' = [piped EXCEPT ![j] = TRUE]
    /\ UNCHANGED <<code, endedBy, aged, toldCode, reported, out, capped, toldCapped>>

\* The command (or a daemon it left holding the pipe) writes a byte: into the out file below Cap, the file then marked
\* capped if it holds Cap; read away and dropped once capped.
Write(j) ==
    /\ Tick /\ piped[j]
    /\ IF capped[j] THEN UNCHANGED <<out, capped>>
       ELSE out' = [out EXCEPT ![j] = out[j] + 1] /\ capped' = [capped EXCEPT ![j] = out[j] + 1 >= Cap]
    /\ UNCHANGED <<job, code, endedBy, aged, told, toldCode, reported, piped, toldCapped>>

\* The pipe closes after the command ended: nothing more holds it.
Drain(j) ==
    /\ Tick /\ piped[j] /\ job[j] # "running"
    /\ piped' = [piped EXCEPT ![j] = FALSE]
    /\ UNCHANGED <<job, code, endedBy, aged, told, toldCode, reported, out, capped, toldCapped>>

\* The command ends by itself with its exit code.
Finish(j, c) ==
    /\ Tick /\ job[j] = "running"
    /\ job' = [job EXCEPT ![j] = "exited"] /\ code' = [code EXCEPT ![j] = c]
    /\ endedBy' = [endedBy EXCEPT ![j] = "command"]
    /\ UNCHANGED <<aged, told, toldCode, reported, out, capped, piped, toldCapped>>

\* A wait on a job id the AI was given answers what the directory holds when it looks. It takes no step of the bound:
\* the AI may wait on a job as often as it likes, and ExitComesHome needs it to.
Wait(j) ==
    /\ told[j] # "nothing"
    /\ CASE job[j] = "running" ->
                /\ told' = [told EXCEPT ![j] = "running"] /\ toldCapped' = [toldCapped EXCEPT ![j] = capped[j]]
                /\ UNCHANGED <<job, aged, toldCode, reported>>
         [] job[j] \in {"exited", "collected"} ->
                /\ job' = [job EXCEPT ![j] = "collected"] /\ aged' = [aged EXCEPT ![j] = FALSE]
                /\ told' = [told EXCEPT ![j] = "exit"] /\ toldCode' = [toldCode EXCEPT ![j] = code[j]]
                /\ reported' = [reported EXCEPT ![j] = TRUE] /\ toldCapped' = [toldCapped EXCEPT ![j] = capped[j]]
         [] OTHER ->
                told' = [told EXCEPT ![j] = "unknown"] /\ UNCHANGED <<job, aged, toldCode, reported, toldCapped>>
    /\ UNCHANGED <<code, endedBy, out, capped, piped, steps>>

\* A wait call that ends before the machine answers: the harness gave up, the connection dropped. The job goes on.
GiveUp(j) ==
    /\ Tick /\ job[j] = "running" /\ told[j] # "nothing"
    /\ UNCHANGED <<job, code, endedBy, aged, told, toldCode, reported, out, capped, piped, toldCapped>>

\* A day passes over an ended job's directory.
Age(j) ==
    /\ Tick /\ job[j] \in {"exited", "collected"} /\ ~aged[j]
    /\ aged' = [aged EXCEPT ![j] = TRUE]
    /\ UNCHANGED <<job, code, endedBy, told, toldCode, reported, out, capped, piped, toldCapped>>

Next == \E j \in Jobs : Start(j) \/ (\E c \in Codes : Finish(j, c)) \/ Wait(j) \/ GiveUp(j) \/ Age(j)
                        \/ Write(j) \/ Drain(j)

\* The AI keeps waiting on a job it was told runs.
Spec == Init /\ [][Next]_vars /\ \A j \in Jobs : WF_vars(Wait(j))

\* The spec's safety part, which a finite trace can meet (SshJobTrace.tla).
SafeSpec == Init /\ [][Next]_vars

TypeOK ==
    /\ job \in [Jobs -> {"none", "running", "exited", "collected", "gone"}] /\ code \in [Jobs -> Codes \cup {NoCode}]
    /\ endedBy \in [Jobs -> {"", "command", "call"}] /\ aged \in [Jobs -> BOOLEAN]
    /\ told \in [Jobs -> {"nothing", "running", "exit", "unknown"}] /\ toldCode \in [Jobs -> Codes \cup {NoCode}]
    /\ reported \in [Jobs -> BOOLEAN] /\ out \in [Jobs -> Nat] /\ capped \in [Jobs -> BOOLEAN]
    /\ piped \in [Jobs -> BOOLEAN] /\ toldCapped \in [Jobs -> BOOLEAN] /\ steps \in 0..MaxSteps

\* No job's out file grows past its cap, however much it writes.
OutBounded == \A j \in Jobs : out[j] <= Cap

\* The cap is said only when the out file reached it, and the mark is set exactly when it did.
CappedTruthful == \A j \in Jobs : (toldCapped[j] => capped[j]) /\ (capped[j] <=> out[j] >= Cap)

\* No call's end ever ends a job: only its own command does.
EndsOnlyByItself == \A j \in Jobs : endedBy[j] # "call"

\* An exit code told is the command's own.
ExitTruthful == \A j \in Jobs : told[j] = "exit" => toldCode[j] = code[j] /\ endedBy[j] = "command"

\* "Running" is said only of a job its command has not ended.
RunningTruthful == \A j \in Jobs : told[j] = "running" /\ endedBy[j] = "" => job[j] = "running"

\* A job's directory goes only after its exit code was told to the AI.
ExitNeverLost == \A j \in Jobs : job[j] = "gone" => reported[j]

\* An exit comes home: once a job the AI waits on has ended, the AI is told its exit code.
ExitComesHome == \A j \in Jobs : (job[j] = "exited" /\ told[j] # "nothing") ~> reported[j]

\* Reversed witness: the call was the command (the code before this model), so a call given up ended it.
GiveUpKills(j) ==
    /\ Tick /\ job[j] = "running" /\ told[j] # "nothing"
    /\ job' = [job EXCEPT ![j] = "exited"] /\ code' = [code EXCEPT ![j] = CHOOSE c \in Codes : TRUE]
    /\ endedBy' = [endedBy EXCEPT ![j] = "call"]
    /\ UNCHANGED <<aged, told, toldCode, reported, out, capped, piped, toldCapped>>
AttachedSpec == Init /\ [][Next \/ \E j \in Jobs : GiveUpKills(j)]_vars

\* Reversed witness: a run that removes every job whose exit is more than a day old, collected or not.
StartPruneExited(j) ==
    /\ Tick /\ job[j] = "none"
    /\ job' = [i \in Jobs |-> IF i = j THEN "running"
                              ELSE IF job[i] \in {"exited", "collected"} /\ aged[i] THEN "gone" ELSE job[i]]
    /\ told' = [told EXCEPT ![j] = "running"] /\ piped' = [piped EXCEPT ![j] = TRUE]
    /\ UNCHANGED <<code, endedBy, aged, toldCode, reported, out, capped, toldCapped>>
PruneExitedSpec == Init /\ [][\E j \in Jobs : StartPruneExited(j) \/ (\E c \in Codes : Finish(j, c)) \/ Wait(j)
                                              \/ GiveUp(j) \/ Age(j) \/ Write(j) \/ Drain(j)]_vars

\* Reversed witness: the out file the command wrote straight into (the code before re-23a887a4), so a job that reads
\* its own output, or just writes much, grows it past any bound.
WriteUncapped(j) ==
    /\ Tick /\ piped[j]
    /\ out' = [out EXCEPT ![j] = out[j] + 1]
    /\ UNCHANGED <<job, code, endedBy, aged, told, toldCode, reported, capped, piped, toldCapped>>
UncappedSpec == Init /\ [][\E j \in Jobs : Start(j) \/ (\E c \in Codes : Finish(j, c)) \/ Wait(j) \/ GiveUp(j)
                                           \/ Age(j) \/ WriteUncapped(j) \/ Drain(j)]_vars
=============================================================================
