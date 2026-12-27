Show and control your Android phone on your Windows PC, for playing or streaming.

**Download `GlassLane-…-win64.zip`, extract it, and open `GlassLane.exe`.** Everything is included. `README.txt` explains the first-time phone setup.

**New in 1.0.1**
- Game USB now works next to other programs that use adb, such as second-monitor apps. Before, they could take the phone or stop the picture.
- Pressing Play takes the phone's cable back if another program is using it. Closing GlassLane frees it again.

**What it does**
- **Game Wi-Fi:** connect the cable once and press Play. GlassLane sets up Wi-Fi by itself.
- **Game USB:** the lowest delay.
- **Clean window:** a separate, resizable window with only the picture, for OBS. Works with both.
- Up to 120 fps, if your phone and game support it.

**Good to know**
- Windows 10 or 11, 64-bit. Sound needs Android 11 or later.
- Game Wi-Fi is not encrypted. Use it at home, and use USB on public or shared networks.
- Windows may show a warning, because the app is not signed. Check the file with `SHA256SUMS.txt`.
- It has mostly been tested with one phone and one PC, so expect some rough edges.

**Not just a wrapper:** over Wi-Fi, the video takes a direct path with lost-packet recovery, signed packets and a real data limit. [See how it works](https://github.com/CharisBerlian/GlassLane/blob/main/HOW_IT_WORKS.md)

This is an unofficial project based on [scrcpy](https://github.com/Genymobile/scrcpy). Please report problems here, not to the scrcpy project.
