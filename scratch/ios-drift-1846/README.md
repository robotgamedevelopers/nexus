# iOS iphone screenshot drift check for PR #1846

Question: do window_ios_state_shot_iphone and window_ios_account_menu_iphone fail on unchanged main, or only with #1846?

Answer: they fail identically on main, and the PR's rendered output is byte-identical to main's. The drift is not caused by #1846.

Setup: mini-m5 (macOS 27.3, Xcode 27.2), build-ios-sim Release, iOS 27.2 simulator, one session; the booted device was
iPhone Duo F4156301-6B57-4308-865D-52762CDFABE0 (runtime iOS 27.2). No baseline changed.

| commit | test | pixels differing (of 3162132, 1581 allowed) |
|---|---|---|
| main db87c4c81c80796bb77ba100c01c7a506ea0f547 | window_ios_state_shot_iphone | 40682 |
| main db87c4c81c80796bb77ba100c01c7a506ea0f547 | window_ios_account_menu_iphone | 257519 |
| PR 245388c6f2f66691649ded4134a62d54f2b25287 | window_ios_state_shot_iphone | 40682 |
| PR 245388c6f2f66691649ded4134a62d54f2b25287 | window_ios_account_menu_iphone | 257519 |

SHA-256 of the rendered PNGs (main and PR equal pairwise):
- iphone: baaf51a6147e48cefc03a79e0226d6fe13fcf738d89374dfbaf3bb9020b9bd0f
- account-menu-iphone: 87da9ebb971a5c3f26c0c31cc9f8f26ba19166aef93ae1794dbcdab0521df2e4

Files: main-db87c4c8-*.png and pr-245388c6-*.png, written by the tests to build-ios-sim/tests/ios/shots/.
Goldens for comparison: tests/ios/golden/iphone.png and account-menu-iphone.png.
