------------------------- MODULE WCJReadPast -------------------------
\* Reversed witness: a reader that reads the whole journal, past the committed length. An entry appended by a write
\* not yet committed, or left by one that crashed (torn or whole), shows as history. HistoryExact's reader must not.
EXTENDS ConfigJournal

ReadAll == HistoryExactBy(inline \o journal)
=============================================================================
