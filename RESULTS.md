# Results

What we measured while playing, including the sessions that went badly. GlassLane counts all of this itself: turn on **Show live stats** to see your own.

**The setup:** a 120 Hz Android phone on 5 GHz Wi-Fi, a laptop on 2.4 GHz Wi-Fi, an ordinary home router, and 120 fps requested.

## Best sessions

| | 8 Mbps, 80 ms buffer | 12 Mbps, 80 ms buffer |
|---|---|---|
| Time played | 5:50 | 1:37 |
| Packets lost | 0.29% | 1.2% |
| Lost packets recovered | 98% | 99% |
| Freezes | 3 | 3 |
| Middle fps reading | 95 | 115 |
| Highest fps reading | 122 | 122 |

The phone only sends a new picture when something moves, so menus and still scenes lower the fps.

## With and without the data limit

The same settings (12 Mbps, 80 ms buffer), in two different sessions a few minutes apart:

| | Without the limit | With the limit |
|---|---|---|
| Time played | 1:13 | 1:37 |
| Highest data rate | 22.3 Mbps | 11.7 Mbps |
| Packets lost | 4.3% | 1.2% |
| Freezes | 4 | 3 |

This is why the limit is always on over Wi-Fi. [How it works](HOW_IT_WORKS.md#4-the-data-limit-is-a-real-limit)

## Worse sessions

- An early session of 1:23, before the data limit: 9 freezes and 3% loss.
- A later one of 0:50 at 8 Mbps: 2 freezes and 3.9% loss.

The same settings can give very different results. The Wi-Fi signal and what else uses the network matter more than anything in GlassLane.

## On the PC

While showing the phone at about 24 fps, the app and the picture together used about 0.4% of the processor and 270 MB of memory. Expect more processor use at 120 fps. We have not measured it.

## What we have not measured

- The delay between touching the phone and seeing it on the PC.
- GlassLane against the original scrcpy, side by side.
- Other phones, PCs and routers.

One phone and one home network do not prove much. If you try GlassLane, please [share your results](https://github.com/CharisBerlian/GlassLane/issues).
