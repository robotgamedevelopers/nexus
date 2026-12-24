------------------------------ MODULE VaultCard ------------------------------
\* The vault's pages on the window's card (/secrets; app/engine/window_secrets.h WindowSecrets::Vault, and what
\* app/engine/window_secret_card.cpp show_secret_ask makes the shell show), beside an AI's ask, which waits for them.
\*
\* The person's presses take effect at once: a page opens, its value is sent, its card is put away. A beat (the window's
\* tick, with the server's before it) settles the rest: an answer that came, a card that was put away, a tab that is no
\* longer in front, the lock. The value typed is the secret dialog's; the one shown, the page's.
EXTENDS Naturals, Sequences

CONSTANT Bug        \* "none", or the fault a witness plants

VARIABLES page,         \* the page: none, waiting, saving, names, read, write, message
          want,         \* what it was opened for: names, show, missing (no such entry), set, taken (a login's name)
          card,         \* the shell's card is one of the pages that take no typing
          dialog,       \* the shell's dialog is open, and whose: none, page, ask
          held,         \* the dialog takes no typing
          due,          \* the page's dialog opens with the beat: an ask's was put away and not heard of yet
          ask,          \* an AI's ask is open on the server
          away,         \* the ask's card was put away, and the server has not heard
          tab, locked,  \* the AI's tab is in front; the window is locked
          op
vars == <<page, want, card, dialog, held, due, ask, away, tab, locked, op>>

Typed == {"write", "saving"}
Cards == {"waiting", "names", "read", "message"}
Wants == {"names", "show", "missing", "set", "taken"}

TypeOK ==
    /\ page \in {"none"} \cup Typed \cup Cards /\ want \in Wants \cup {"none"}
    /\ card \in BOOLEAN /\ dialog \in {"none", "page", "ask"} /\ held \in BOOLEAN
    /\ due \in BOOLEAN /\ ask \in BOOLEAN /\ away \in BOOLEAN /\ tab \in BOOLEAN /\ locked \in BOOLEAN

Init ==
    /\ page = "none" /\ want = "none" /\ card = FALSE /\ dialog = "none" /\ held = FALSE /\ due = FALSE
    /\ ask = FALSE /\ away = FALSE /\ tab = TRUE /\ locked = FALSE /\ op = "beat"

\* A command, typed in the prompt: no card is in its way.
Open(w) ==
    /\ tab /\ ~locked /\ ~card /\ dialog = "none"
    /\ op' = "open_" \o w /\ want' = w
    /\ page' = (IF w \in {"set", "taken"} THEN "write" ELSE "waiting")
    /\ card' = (page' \in Cards)
    /\ due' = (page' = "write" /\ away)
    /\ dialog' = (IF page' = "write" /\ ~due' THEN "page" ELSE "none")
    /\ held' = FALSE
    /\ UNCHANGED <<ask, away, tab, locked>>

\* Return on the page that asks for a value.
Save ==
    /\ page = "write" /\ dialog = "page"
    /\ page' = "saving" /\ held' = (Bug # "not_held") /\ op' = "save"
    /\ UNCHANGED <<due, want, card, dialog, ask, away, tab, locked>>

\* Escape, or a press outside. A page that takes no typing is gone at once; a dialog's owner hears with the beat.
Dismiss ==
    /\ op' = "dismiss" /\ (card \/ dialog # "none") /\ ~locked
    /\ card' = FALSE /\ dialog' = "none" /\ held' = FALSE
    /\ page' = (IF card THEN "none" ELSE page) /\ want' = (IF card THEN "none" ELSE want)
    /\ away' = (away \/ dialog = "ask")
    /\ UNCHANGED <<due, ask, tab, locked>>

AskComes == ~ask /\ ask' = TRUE /\ op' = "ask" /\ UNCHANGED <<page, want, card, dialog, held, due, away, tab, locked>>
SetTab(t) == tab # t /\ tab' = t /\ op' = (IF t THEN "tab" ELSE "tab_away") /\ UNCHANGED <<page, want, card, dialog, held, due, ask, away, locked>>
SetLock(l) == locked # l /\ locked' = l /\ op' = (IF l THEN "lock" ELSE "unlock") /\ UNCHANGED <<page, want, card, dialog, held, due, ask, away, tab>>

Answered(p) ==
    CASE p = "waiting" -> IF want = "names" THEN "names" ELSE IF want = "show" THEN "read" ELSE "message"
      [] p = "saving"  -> IF want = "set" THEN "none" ELSE "write"
      [] OTHER         -> p
Closed == locked \/ ~tab \/ (page \in Cards /\ ~card /\ Bug # "unseen") \/ (page \in Typed /\ dialog # "page" /\ ~due /\ Bug # "unseen")
Beat ==
    /\ page' = (IF Closed THEN "none" ELSE Answered(page))
    /\ want' = (IF page' = "none" THEN "none" ELSE want)
    /\ card' = (IF Bug = "unseen" THEN card /\ page' \in Cards ELSE page' \in Cards)
    /\ ask' = (ask /\ ~(away /\ ~locked))
    \* Locked meanwhile, the server never hears of it, and the ask is shown again.
    /\ away' = FALSE
    /\ dialog' = (IF locked THEN "none"
                  ELSE IF page' \in Typed THEN (IF Bug = "unseen" THEN dialog ELSE "page")
                  ELSE IF page' # "none" /\ Bug # "over" THEN "none"
                  ELSE IF ask' THEN "ask" ELSE "none")
    /\ held' = (page' = "saving")
    /\ due' = FALSE
    /\ op' = "beat"
    /\ UNCHANGED <<tab, locked>>

Next ==
    \/ \E w \in Wants : page = "none" /\ Open(w)
    \/ Save \/ Dismiss \/ AskComes \/ Beat
    \/ \E b \in BOOLEAN : SetTab(b) \/ SetLock(b)
Spec == Init /\ [][Next]_vars

\* After a beat a page that is open is seen, and an ask is held back only by one, or by the lock.
NeverUnseen == op = "beat" => /\ (page \in Cards <=> card) /\ (page \in Typed <=> dialog = "page")
AskWaitsOnlyForAPage == (op = "beat" /\ ask /\ page = "none" /\ ~locked) => dialog = "ask"
\* One card at a time.
OneCard == ~(card /\ dialog # "none")
\* What is on its way is what is kept.
SavingIsHeld == (page = "saving" /\ dialog = "page") => held
\* A locked window, or another tab, has no page.
GoneWithItsTab == (op = "beat" /\ (locked \/ ~tab)) => page = "none"
=============================================================================
