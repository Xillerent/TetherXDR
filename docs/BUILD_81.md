# TetherXDR v1.0.11 Build 81

Windows now cuts the video budget and send cadence immediately when a busy WebRTC stream reports extreme packet loss or sustained under-delivery with high latency. If both feedback and pongs disappear, the host limits the next motion burst even when the desktop is still. An interrupted Internet session reconnects with a smaller initial budget for 90 seconds. Resolution and the chosen bitrate ceiling stay unchanged.

The host now sends a clean H.264 refresh after severe loss subsides, even if an earlier refresh was submitted while packets were still being lost. During congestion the picture may temporarily soften and the send rate may fall to 30 fps. A complete network interruption can still disconnect a session.

iPadOS carries the matching build number only. There are no protocol or server changes. The IPA requires signing before installation.

Validation covers Windows unit and loopback tests, replay of packet-loss and feedback samples, the Windows UI, and the iPadOS CI build and simulator. Physical iPad installation and an end-to-end game download on the affected network remain untested.
