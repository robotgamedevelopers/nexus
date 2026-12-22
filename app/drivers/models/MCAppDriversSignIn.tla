------------------------- MODULE MCAppDriversSignIn -------------------------
(* The model-check instance: two sessions of two AIs on one account (the account-wide hold). That another account
   is untouched is checked by the trace (three sessions, two accounts) and by sign_in_test.cpp. *)
EXTENDS AppDriversSignIn, TLC
MCAccountOf == ("s1" :> "a") @@ ("s2" :> "a")
=============================================================================
