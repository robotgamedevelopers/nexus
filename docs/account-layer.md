# The account layer: a map of its state machines

For a reader who must change sign-in, a stored login, its renewal, account switching or sign-out without having
written them. Each machine below names the code that owns it, its model, what binds the two, its tests, and what is
not modelled or not bound. The two tables at the end cross the same facts by event and by harness. The rules
themselves are in [accounts.md](accounts.md) and [secrets.md](secrets.md); this page is where they live in the code.

How to read the tier of a check:

- A TLC test (`tlc_*`) runs on every pull request when a `pr` row of `.github/model-shards.txt` selects it, and in the
  nightly alone when its `tlc_test` carries `NIGHTLY` (label `model_nightly`) or only a `nightly` row selects it.
- The model jobs build with `-DNEXUS_WINDOW=OFF -DNEXUS_WINDOW_LOGIC=OFF` in the [model workflow](../.github/workflows/models.yml), so a walk
  that drives `FrameHost` runs only in the [nightly workflow’s macOS `model-window` job](../.github/workflows/nightly.yml).
- Any other test: a unit test runs per pull request, a functional or e2e test in the nightly, unless a row of
  `tests/tiers.txt` moves it. `drivers/rpc` Python tests run per pull request (`.github/python-tests.py --tier pr`,
  [CI workflow](../.github/workflows/ci.yml)), except those listed in `.github/python-mac-tests.txt` (macOS, per pull request),
  `.github/python-vendor-tests.txt` (nightly) and `.github/python-no-runner-tests.txt` (no CI job runs them).

## The machines

### 1. A sign-in flow on the server (every provider)

| | |
|---|---|
| Code | `src/sync/signin.h` `SignInDesk` (:185), the window's `SignInOpener` (:298) and `CallbackGate` (:397); `src/sync/hub.cpp` `Hub::signInAction` (:2172), `needSignIn` (:1830), `signInPrinted` (:1895), `signInEnrolled` (:1943), `signInEnrolledAs` (:2012), `signInExited` (:2051), `signInWindowGone` (:2078), `expireSignIns` (:2082); `src/server/signin_runner.cpp` `SignInRunner::start` (:331), `sweep` (:220); `src/signin_gate.h` |
| How each harness signs in | Claude with an `email`: the browser, `nexus-claude-auth enroll` running `claude auth login --claudeai` in a fresh stage (`src/server/server.cpp:1082`, `src/server/nexus-claude-auth` `verified_login` :306). Claude with no `email`: the browser, `claude setup-token` under a pty (`signin_runner.cpp:342-349`), or a paste when only older windows are linked (docs/secrets.md "Versions"). Codex, Grok, Muse: the helper's local page (`drivers/rpc/nexus_rpc/enroll.py` `Portal`, `Handler`). Antigravity: Google's page and a code pasted in the window (machine 2) |
| Model | `models/SignIn.tla` |
| Invariants | `OneFlowPerAccount`, `OneProcessPerAccount`, `ProcessHasItsFlow`, `OneCallbackPerFlow`, `CallbackOnlyMatching`, `GateForwardsOnlyMatching`, `TokenNeverDropped`, `HeldOnlyCaptured`, `EveryPrintTaken`, `GateForEveryPage`, `SignedInHasLogin`, `NoAskWhenSignedIn`, `NoTokenInLog`, `NoTokenToWindows`, `ProcessOnlyFromNeeded`, `EndedStaysEnded`; liveness `RunningEnds`, `HeldIsWritten`, `ProcessEnds` (`models/MCSignInOne.cfg`) |
| Reversed witnesses | `WSignInGateTaken`, `WSignInLateDropped`, `WSignInClaimStarts`, `WSignInStrayForwards`, `WSignInReplayAny`, `WSignInNoMatchCheck`, `WSignInDropToken`, `WSignInAskKept`, `WSignInTokenInLog`, `WSignInNoTimeout`, `WSignInNeedTwice`, `WSignInExpiredKeeps` (each rejected, `tests/model/CMakeLists.txt:942-959`); `WSignInStrayHostile` is meant to pass (nightly) |
| Trace check | `tlc_signin_trace_seed_{1,2,3,4,22}` and faulty `claim`, `callback`, `stray`, `stray_replay` rejected (`tests/sync/CMakeLists.txt:361-375`, walk `tests/sync/signin_walk.cpp`): per PR (`signin-trace-1`, `signin-trace-2`). Specs: `tlc_signin_spec_one` per PR; `_two`, `_gate`, `_two_live`, `_restart_loss`, `_restart_loss_live` nightly |
| Tests | `signin_unit_{urls,desk,opener,gate,scanner,codecs,hub,hub_switch,hub_late,hub_check_login,hub_older,leak,leak_scan,paste}` (per PR); `signin_functional_*` (18 cases, `tests/server/CMakeLists.txt:218`, nightly) over a fake `claude`; `link_e2e_signin` (per PR), `link_e2e_signin_leaky`, `link_e2e_private_signin` (Codex), `link_e2e_verified_claude` (nightly). PR #534 adds `link_e2e_private_signin_{muse,grok}` and `link_e2e_pasted_signin_antigravity` over `tests/link/fake_vendor.cpp` (Grok and Antigravity on macOS only) |
| Not modelled or not bound | The walk drives two Claude accounts on the setup-token path; the verified helper's `enroll` and the RPC helpers' processes are not in it. The pty, the helper socket, the URL host list, the scanners and the crash sweep are tested, not modelled (`models/README.md:628`). `SignIn.tla` has no section for the verified-Claude identity check |

### 2. A sign-in by a pasted code (Antigravity)

| | |
|---|---|
| Code | `SignInDesk::code` (`src/sync/signin.h`), `Hub::signInAction` case `SignInCode` (`src/sync/hub.cpp`), `Hub::signInRefusal` (:2288); `SignInRunner::code` (`signin_runner.cpp:594`); `enroll.py` `run_paste`, `Login.input` |
| Model | `models/SignInPaste.tla` |
| Invariants | `OneFlow`, `ProcessHasItsFlow`, `OneCodePerFlow`, `CodeOnlyFromHolder`, `CodeOnlyWhenAsked`, `NoCodeInLog`, `NoCodeToWindows`, `AskOnlyToHolder`, `EndedStaysEnded`; liveness `RunningEnds` |
| Reversed witnesses | `WSignInPasteAnyWindow`, `WSignInPasteTwice`, `WSignInPasteUnasked` rejected; `WSignInPasteLocalOnly` must pass while `MCSignInPasteRemote.cfg` must violate `NeverSignedIn` (a remote window can sign in) |
| Trace check | `tlc_signin_paste_trace_seed_{1,2,4}`, faulty `code` rejected (`tests/sync/CMakeLists.txt:381-385`, walk `tests/sync/signin_paste_walk.cpp`): per PR (`signin-rest`). Specs `tlc_signin_paste_spec`, `_restart`: nightly |
| Tests | `signin_unit_paste`; `drivers/rpc/test_enroll.py` `PastedCodeFlow` |
| Not modelled or not bound | The `agy` terminal and the code's write to it (`enroll.py` `Login.input`) are outside the walk, which drives the desk only |

### 3. An enrollment on the account's disk (Codex, Grok, Muse, Antigravity)

| | |
|---|---|
| Code | `drivers/rpc/nexus_rpc/enroll.py`: `enrollment_lock` (:88), `_publish` (:115, the journal record `PENDING`), `recover` (:245), `sweep_stages` (:316), `prepare` (:338), `Login.commit` (:478), `main` (:851); `drivers/rpc/nexus_rpc/account_runtime.py` `store_receipt`, `remove_receipt_if_current`; each harness's `grant_stamp` and `staged_login` |
| Model | `models/EnrollJournal.tla` |
| Invariants | `NoStageLeak`, `PendingResolved`, `ReceiptTruthful`, `NeverOverwriteNewer` |
| Reversed witnesses | `WEnrollNoSweep` (`NoStageLeak`), `WEnrollKeepPending` (`PendingResolved`), `WEnrollUnchecked` (`NeverOverwriteNewer`) |
| Trace check | `tlc_enroll_journal_trace_seed_{1,2,3}`, faulty `no_sweep` and `keep_pending` rejected (`tests/driver/CMakeLists.txt:302-313`, walk `drivers/rpc/enroll_walk.py`): per PR (`account-models`) |
| Tests | `drivers/rpc/test_enroll.py` (`test_cancel_unwinds_staging_without_enrolling` :320, `test_a_killed_helpers_stage_is_swept_by_the_next` :365, `EnrollmentRecovery` :583); `test_codex_account.py`, `test_muse_account.py`, `test_antigravity_account.py`, `test_grok_account.py` |
| Not modelled or not bound | The walk drives Codex only (`enroll_walk.py:1-4`, `BINARY = "/nonexistent/codex"`). The model has no `checking` (Muse) or `saving` (Antigravity) phase of `Pending` (`enroll.py:144-185`). Grok has no `staged_login`, so its vendor writes straight into the account's home (`enroll.py:867-871`), which the model's "never into the account's login" (`EnrollJournal.tla:8-9`) does not describe |

### 4. Cancelling an enrollment

| | |
|---|---|
| Code | `SignInDesk::cancel` (`src/sync/signin.h:213`), `Hub::signInAction` case `SignInCancel` |
| Model | `models/EnrollmentCancel.tla`: one step over a table of inputs, not a machine with history |
| Invariants | `OnlyOwnedPending`, `AcceptedCallbackKept`, `NoForeignEffect` |
| Reversed witnesses | none; faulty traces `id`, `owner`, `drain` stand in (`tests/model/CMakeLists.txt:1086-1089`) |
| Trace check | `tlc_enrollment_cancel_trace` (`tests/model/enrollment_cancel_trace.cpp`, every provider, phase and ownership): per PR (`window` shard) |
| Tests | `signin_functional_gate_cancel`, `signin_functional_declined` (nightly) |

### 5. The verified Claude login and its renewal

| | |
|---|---|
| Code | `src/server/nexus-claude-auth`: `renew` (:734), `access` (:840), `due` (:587), `keep_sign_in` (:231), `file_login` (:356), the lock `verified-claude.lock` (`locked_account` :150) and the journal `.verified-claude-renew` (:50). The server: `Server::renewLogins` (`src/server/server.cpp:1831`), the refused-token hook `checkLoginWith` (:699-712), `RenewAsked` and `renewOutcome` (`src/server/login_life.h`, `login_life.cpp:404-440`), `Drivers::accountUse` (`src/server/drivers.cpp:1040`), `Drivers::signedIn` (:1054). The Claude driver: `verifiedAccess`, `verifiedAccessWaiting` (`drivers/claude/src/verified.ts`), the token on a descriptor (`drivers/claude/src/driver.ts:870`) |
| Model | `models/Renewal.tla` |
| Invariants | `PresentedAtMostTwice`, `OneSendAfterUnknown`, `NeverAfterSuccessor`, `SavedNotOlder`, `NoTurnBroken`, `OneRenewer`, `RevokedTrue`, `HeldOnlyAfterTheWindow`; property `StoreGrows` |
| Reversed witnesses | `WRenewalDoubleUse`, `WRenewalRetryLost`, `WRenewalSendFirst`, `WRenewalThirdSend`, `WRenewalNoGuard` (`PresentedAtMostTwice`); `WRenewalUnderTurn` (`NoTurnBroken`); `WRenewalUseBeforeSave` (`SavedNotOlder`); `WRenewalAfterSave` (`NeverAfterSuccessor`); `WRenewalRefusedAgain` (`OneSendAfterUnknown`) |
| Trace check | `tlc_renewal_trace_seed_4` and `tlc_renewal_trace_faulty_resend_rejected`: per PR (`renewal`); `tlc_renewal_trace_seed_{1,2,3}`: nightly. Walk `tests/server/renewal_walk.py`, which runs the real helper's `renew`, `access` and `keep_sign_in`, and the older helper `tests/server/legacy_claude_auth.py` |
| Tests | `claude_auth_renewal` (`tests/server/claude_auth_renewal_test.py`, per PR: `test_cut_at_every_step` :424, `test_lost_reply_is_sent_once_more_and_never_a_third_time` :306, `test_the_guard_turns_an_older_helper_away` :545); `claude_auth_verified` (`claude_auth_helper_test.py`, per PR); `secrets_unit_login_life` (`RenewAsked`, `renewOutcome`, `tests/server/secrets_test.cpp:1123-1155`); `builds_test` (the server runs only its own build's helper); `drivers/claude/test/unit/verified.test.ts` |
| Not modelled or not bound | The server's side is not in the walk: `renewLogins`' one-minute pace, its pick of accounts in use and `--busy`, and `RenewAsked` (the model's `forced` is a free choice, `Renewal.tla:176`; the two-answers-in-ten-minutes rule is unit-tested only). The model's `TurnStart` needs the lock free, so the race docs/secrets.md:308 admits (a turn sent between the server reading the account idle and the helper's request) is not a state of the model. `SignIn` is one atomic step (`Renewal.tla:428`); in the code `keep_sign_in` saves, then writes the guard. `/logout`'s removal of the store and journal (`src/server/secret_files.cpp` `forgetClaude` :140) is not in the model. No e2e test runs a renewal through the real server |

### 6. The legacy Claude login (no `email`) and the one-chance store

| | |
|---|---|
| Code | the secret desk (`src/sync/secrets.h`, `Hub::askSecret` :2444), the files (`src/server/secret_files.cpp`); `LoginWatch`, `loginAsk`, `loginLive`, `loginTerm` (`src/server/login_life.h`; `login_life.cpp` :71, :334, :342, :370) |
| Model | `models/Secrets.tla` (instances `models/MCSecrets*.cfg`) |
| Invariants | among them `ReceivedNeverDropped`, `StoredOnlyDurable`, `HeldIsWritten`, `AtMostOneStored`, `OneOpenPerAccount`, `NoSecretInLog`, `NoSecretToWindows` (`models/MCSecrets.cfg`) |
| Reversed witnesses | `WSec*` (`tests/model/CMakeLists.txt:850-879`) |
| Trace check | `tlc_secrets_trace_*` (`tests/sync/CMakeLists.txt:301-337`, walk `tests/sync/secrets_walk.cpp`): per PR (`secrets-trace`) |
| Tests | `secrets_unit_*`, `secrets_unit_files_crash`, `secrets_unit_login_life` (per PR); `secrets_functional_login_files` (nightly) |
| Not modelled or not bound | The login's year and its 30, 7 and 1 day notices (`LoginWatch`) are pure and unit-tested only (docs/secrets.md "Not in the model") |

### 7. The login switch and sign-out in the hub

| | |
|---|---|
| Code | `src/sync/hub.cpp` drives the switch through `signInAction`, `switchTo`, `switchSignedIn`, `dropSwitches`, `signInEnrolled`, `signInEnrolledAs` and `signOutAction`. The server wires `signOutWith` in `src/server/server.cpp` to retire the driver and forget the login. |
| Model | `models/LoginSwitch.tla` and `models/LoginSwitchTrace.tla` |
| Invariants | `SwitchLandsSignedIn`, `WaitsWhereItIs`, `DriverOnSignedIn`, `LoginIsItsAccounts` (no liveness; `CHECK_DEADLOCK FALSE`) |
| Reversed witnesses | `WSwitchBeforeSignIn` (`SwitchLandsSignedIn`), `WSignInAsMisfiled` (`LoginIsItsAccounts`), `WLogoutKeepsDriver` (`DriverOnSignedIn`) |
| Trace check | The three `tlc_login_switch_trace_seed_*` walks compare the registry's learned addresses and the synthetic login store with the model after every step. The holder's cancel and runner exit form one decline. Learning another account's address must fail and remove the login. A helper that filed under the actual account instead triggers `SignInAs`. The `window` shard runs these and rejects `move_first`, `keep_driver` and `keep_refused` (see `tests/model/CMakeLists.txt` and `tests/model/login_switch_walk.cpp`). |
| Turn binding | Every seed switches during a turn and at idle. Hub notifications feed `Supervisor::setAccount` and `accountSwitched`. The walk observes the supervisor's retirement decision through `CloseInput`, supplies a synthetic exit and reads the replacement's account from its launch arguments. `FirstTurnUsesSelection` checks the receiving driver at every decoded send. An existing turn can finish on the previous login. Dropping the mid-turn account update must violate that invariant in `tlc_login_switch_trace_faulty_stale_turn_rejected`. |
| Tests | `signin_unit_hub_switch` (per PR); `claude_auth_verified` (`test_a_login_for_another_account_is_kept_under_that_account`); `link_e2e_account_switch`, `link_e2e_verified_claude` (nightly) |
| Not modelled or not bound | Synthetic processes answer hello and done and exit on input close. The walk supplies the responder and sign-out callbacks, so the production `Drivers` wiring, process lifetime, real login files, provider billing and busy sign-out refusals remain outside this check. The helper's `file_login` has separate tests. No faulty trace plants a misfiled login. |

### 8. Accounts, selection and rotation in the hub

| | |
|---|---|
| Code | `Hub::accountAction` (`src/sync/hub.cpp:2737`), `Hub::settle` (:1250), `applyAccounts` (:1506); `src/accounts/registry.h`; credits at a switch `Hub::setCredits` (:2903) |
| Models | `models/Accounts.tla`; `models/CreditHandoff.tla` (the switch at a usage limit); `models/OutOfCredits.tla` (credits at a switch) |
| Invariants | Accounts: `SessionLinked`, `HarnessMatches`, `ServerPicksSignedIn`, `RotateMoves`, `SetExact`, `MovedIsTold`, `ApiAlwaysLimited` and the rest of `models/MCAccounts.cfg`. CreditHandoff: `OnlyEligible`, `NeverReturn`, `PinHolds`, `WorkIntact`, `NoPrematureStop`. OutOfCredits: `BlockedOnlyByItsAccount`, `BubbleOnItsAccount` and the rest of `models/OutOfCredits.cfg` |
| Reversed witnesses | `WAcc*` (registered in `tests/accounts/CMakeLists.txt`); `WCreditBounce`, `WCreditIgnorePin`, `WCreditDuplicate`; `WCreditsSwitch`, `WCreditsBlocked` and the other `WCredits*` |
| Trace check | `tlc_accounts_trace_seed_{1..4}` and faulty `stay`, `harness`, `instance`, `limit`; `tlc_accounts_credit_trace_{auto,pin}` (per PR, `accounts-rest`); `tlc_out_of_credits_trace_*` (per PR). `tlc_accounts` (the main spec) nightly |
| Tests | `accounts_unit_*`, `supervisor_unit_credits_switch`; `ais_functional_fable_switch_account`, `ais_functional_out_of_credits` (per PR) |

### 9. A session's driver across an account change

| | |
|---|---|
| Code | `Supervisor::setAccount` (`src/server/supervisor.cpp:445`), `Supervisor::signedIn` (:582); `Drivers::retireForSignOut` (`drivers.cpp:1024`) |
| Model | `models/Supervisor.tla` (`NoSendOnOldAccount`, `AccountKeepsTurn`, `ResumesItsAccount`) |
| Reversed witnesses | `WSupAccountIgnored`, `WSupAccountCuts`, `WSupResumeOtherAccount`, `WSupSendNoCredential` (`tests/server/CMakeLists.txt:371-395`) |
| Trace check | `tlc_supervisor_trace_seed_*` and `tlc_supervisor_trace_faulty_account_rejected` (per PR, `supervisor-rest`); the specs, including `MCSupervisorSwitch.cfg` and `MCSupervisorSignIn.cfg`, nightly |
| Tests | `ais_functional_account` (nightly), `supervisor_unit_*` |

### 10. The window's account state

| | |
|---|---|
| Code | `src/frame_host.cpp`: `startLogin` (:1045), `chooseAccountFirst` (:1107), `settleLogin` (:1123, :1130), `activateSignIn` (:887), `setAccount` (:955), `pollLink` (:566), `signInRunning` (:1686); `src/login_preparation.h` `slotEnrollment`; `src/account_picker.h`; `src/account_menu.h`; `src/sync/sign_in_notices.h` |
| Models | `models/WindowLogin.tla`; `models/LoginPreparation.tla` (one step over `slotEnrollment`'s inputs); `models/AccountPicker.tla`; `models/AccountMenu.tla`; `models/SignInNotice.tla` |
| Invariants | WindowLogin: `SwitchOnTruth`, `OneSwitchInFlight`, `FlowLive`, `LostHoldsNothing`, `SelectionSettles`. LoginPreparation: `VerifiedSlot`, `RefusedSlot`. AccountPicker: `ValidPreview`, `LiveBinding`, `OnlyConfirmationSends`, `FocusOnSignIn`. AccountMenu: `OpensOnlyOnTheActiveTab`, `ChoiceOnlyByLiftOnARow` and the rest of `models/AccountMenu.cfg`. SignInNotice: `EndsOnAct`, `ProgressWhileRunning` |
| Reversed witnesses | `WLoginReopen`, `WLoginStuckCut`, `WLoginDouble`, `WLoginBlind`, `WLoginKeep`; `WPickerPreviewSends`, `WPickerStaleSession`, `WPickerOldFocus`; `WAccountMenu*` (four); `WSignInNoticeStuck`, `WSignInNoticeOrphan`. LoginPreparation has none; faulty traces `ack`, `receipt` stand in |
| Trace check | `tlc_window_login_trace_seed_{1,2,3}` (`tests/window/CMakeLists.txt:415`, walk `tests/window/window_login_walk.cpp`) and `tlc_window_account_picker_trace`: nightly, macOS only (`model-window`). `tlc_login_preparation_trace`, `tlc_account_menu_trace_seed_{1..5}`, `tlc_sign_in_notice_trace_seed_{1..4}`: per PR. `tlc_window_login_spec` and its witnesses per PR (`account-models`); `tlc_window_login_spec_full` nightly |
| Tests | `frame_host_unit` (`tests/window/test_frame_host.cpp`: `logoutUsesTheConfirmedAccountAndReturnsToSignIn` :383, `signInNoticeEndsOnTheNextKey` :510), `account_menu_unit`, `window_unit_signin` (per PR) |
| Not modelled or not bound | No per-PR job binds `FrameHost`'s account state to `WindowLogin.tla`: its only trace runs nightly on macOS. `chooseAccountFirst`'s alternation of the two address forms (`askedForAccount_`, `plainNext_`) is not in the model |

### 11. Link loss, window restart, server restart

| | |
|---|---|
| Code | `Server::tick` lets go of a gone window's flows (`hub_->signInWindowGone`, `src/server/server.cpp:1955`); `FrameHost::pollLink`; `src/client_restart.h`; `SignInRunner::sweep` at a server start |
| Models | `SignIn.tla` (a window's link ending lets go of its flows; `Restart` keeps flow ids durable); `WindowLogin.tla` (`Lost`; a restarted window is a lost link with nothing held, `WindowLogin.tla:30-31`); `SignInNotice.tla` (a lost link ends every notice); `models/Disconnected.tla`; `models/Reconnect.tla`; `models/ClientRestart.tla` (`OneWriter`, `ReclaimAfterEnd`); `EnrollJournal.tla` and `Renewal.tla` (a helper cut at any step) |
| Trace check | `tlc_signin_trace_*`, `tlc_sign_in_notice_trace_*`, `tlc_disconnected_trace_*`, `tlc_reconnect_trace_*`: per PR. `tlc_window_login_trace_*`: nightly macOS. `tlc_client_restart_trace_*` are registered only with `NEXUS_WINDOW_LOGIC` (`tests/model/CMakeLists.txt:803`), which the model jobs turn off, and the nightly's `model-window` job runs other families: the job that runs them is unknown (a nightly run's test list would settle it) |
| Tests | `signin_functional_crashed`, `link_e2e_outage`, `link_e2e_restart` (nightly); `window_functional_restart`, `client_restart_unit`, `disconnected_unit` |

## Events

Tier: PR or N (nightly). "-" means none.

| Event | Invariant | Model | Trace-bound (tier) | Test |
|---|---|---|---|---|
| A Claude sign-in completes (setup-token) | `EveryPrintTaken`, `TokenNeverDropped`, `SignedInHasLogin` | SignIn | `tlc_signin_trace_*` (PR) | `signin_functional_same_machine`, `link_e2e_signin` (PR) |
| A verified Claude sign-in completes | `LoginIsItsAccounts`; the save makes the journal a guard | LoginSwitch, Renewal (`SignIn`) | `tlc_login_switch_trace_*` (PR), `tlc_renewal_trace_seed_4` (PR) | `claude_auth_verified` (PR), `link_e2e_verified_claude` (N) |
| An RPC harness sign-in completes | `ReceiptTruthful`, `NeverOverwriteNewer` | EnrollJournal | `tlc_enroll_journal_trace_*`, Codex only (PR) | `test_enroll.py`; `link_e2e_private_signin` (N) |
| A sign-in is declined on the page | `CallbackOnlyMatching`; `AcceptedCallbackKept`; `WaitsWhereItIs` | SignIn, EnrollmentCancel, LoginSwitch | signin, enrollment_cancel, login_switch traces (PR) | `signin_functional_declined`, `_gate_cancel` (N) |
| A sign-in is abandoned (deadline, page closed, helper killed) | `RunningEnds`, `ProcessEnds`; `NoStageLeak`, `PendingResolved`; `FlowLive`; `ProgressWhileRunning` | SignIn, EnrollJournal, WindowLogin, SignInNotice | signin, enroll_journal, sign_in_notice (PR); window_login (N, macOS) | `test_cancel_unwinds_staging_without_enrolling`, `test_a_killed_helpers_stage_is_swept_by_the_next` (PR) |
| A sign-in files under another account | `LoginIsItsAccounts` | LoginSwitch | `tlc_login_switch_trace_*` (PR; no faulty trace for it) | `claude_auth_verified` (PR) |
| A renewal is due | `PresentedAtMostTwice`, `SavedNotOlder`, `OneRenewer` | Renewal | `tlc_renewal_trace_seed_4` (PR), seeds 1-3 (N) | `test_renews_at_half_life_and_saves_before_use` (PR) |
| A renewal is due under a turn | `NoTurnBroken` | Renewal | same | `test_busy_waits_for_the_end`; the race in docs/secrets.md:308 is not modelled |
| A renewal's reply is lost | `OneSendAfterUnknown`, `PresentedAtMostTwice` | Renewal | same, and `tlc_renewal_trace_faulty_resend_rejected` (PR) | `test_lost_reply_is_sent_once_more_and_never_a_third_time` (PR) |
| A renewal is refused (`invalid_grant`, or 429) | `RevokedTrue`; `OneSendAfterUnknown` | Renewal | same | `test_invalid_grant_is_revoked_and_never_sent_again`, `test_never_left_and_refused_defer` (PR) |
| A renewal is cut | `SavedNotOlder`, `NeverAfterSuccessor`, `StoreGrows` | Renewal | same | `test_cut_at_every_step` (PR) |
| A Claude driver's token is refused | the stored login is renewed before a sign-in is asked | - (`RenewAsked`; the model's `forced` is free) | - | `secrets_unit_login_life`, `signin_unit_hub_check_login` (PR) |
| An RPC driver's login is refused | `ReceiptTruthful` (the walk's `revoke`) | EnrollJournal | `tlc_enroll_journal_trace_*` (PR) | `test_driver.py` `AccountFiles` (PR) |
| An older helper runs (a driver adopted across a swap) | `PresentedAtMostTwice` (`WRenewalNoGuard`) | Renewal (`LegacyRun`) | `tlc_renewal_trace_seed_4` (PR) | `test_the_guard_turns_an_older_helper_away`, `test_an_older_helpers_stage_is_adopted` (PR) |
| A switch to a signed-in account | `SetExact`, `MovedIsTold`; `NoSendOnOldAccount`, `AccountKeepsTurn`; `SwitchOnTruth`, `OneSwitchInFlight`; `BlockedOnlyByItsAccount` | Accounts, Supervisor, WindowLogin, OutOfCredits | accounts, supervisor, out_of_credits (PR); window_login (N, macOS) | `ais_functional_fable_switch_account` (PR), `link_e2e_account_switch` (N) |
| A switch to a signed-out account | `SwitchLandsSignedIn`, `WaitsWhereItIs` | LoginSwitch | `tlc_login_switch_trace_*` (PR) | `signin_unit_hub_switch` (PR) |
| A switch at a usage limit (auto) | `NeverReturn`, `PinHolds`, `WorkIntact`; `ServerPicksSignedIn` | CreditHandoff, Accounts | `tlc_accounts_credit_trace_*`, `tlc_accounts_trace_*` (PR) | `ais_functional_out_of_credits` (PR) |
| A sign-out | `DriverOnSignedIn` | LoginSwitch; EnrollJournal (`SignOut`) | login_switch (PR), enroll_journal (PR) | `frame_host_unit` `logoutUsesTheConfirmedAccountAndReturnsToSignIn` (PR); not in Renewal.tla |
| A link is lost | `GateForEveryPage`, `OneProcessPerAccount`; `LostHoldsNothing`; `EndsOnAct` | SignIn, WindowLogin, SignInNotice, Disconnected | signin, sign_in_notice, disconnected (PR); window_login (N, macOS) | `link_e2e_outage` (N) |
| A window restarts | `LostHoldsNothing`; `OneWriter`, `ReclaimAfterEnd` | WindowLogin, ClientRestart | window_login (N, macOS); client_restart: unknown | `window_functional_restart`, `client_restart_unit` |
| The server restarts mid sign-in | `OneFlowPerAccount` across `Restart` | SignIn (`MCSignInRestartLoss`, N) | `tlc_signin_trace_*` (PR) | `signin_functional_crashed` (N) |

## Harnesses

| Harness | Who renews its login | Write-ahead journal | Saved before use | How refresh-token reuse is prevented | Crash-tested | Model-bound |
|---|---|---|---|---|---|---|
| claude, with `email` | nexus: the server's renewer, `nexus-claude-auth renew` (`server.cpp:1831`) | yes, `.verified-claude-renew` (`nexus-claude-auth:50`) | yes: durable save, then the guard (`SavedNotOlder`) | one renewer under the account's lock; a refresh token sent at most twice and never after its successor is saved; the journal is a guard an older helper refuses; the Claude CLI gets only the access token, on a descriptor (`driver.ts:870`) | yes, `claude_auth_renewal` `test_cut_at_every_step` | yes, `tlc_renewal_trace_seed_4` (PR), 1-3 (N) |
| claude, no `email` (setup-token) | nothing: one year, no refresh token (`login_life.cpp:71-73`) | no; the one-chance store holds a value until it is durable | yes (`StoredOnlyDurable`, `Secrets.tla`) | none needed: no refresh token | `secrets_unit_files_crash`, `signin_functional_crashed` | yes, `tlc_secrets_trace_*`, `tlc_signin_trace_*` (PR) |
| codex | the Codex CLI, in the account's own `CODEX_HOME` with a file store (`codex_account.py:24-29`); nexus reads with `refreshToken: false` (`backends.py:561`, `usage.py:30`) | for enrollment only (`enroll.py` `PENDING`); none for renewal | enrollment: the grant is synced and promoted before the receipt (`codex_account.py` `promote`); renewal: the vendor | the vendor. nexus takes no lock across its processes: each session's driver starts its own CLI on the one home. Whether the CLI guards a shared refresh token is unknown; reading the Codex CLI's refresh code, or two app-servers on one home against a rotating fake endpoint, would settle it. An enrollment never promotes over a grant the CLI rotated meanwhile (`NeverOverwriteNewer`) | enrollment only: `test_a_killed_helpers_stage_is_swept_by_the_next`, `test_helper_restart_resumes_on_either_side_of_credential_rename` | enrollment only: `tlc_enroll_journal_trace_*` (PR) |
| grok | the Grok CLI, in `GROK_HOME`; nexus never refreshes (a grant with a refresh token qualifies though expired, `grok_account.py:185-188`) | for enrollment only, but its sign-in is not staged (`enroll.py:867-871`) | enrollment: the receipt is written after the vendor's login; the login itself is written by the vendor into the account's home | the vendor; as codex, unknown | no | no (the walk drives Codex only) |
| muse | the Muse CLI, with a file store (`account_runtime.py:132-133`); nexus's subscription check asks it to mint (`muse_account.py:91-92`) | for enrollment only (phase `checking`) | enrollment: staged, checked, then promoted (`muse_account.py` `staged_login`, `check_grant`) | the vendor; as codex, unknown | enrollment: `test_muse_rechecks_rotated_staged_grant_without_overwriting_an_active_grant` (PR); `test_approved_login_survives_mint_outage_and_missing_receipt` runs in no CI job (`.github/python-no-runner-tests.txt`) | no (the phase `checking` is not in the model or the walk) |
| antigravity | `agy`, with a file token store (`account_runtime.py:129-131`, `antigravity_account.py:16`) | for enrollment only (phase `saving`) | enrollment: staged and promoted (`antigravity_account.py` `staged_login`) | the vendor; as codex, unknown | enrollment: `test_completed_vendor_stage_can_be_recovered_without_another_code`, `test_promotion_retry_after_rename_and_grant_stamp` | the pasted code only: `tlc_signin_paste_trace_*` (PR); its enrollment journal is not walked |
| API key (any provider) | nothing: no provider of nexus stores a key yet (docs/accounts.md:695, roadmap `login-life-api-keys`); `"billing": "api"` only marks billing and limits the AI | - | - | - | - | - |

## Gaps

- `Server::renewLogins` and `RenewAsked` are neither modelled nor bound, and no e2e test runs a renewal through the
  real server (section 5).
- The documented race between a turn and a renewal (docs/secrets.md:308) is not a state of `Renewal.tla`.
- `/logout` against the renewal's files is not in `Renewal.tla`.
- The enrollment journal's trace covers Codex only; Muse's `checking`, Antigravity's `saving` and Grok's unstaged
  login are outside the model and the walk (section 3).
- No CI job is known to run `tlc_client_restart_trace_*` (section 11), and `WindowLogin.tla` is bound only nightly on
  macOS (section 10).
- Several vendor harnesses on one account share one home with no lock of nexus's: reuse protection there is the
  vendor's, and unknown.
- Text that disagrees with the code:
  - `AGENTS.md:177-181` and `docs/accounts.md:328-329` say the window signs out of the current account first; `FrameHost::startLogin`
    (`src/frame_host.cpp:1045`) signs nothing out, and `chooseAccountFirst` (:1107) asks Claude's page for the account
    instead, as `AGENTS.md:336` says.
  - `drivers/rpc/nexus_rpc/enroll.py:89` says the enrollment lock is shared with chat; no chat path takes it.
