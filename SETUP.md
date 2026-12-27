# Set up GlassLane

It takes about five minutes the first time. After that, open GlassLane and press **Play**.

You need:

- Windows 10 or 11 (64-bit)
- an Android phone (sound needs Android 11 or later)
- a USB cable that can transfer data, at least the first time

## 1. Install it on your PC

1. Download `GlassLane-…-win64.zip` from the [latest release](https://github.com/CharisBerlian/GlassLane/releases/latest).
2. Right-click it, choose **Extract All**, and open the new folder. Do not run GlassLane from inside the zip.

There is nothing else to install. Windows may show "Windows protected your PC", because the app is not signed with a paid certificate. If you downloaded it from the page above, choose **More info**, then **Run anyway**. To be sure, compare the file with `SHA256SUMS.txt` on the same page.

## 2. Prepare your phone

1. Open **Settings > About phone** and tap **Build number** seven times. On some phones, you have to tap **OS version** instead.
2. Open **Developer options** (in **System** or **Additional settings**) and turn on **USB debugging**.
3. If you also see **USB debugging (Security settings)**, turn it on too. On phones that have it, your clicks and typing do nothing without it.
4. Connect the phone to the PC with the cable, and accept **Allow USB debugging?** on the phone.

For 120 fps, set the phone's screen to 120 Hz, and choose the highest frame rate inside your game.

## 3. Play

Open `GlassLane.exe` and choose how to connect:

- **Game USB:** keep the cable connected and press **Play**.
- **Game Wi-Fi:** connect the phone and the PC to the same home network. Press **Play** once with the cable connected. GlassLane sets up Wi-Fi by itself, and you can unplug the cable when the picture appears.

Next time, Game Wi-Fi works without the cable. **After the phone restarts, connect the cable once more.**

Click the picture before you type. **Full screen** fills the monitor, and **Stop** ends the session. Both are in the bottom bar.

## 4. Choose the best settings

Open the gear at the top right. Start with these:

| | Game Wi-Fi | Game USB |
|---|---|---|
| Quality | 8 Mbps | 8 or 12 Mbps |
| Buffer | 80 ms | 0 ms |

- **Too much delay?** Lower the buffer one step at a time.
- **Freezes or stutter?** Raise the buffer, or lower the quality.
- **Very good Wi-Fi?** Try 12 Mbps for a sharper picture.

### Better Wi-Fi

These made the biggest difference for us:

- Play close to the router. GlassLane warns you when the phone's signal is weak.
- Put the phone on 5 GHz. If the PC is on Wi-Fi too, try it on 2.4 GHz, so that both do not share the same channel.
- Delay spikes with a weak signal? Try a 5 GHz channel width of 20 MHz in the router. It is slower on paper, but it was steadier for us than 40 MHz.
- Best of all, connect the PC to the router with a network cable. We have not tested this ourselves, but it halves the work for your Wi-Fi.

## 5. Stream or record with OBS

1. Turn on **Clean window** and press **Play**. The picture opens in its own window.
2. In OBS, add a **Window Capture** and choose **GlassLane Clean Window**.
3. For the sound, use **Desktop Audio** in OBS, or an **Application Audio Capture** of `scrcpy.exe`.

## If something does not work

| Problem | Try this |
|---|---|
| No phone is found over USB | Use another cable or USB port. Many cables only charge. Then check that USB debugging is on. |
| The phone is found by Windows, but not by GlassLane | Another program may be using it, such as a second-monitor or phone mirroring app. Press **Play** to take it back. If that does not help, close the other program. If you once used Zadig for this phone, remove that driver. |
| "Allow USB debugging on your phone" | Unlock the phone and accept the question. If it does not appear, unplug the cable and connect it again. |
| No phone is found over Wi-Fi | Connect the cable and press Play once. This is needed after the phone restarts, or if its address changes. |
| The picture works, but clicks do nothing | Turn on **USB debugging (Security settings)** in Developer options, if your phone has it. |
| No picture over Wi-Fi | Use the same network for both. Guest networks and VPNs often block it. |
| Only 60 fps | Check the 120 Hz screen setting, and the frame rate in the game. Many games stop at 60. |
| A low fps number in a menu | This is normal. The phone only sends a new picture when something moves. |
| No sound | Sound needs Android 11 or later, and some apps do not allow it. |

Still stuck? [Open an issue](https://github.com/CharisBerlian/GlassLane/issues) and describe what the window says. Issues are public, so do not post addresses or private screenshots.

**Privacy:** Game Wi-Fi is not encrypted. Use it at home, and use USB on public or shared networks.
