# GlassLane

A Windows app showing an Android phone in its own window, for playing and streaming. To use it, download the zip from the [releases](https://github.com/CharisBerlian/GlassLane/releases) and follow [README.txt](release/README.txt).

GlassLane uses the custom scrcpy build in the `scrcpy` folder beside it, or in `..\dist-stage2` for a development checkout. The gear opens Settings, where you can enter a different absolute folder containing both executables. The development build needs the x64 .NET 8 Desktop Runtime. The released one includes it.

## Use

Choose **Game Wi-Fi** or **Game USB**, select a phone at the top right if several match, and press **Play**. Authorize debugging before first use. For Wi-Fi, connect the phone with a cable and press **Play** once: GlassLane reads its address, runs `adb tcpip 5555` and connects to it. This lasts until the phone restarts. You can also enter a debugging host and port in Settings. Play tries to reconnect an offline address once. It remembers the last working Wi-Fi address. It never resets the ADB server or changes networks.

The bottom bar has **Stop**, **Full screen** and stats. Turn off **Always show the bottom bar** in Settings to hide it until the pointer reaches the bottom edge. Click the picture to return input to the phone. Use GlassLane’s full-screen button instead of scrcpy’s own window shortcuts. Exit full screen to reach Settings. Saving while live restarts the picture only if a changed setting needs it. Closing the settings panel discards unsaved edits.

All modes request 120 fps. Wi-Fi defaults to direct UDP with resend, 1600 pixels, 12 Mbps, a 50 ms video buffer and Opus. USB defaults to 1600 pixels, 8 Mbps, no video buffer and raw audio.

**Clean window** opens a normal, resizable window with only the picture, over Wi-Fi or USB (at 1920 pixels over USB). Alt+F switches full screen. Close it, or press Stop in GlassLane, to end the session. Select **GlassLane Clean Window** in OBS Window Capture: OBS may omit the picture embedded in the app.

Buffer and quality are saved per mode, and only change the current picture after **Save and restart picture**. Over Wi-Fi the quality is a limit: the phone measures what it really sends and adapts (`--limit-video-bit-rate`, only in this scrcpy fork). Over USB it is a target, which the phone may exceed in fast scenes. Playing sound on both devices needs Android 13 or later and an app that allows playback capture.

## Local data and status

Settings in `%LOCALAPPDATA%\GlassLane\settings.json` include the last address and optional preferred network in plain text. Leave the network empty to disable the PC band warning. The app keeps up to 20 session logs in the adjacent **Logs** folder: the mode, quality and buffer, then the live stats, phone signal, PC Wi-Fi band, temperature and battery. It discards raw output. The last error is shown on screen. Skipped PC frames do not count as packet loss. Loss includes subsequently recovered packets, following the custom receiver. A dash means unavailable, including UDP statistics over USB.

Status checks run at most every five seconds idle or ten seconds live, pause while minimized and use read-only battery, Wi-Fi and netsh queries. Android versions and Windows privacy settings can hide readings. The channel fallback for older netsh output is approximate. No telemetry.

## Window behavior

The first launch chooses the fastest available display. Automatic placement then remembers the last window rectangle, clamped to the work area. Select a specific display to override this. The process is PerMonitorV2 aware and uses physical desktop coordinates, including negative origins.

A native child of a WPF HwndHost contains the borderless scrcpy window, identified by process ID. Native input goes directly to the child. Controls occupy adjacent layout rows or columns so the child cannot obscure them. SDL can resize itself when the phone rotates. The app releases scrcpy’s window aspect lock, keeps letterboxed rendering and checks for changed child bounds every 220 ms while visible and live. Stop posts WM_CLOSE, allows three seconds for cleanup, then terminates a stuck child. A kill-on-close Windows job guards the picture process.

## Build and phone-free checks

From the checkout root in PowerShell, use the local Microsoft .NET SDK 8.0.428 x64 extracted into `gui\.tools\dotnet`. No external packages are required. The build script runs one build at a time at BelowNormal priority, publishes a framework-dependent x64 build and shuts down build servers.

```powershell
pwsh -NoProfile -File .\gui\Build.ps1 -Test
.\dist-gui\GlassLane.exe --demo
.\dist-gui\GlassLane.exe --check
.\dist-gui\GlassLane.exe --screenshot .\gui\screenshots
```

Demo uses a separate software-rendered window. Click the picture or press R to rotate. Press C to simulate failure. The bar has Rotate and Crash buttons too. The automated check exercises embedding, resize, rotation, full screen, minimize/restore, notices, the bottom bar, Stop, the clean window, restart, crash, retry and closing live. With multiple displays it also checks a move. Screenshots render a stand-in scene directly because WPF bitmap capture excludes native children. These modes skip ADB, netsh, real settings and logs.

The stand-in cannot validate SDL input, hardware decoding, audio, wireless recovery or OBS capture. The test desktop exposed one display, so real mixed-DPI moves remain unverified.

## Typing and Wi-Fi privacy

- Click the picture to type on the phone. Keys are sent as plain key presses, so accented letters and input methods do not work inside the app. The clean window does not have this limit.
- Direct Wi-Fi is not encrypted. Someone on the same network could see the picture, sound, clipboard and typing. Use it at home, and use USB on shared networks.

## Release

The [GlassLane workflow](../.github/workflows/glasslane.yml) tests and builds everything on GitHub. Push a `glasslane-v*` tag to also create a draft release.
