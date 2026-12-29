------------------------- MODULE AppTerminalHistory -------------------------
(* The lines that left a terminal's screen, in four places that must hold the same ones, with the arithmetic of the code
   at a small capacity (Cap for the code's kMaxTerminalHistory):

     srv    the server's emulator: its lines, each with a revision no other line has, and the number of the first. Lines
            come at the end; the oldest go past Cap, which raises the first's number; a taller screen takes some back
            from the end, whose numbers are then given again; a clear or a rewrap drops all, and the first's number
            goes past them all.
     kept   the server's painted copy (terminal_history.cpp KeptLines::follow): drops what is below the new first, then
            drops from the end while the lengths or the revisions differ, then takes what is new.
     win    the window's copy (terminal_link.cpp): told the first's number, the number up to which it has the same lines
            (terminal_view.cpp common_history, compared from the end down) and the lines after that.
     emu    the window's emulator, whose scrollback takes lines only at its end and drops its oldest past Cap: painted
            by what came, or afresh (terminal_view.cpp paint_terminal). It numbers nothing.

   A line is its revision. The alternate screen: while the window's emulator shows it, it takes no lines, so a history that
   changed meanwhile is painted afresh. Lines that come with the change to it are written before it.

   Bug names a reversed witness's fault: "no_revision" follows by length alone, "from_the_first" takes for common all that
   both number, "no_clear" paints a cleared history by what came, "alt_blind" paints by what came whatever screen shows. *)
EXTENDS Integers, Sequences

CONSTANTS Cap, MaxLine, MaxTake, Bug

VARIABLES srv, kept, win, emu, painted, alt, emuAlt, next

vars == <<srv, kept, win, emu, painted, alt, emuAlt, next>>

None == [first |-> 0, lines |-> <<>>]
End(h) == h.first + Len(h.lines)
At(h, n) == h.lines[n - h.first + 1]            \* the line numbered n
Max(a, b) == IF a > b THEN a ELSE b
Min(a, b) == IF a < b THEN a ELSE b
From(q, i) == SubSeq(q, i, Len(q))
Last(q, n) == From(q, Max(1, Len(q) - n + 1))   \* the last n of q

Init ==
    /\ srv = None /\ kept = None /\ win = None /\ painted = None
    /\ emu = <<>> /\ alt = FALSE /\ emuAlt = FALSE
    /\ next = 1

\* ---- The server's emulator ----

\* n lines leave the screen.
Scroll(n) ==
    /\ ~alt /\ next + n <= MaxLine + 1
    /\ next' = next + n
    /\ LET all == srv.lines \o [i \in 1..n |-> next + i - 1]
           over == Max(0, Len(all) - Cap) IN
       srv' = [first |-> srv.first + over, lines |-> From(all, over + 1)]
    /\ UNCHANGED <<kept, win, emu, painted, alt, emuAlt>>

\* A taller screen takes n back.
Take(n) ==
    /\ n <= Len(srv.lines)
    /\ srv' = [srv EXCEPT !.lines = SubSeq(@, 1, Len(@) - n)]
    /\ UNCHANGED <<kept, win, emu, painted, alt, emuAlt, next>>

\* A clear, or a rewrap, which then gives n lines anew.
Clear(n) ==
    /\ (srv.lines # <<>> \/ n > 0) /\ n <= Cap /\ next + n <= MaxLine + 1
    /\ next' = next + n
    /\ srv' = [first |-> End(srv), lines |-> [i \in 1..n |-> next + i - 1]]
    /\ UNCHANGED <<kept, win, emu, painted, alt, emuAlt>>

Switch == alt' = ~alt /\ UNCHANGED <<srv, kept, win, emu, painted, emuAlt, next>>

\* ---- The server's copy ----

RECURSIVE PopTo(_, _)
PopTo(k, now) ==    \* k the kept lines, now the emulator's
    IF k = <<>> THEN k
    ELSE IF Len(k) > Len(now) \/ (Bug # "no_revision" /\ k[Len(k)] # now[Len(k)]) THEN PopTo(SubSeq(k, 1, Len(k) - 1), now)
    ELSE k

Followed(k, s) ==
    LET gone == IF s.first # k.first THEN IF s.first > k.first THEN s.first - k.first ELSE Len(k.lines) ELSE 0
        rest == From(k.lines, Min(gone, Len(k.lines)) + 1)
        same == PopTo(rest, s.lines) IN
    [first |-> s.first, lines |-> same \o From(s.lines, Len(same) + 1)]

Follow ==
    /\ kept' = Followed(kept, srv) /\ kept' # kept
    /\ UNCHANGED <<srv, win, emu, painted, alt, emuAlt, next>>

\* ---- The link: what the window makes of what is sent ----

RECURSIVE WalkBack(_, _, _, _)
WalkBack(a, b, first, end) ==
    IF end > first /\ At(a, end - 1) # At(b, end - 1) THEN WalkBack(a, b, first, end - 1) ELSE end

Common(a, b) ==
    LET first == Max(a.first, b.first)
        end == Min(End(a), End(b)) IN
    IF Bug = "from_the_first" THEN Max(first, end) ELSE Max(first, WalkBack(a, b, first, end))

Sent(had, now) ==
    LET common == Common(had, now)
        \* The window's bounds on what it is told (terminal_link.cpp take_state).
        good == common >= now.first /\ (common > now.first => had.first <= now.first /\ common <= End(had)) IN
    IF ~good THEN [first |-> -1, lines |-> <<>>]
    ELSE [first |-> now.first,
          lines |-> SubSeq(had.lines, now.first - had.first + 1, common - had.first)
                    \o From(now.lines, common - now.first + 1)]

Send ==
    /\ win' = Sent(win, kept) /\ win' # win
    /\ UNCHANGED <<srv, kept, emu, painted, alt, emuAlt, next>>

\* ---- The paint ----

Afresh(held, now) ==
    \/ Common(held, now) # End(held)
    \/ held.first < now.first /\ Len(now.lines) < Cap /\ Bug # "no_clear"
    \/ emuAlt /\ End(now) # End(held) /\ Bug # "alt_blind"

Paint ==
    /\ painted # win \/ emuAlt # alt
    /\ emu' = IF Afresh(painted, win) THEN win.lines
              ELSE IF emuAlt THEN emu
              ELSE Last(emu \o From(win.lines, End(painted) - win.first + 1), Cap)
    /\ painted' = win
    /\ emuAlt' = alt
    /\ UNCHANGED <<srv, kept, win, alt, next>>

Next ==
    \/ \E n \in 1..MaxTake : Scroll(n) \/ Take(n)
    \/ \E n \in 0..MaxTake : Clear(n)
    \/ Switch \/ Follow \/ Send \/ Paint

Spec == Init /\ [][Next]_vars

\* ---- Properties ----

TypeOK ==
    /\ Len(srv.lines) <= Cap /\ Len(kept.lines) <= Cap /\ Len(win.lines) <= Cap /\ Len(emu) <= Cap
    /\ next \in 1..(MaxLine + 1)
\* Following gives exactly the emulator's lines and numbers.
FollowIsExact == Followed(kept, srv) = srv
\* What the window makes of what it is sent is exactly what the server has.
SendIsExact == Sent(win, kept) = kept
\* The emulator keeps exactly the lines it was painted from.
PaintIsExact == emu = painted.lines
=============================================================================
