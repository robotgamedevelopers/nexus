# v1 parity fixtures: credits book (rows 14, 26, 32, 33)

Banked from Aurora's F0.4 audit fixtures (2026-12-15), v1 rows 14 (v1.0.38 #1116), 26 (v1.0.43
#1123), 32 and 33 (v1.0.44 #1126). v1 source: R247/R257/R261/R263. v2 home: app/drivers/sessions.cpp
(mark_turn_answered, clear_account_credits, apply_credits_book_if_idle), app/sync SessionCursorEngine.

Verdicts at a631c2152 are from the F0.4 source audits: rows 14/26/32/33 stand VERIFIED in v2 code
(sync_test SessionCursor steps; sessions.cpp paths), so most cases are PASS-today expectations for a
future executable harness; the negative arms are the regression value. Format follows Rowan's
row-47 fixture packs: cases.tsv with id, row, verdict_today; one .case file per case
(setup / stimulus / expected). Synthetic accounts and sessions only.
