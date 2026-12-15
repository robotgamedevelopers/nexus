# The app icon

Drawn by Stella and approved by the owner on 2026-12-04: `nexus.svg` is the master, `nexus-1024.png` its 1024 px render.

- macOS: `nexus.icns` (16 to 1024 px), copied into `Nexus.app/Contents/Resources` and named by `CFBundleIconFile`.
- Windows: `nexus.ico` (16 to 256 px), resource 1 of `cmake/nexus.rc.in`.
- Linux: `linux/hicolor` (16 to 1024 px and scalable), installed into `share/icons`; `linux/nexus.desktop` names it `nexus`.
- iOS, iPadOS and watchOS: `apple/Assets.xcassets` (one 1024 px image, compiled into `Assets.car` by `cmake/apple_app_icon.cmake`) and, for iOS and iPadOS, the loose PNGs in `ios`.
- Android: `src/android/res` (legacy, round and adaptive launcher icons).

The icns, ico and hicolor set came with the master. `python3 tools/app-icon.py`, run from the checkout's root, makes the Apple and Android files from `nexus.svg`, with rsvg-convert on the machine that runs it; nothing in the build runs it.
