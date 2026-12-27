# How GlassLane works

GlassLane is not only a window around scrcpy. We changed how the picture travels from the phone to the PC over Wi-Fi: about 4,200 lines added inside scrcpy itself (both the part running on the phone and the part running on the PC), plus about 2,000 for the app.

It is also not a replacement for scrcpy, and most of the hard work is still theirs. This page explains which part is which.

## The problem

Original scrcpy sends everything through **adb**, Android's debugging connection. It is reliable, simple and works everywhere, and over USB it is excellent.

Over Wi-Fi, adb uses one ordered connection (TCP). When a single packet is lost, everything behind it has to wait until that packet has been sent again, even if newer pictures have already arrived. On weak or busy Wi-Fi, you see this as a delay or a stutter. For a video call or a game, a late picture is a useless picture.

## What we changed

```mermaid
flowchart LR
  subgraph Original scrcpy over Wi-Fi
    A[Phone encoder] --> B[adb on the phone] -->|one ordered stream| C[adb on the PC] --> D[Picture]
  end
```

```mermaid
flowchart LR
  subgraph GlassLane, Game Wi-Fi
    E[Phone encoder] --> F[Signed packets] -->|UDP, directly| G[Receiver] --> H[Picture]
    G -.->|please send packet 7 again| F
    G -.->|please send a fresh picture| E
    E --> I[Data limit] --> E
  end
```

### 1. The video goes directly to the PC

adb only starts the program on the phone. Then the video is sent directly over UDP, where a lost packet does not block the following ones. Sound and control use their own direct connections. (`--direct-udp`)

### 2. Only the missing piece is sent again

Each picture is split into small numbered packets, so the PC knows exactly which one is missing. It asks for that one again within a few milliseconds, up to three times. If a piece is still missing after about 70 ms (up to 150 ms if the rest is still arriving), GlassLane gives up on it and asks the phone for a complete new picture instead. A short buffer hides the wait. (`--direct-udp-resend`)

In a real session, 666 of 726 lost packets were recovered this way. In our simulated network with 3% loss, every picture arrived in time. With the same direct video but without resending, only 16% did.

### 3. The game goes first

The phone sends the game's own traffic and the video through the same Wi-Fi. GlassLane marks the video as low priority and queues less of it, so that the game's packets do not wait behind it. (`--direct-udp-priority=low`)

On our phone, the slowest 1% of the pings from the PC went from 279 ms to 60 ms, compared with our own first version, which gave the video a high priority. We have not measured the original scrcpy here.

### 4. The data limit is a real limit

You can ask an Android encoder for 12 Mbps, but it may send much more. Ours sent about twice as much, and most of the freezes happened at those high rates. GlassLane measures what is really sent five times per second, and adjusts the encoder to stay below your number. (`--limit-video-bit-rate`)

With the same content at the same time, "4 Mbps" sent 9.0 Mbps without the limit, and 3.5 Mbps with it. In a game at 12 Mbps, the highest rate went from 22.3 to 11.7 Mbps, and the loss from 4.3% to 1.2%.

### 5. Every video packet is signed

Without adb in the middle, anybody on the network could try to send fake packets. Each UDP packet has a signature (HMAC-SHA256), with a new random key for each session, given to the phone through adb. Packets with a wrong signature are ignored.

This proves who sent the video, but **it does not hide it**: Game Wi-Fi is not encrypted.

### 6. Smaller changes

- If the connection is too slow, the phone drops old pictures instead of sending them late.
- If touch movements pile up, only the latest position is sent.
- The program running on the phone is copied only once, not on every start. This small file (0.7 MB) stays in the phone's temporary folder, while the original scrcpy deletes it.
- `--print-udp-stats` shows the losses and freezes, so problems can be measured instead of guessed.

### 7. The app

The phone's screen is shown inside the app, or in a separate clean window if you prefer. The app sets up Wi-Fi from the USB cable, chooses the settings above for each mode, shows live statistics, and keeps a log of each session.

It also runs its own adb server on a separate port (15037). Programs with different versions of adb usually stop each other's server, which would cut the picture. Only one of them can use the cable at a time, so pressing Play takes it back, and closing the app frees it.

## Which mode uses what

| | Game Wi-Fi | Game USB |
|---|---|---|
| Connection | Ours (direct UDP) | scrcpy's (adb) |
| Resend, priority, data limit, signatures | Yes | Not needed |

The clean window uses the same connections. It only changes where the picture is shown.

So over USB, GlassLane mostly gives you the app: the connection is the original one, because it is already very good.

## What is still scrcpy

Capturing the screen and sound, talking to the Android encoder, decoding on the graphics card, drawing the picture, and controlling the phone with the mouse and keyboard: all this is the work of [Genymobile, Romain Vimont and the scrcpy contributors](https://github.com/Genymobile/scrcpy).

## Why doesn't the original scrcpy do this?

This is our own understanding, not a statement from its author. scrcpy has a different goal: it must work for everyone, on any phone and computer. GlassLane only has to be good for playing over home Wi-Fi.

- **adb already does the hard parts.** It finds the phone, checks that the PC is allowed, and works the same way over USB and Wi-Fi. It cannot carry UDP, so we had to build our own connection, access codes, signatures and resending.
- **USB does not have this problem.** A cable almost never loses packets, so all this would only add complexity for the people using one.
- **adb is safer by default.** With it, scrcpy does not open its own port on the network. GlassLane does: we had to protect it against fake packets, and the video is still not encrypted.
- **It is much more to support.** Phones, routers and firewalls all behave differently.
- **The original is often good enough.** On strong Wi-Fi with few lost packets, you may hardly notice a difference.

In short, scrcpy chose simple, safe and working everywhere. We chose smoother games over Wi-Fi, and accepted more complexity and no encryption to get it.

## When to use the original scrcpy

- You use Linux or macOS.
- You want the official, widely tested version, or its many other features (recording, camera, gamepads, virtual displays…).
- You need an encrypted wireless connection: use it with Android's *Wireless debugging* pairing (Android 11 or later).
- You type accented letters or use an input method: inside the GlassLane window, only plain keys work.

## What we have not proven

The numbers above come from one phone, one PC and one home network, in short tests. We have not measured GlassLane against the original scrcpy side by side, so we do not claim that it is "X times faster". If you compare them, please [share your results](https://github.com/CharisBerlian/GlassLane/issues).

## Try it without the app

The options also work from a terminal, with the `scrcpy.exe` of the release:

```
scrcpy -e --direct-udp --direct-udp-resend --direct-udp-priority=low --limit-video-bit-rate -b 12M --max-fps=120 --video-buffer=50 --print-udp-stats
```

To read the code, start with [`demuxer.c`](app/src/demuxer.c) (receiver), [`UdpVideoWriter.java`](server/src/main/java/com/genymobile/scrcpy/device/UdpVideoWriter.java) (sender), [`UdpResender.java`](server/src/main/java/com/genymobile/scrcpy/device/UdpResender.java), [`BitRateLimiter.java`](server/src/main/java/com/genymobile/scrcpy/video/BitRateLimiter.java) and [`gui`](gui/README.md). To see every change, [compare with scrcpy 5.2](https://github.com/CharisBerlian/GlassLane/compare/102309333729...main).
