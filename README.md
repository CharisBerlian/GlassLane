# GlassLane

**Play and stream your Android phone on your Windows PC, at up to 120 fps, over Wi-Fi or USB.**

![GlassLane showing a phone screen](gui/screenshots/live-1366x768.png)

## Download

1. Get `GlassLane-…-win64.zip` from the [latest release](https://github.com/CharisBerlian/GlassLane/releases/latest) and extract it.
2. Turn on **USB debugging** on your phone and connect it with a cable. [How to do it](SETUP.md#2-prepare-your-phone)
3. Open `GlassLane.exe` and press **Play**.

**[Full setup guide](SETUP.md)**, with the best settings and help if something does not work.

Everything is included, and no app is installed on the phone. Only a small helper file (0.7 MB) stays in its temporary folder, to start faster next time. For **Game Wi-Fi**, GlassLane sets up the wireless connection by itself the first time, then you can unplug the cable.

It needs Windows 10 or 11 (64-bit). Sound needs Android 11 or later. 120 fps needs a 120 Hz phone and a game that supports it.

## Two ways to connect

| Mode | Best for |
|---|---|
| **Game Wi-Fi** | Playing without a cable |
| **Game USB** | Playing with the least delay |

Turn on **Clean window** with either one to get the picture in its own resizable window, without the GlassLane buttons. It is good for OBS.

## Our best results

Playing over home Wi-Fi, with a 120 Hz phone:

| Setting | Played | Packets lost | Recovered | Freezes |
|---|---|---|---|---|
| 8 Mbps, 80 ms buffer | 5:50 | 0.29% | 98% of them | 3 |
| 12 Mbps, 80 ms buffer | 1:37 | 1.2% | 99% of them | 3 |

The picture reached 122 fps in both. These are our best sessions, not a promise: [all the results, including the bad ones](RESULTS.md).

## Not just a wrapper

GlassLane is built on [scrcpy](https://github.com/Genymobile/scrcpy), but we changed how the picture travels over Wi-Fi, inside scrcpy itself:

| Over Wi-Fi | Original scrcpy | GlassLane |
|---|---|---|
| **Path** | Through adb, in one ordered stream | Directly to the PC (UDP) |
| **A packet is lost** | Everything behind it waits | Only that packet is sent again |
| **Your game's connection** | Shares the Wi-Fi equally with the video | Goes before the video |
| **Data rate** | A target, which some phones exceed by far | Measured and kept below your limit |
| **Fake packets** | adb's own protection | Every video packet is signed |
| **Window** | Its own window, started with options | Inside an app, with live statistics |

**[How it works, with measurements and limits](HOW_IT_WORKS.md)**

Over USB, GlassLane uses scrcpy's own connection, which is already very good.

## Credits

GlassLane would not exist without [scrcpy](https://github.com/Genymobile/scrcpy). It was created by Genymobile and Romain Vimont, with the help of [many contributors](https://github.com/Genymobile/scrcpy/graphs/contributors), and it still does the hard work of capturing, showing and controlling the phone. If you like GlassLane, consider [supporting its author](https://github.com/sponsors/rom1v).

**This is an unofficial project.** Please report GlassLane problems [here](https://github.com/CharisBerlian/GlassLane/issues), not to scrcpy. This repository contains the full source code. It starts from scrcpy 5.2, so you can [see everything we changed](https://github.com/CharisBerlian/GlassLane/compare/102309333729...main). The copyright notices are in [NOTICE](NOTICE). To keep it small, the files only needed for scrcpy on other systems are left out. For the options of scrcpy itself, see [its documentation](https://github.com/Genymobile/scrcpy/tree/v5.2/doc).

## Good to know

- **Game Wi-Fi is not encrypted.** Someone on the same network could see the picture, sound, clipboard and typing. Use it at home, and use USB on public or shared networks.
- Windows may warn you the first time, because the app is not signed with a paid certificate. Compare the file with `SHA256SUMS.txt` in the release.
- It has mostly been tested with one phone and one PC. Reports from other devices are welcome.
- No account, no ads, no telemetry.

## License

[Apache License 2.0](LICENSE), like scrcpy. The other components are listed in [THIRD-PARTY.txt](gui/release/THIRD-PARTY.txt).
