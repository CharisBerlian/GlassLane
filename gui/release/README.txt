GlassLane
==========

Show and control your Android phone on your Windows PC, for playing or
streaming. No account, no ads, and no app to install on the phone.


First time
----------

1. Extract the whole zip. Do not run GlassLane from inside the zip.

2. On your phone, turn on USB debugging:
     - Settings > About phone > tap "Build number" 7 times
       (on some phones, tap "OS version" instead)
     - Settings > (System or Additional settings) > Developer options
       > turn on "USB debugging"
     - If you also see "USB debugging (Security settings)", turn it on too,
       otherwise your clicks and typing will not work.

3. Connect the phone with a USB cable, then accept "Allow USB debugging?"
   on the phone.

4. Open GlassLane.exe.
     - Game USB: press Play.
     - Game Wi-Fi: press Play once with the cable connected. GlassLane sets
       up Wi-Fi by itself, then you can unplug the cable. The phone and the PC
       must be on the same network.

After the phone restarts, connect the cable again once for Game Wi-Fi.


"Windows protected your PC"
---------------------------

GlassLane is not signed with a paid certificate, so Windows may warn you the
first time. Only continue if you downloaded it from the GitHub page below. You
can compare the file with SHA256SUMS.txt on the same page.


Tips
----

- 120 fps needs a 120 Hz phone and a game that supports it.
- Too many freezes over Wi-Fi? Move the phone closer to the router, choose a
  lower quality or a bigger buffer, or connect the PC with a network cable.
- The bottom bar has Stop, Full screen and stats. You can hide it in Settings.
- Clean window opens a separate, resizable window with only the picture. In OBS,
  add a Window Capture and choose "GlassLane Clean Window".


Privacy and safety
------------------

- Game Wi-Fi is NOT encrypted. Someone on the same network could see the
  picture, sound, clipboard and typing. Use it at home only, and use Game USB
  on public or shared networks.
- After the Wi-Fi setup, the phone accepts debugging connections from PCs you
  have authorized, until it restarts.
- Turn off USB debugging when you no longer need it.
- GlassLane sends nothing to its author. Settings and logs stay in
  %LOCALAPPDATA%\GlassLane. Delete this folder to remove them.


Remove it
---------

Close GlassLane, then delete its folder and %LOCALAPPDATA%\GlassLane.

A small helper file (0.7 MB) also stays in the temporary folder of the phone. It
does nothing by itself. To delete it, connect the phone, open a terminal in the
"scrcpy" folder of GlassLane, and run:

  .\adb.exe shell "rm /data/local/tmp/scrcpy-server*"


About
-----

GlassLane uses a modified version of scrcpy, by Genymobile and Romain Vimont.
This is an unofficial project: please do not report its problems to scrcpy.

What is different from scrcpy:
https://github.com/CharisBerlian/GlassLane/blob/main/HOW_IT_WORKS.md

Source code and downloads: https://github.com/CharisBerlian/GlassLane
