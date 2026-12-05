# TetherXDR TCP relay

This standalone Python 3 relay uses only the standard library. It forwards
paired TCP streams as opaque bytes and keeps no session data. It does not
decode the stream or provide end-to-end authentication or encryption; clients
must complete the TetherXDR mutual-authentication and AES-GCM handshake.

Run locally (loopback only by default):

```powershell
py -3 relay.py
```

Options: `--bind ADDRESS` and `--port PORT` (default port `27422`). To accept
connections from Windows and iPad clients on another machine, the deployment
must provide a reachable TCP endpoint and configure both clients to use it.
The process binds only to the address explicitly supplied; deployment and
firewall changes are outside this relay.

Python 3.10 or newer is recommended. Run the local checks with
`py -3 -m unittest -v` from this directory.

## WebRTC signaling rendezvous

`webrtc_signaling.py` is a separate standard-library HTTP service. Run it
behind the user's HTTPS reverse proxy for off-box clients; it listens on
`127.0.0.1:8765` by default:

```powershell
py -3 webrtc_signaling.py
```

Use `--bind` and `--port` only when the local proxy needs a different loopback
target. Terminate TLS at the proxy and configure Windows and iPad with the
public HTTPS base URL. The service ignores forwarded-host and forwarded-proto
headers and routes only by the request path. Keep the proxy configured for
HTTP/1.1 body forwarding and do not log request bodies. This service does not
deploy a proxy, open a firewall, or make the listener public by itself.

The rendezvous API uses a 64-character lowercase hex room ID and a 32-character
lowercase hex request nonce. `PUT /v1/rooms/{room}/request` stores the nonce;
`GET` returns its 32 ASCII bytes without a trailing newline. Windows publishes
to `PUT /v1/rooms/{room}/{nonce}/offer`; iPad publishes to the corresponding
`/answer` path. GET retrieves the exact raw value. Values must have the shape
`v1\n{64 lowercase hex HMAC}\n{SDP bytes}`. The service checks envelope
format but cannot verify the HMAC because the pairing key remains on clients.
The HMAC authenticates the nonce, role, and exact SDP bytes at the clients.
LF/CRLF and all SDP bytes after the envelope separator are retained unchanged.
First write wins for each role and nonce; same-value retries are idempotent,
while a different value receives HTTP 409. Updating the room request nonce
clears previous values. Missing or expired data returns 404.

Room records expire after five minutes without activity. The service caps the
store at 1,024 rooms, request bodies at 1 MiB, and concurrent request threads at
32; it keeps data only in memory and emits no request logs. Signaling carries
SDP and ICE candidates, not media. Clients should use ICE with direct UDP P2P
preferred and TURN as a fallback. The signaling endpoint sees room IDs,
nonces, SDP, and timing metadata; it does not see the pairing key or media
contents. HTTPS protects the client-to-proxy hop, while the end-to-end HMAC
lets clients authenticate the exact signaling value.

### TetherXDR prototype

Enable paired connections in Windows, then apply a signaling URL under
**WebRTC remote display**. On iPad, choose **WebRTC** and enter the same URL
and the Windows pairing key. The prototype uses H.264 SDR at 1920×1080 and a
60 FPS target. The Windows connection badge identifies Direct or TURN based
on the selected ICE pair.

For a relay test, enter reachable TURN/UDP endpoints and credentials in both
apps and select **TURN only** on both devices. The signaling service exchanges
SDP, while the TURN server relays WebRTC transport. Both services need to be
reachable from the two test networks.

For a Windows source build, use the existing NVENC and WebView2 dependencies,
provide OpenSSL to CMake, and configure with `-DTETHERXDR_ENABLE_WEBRTC=ON`.
For example, OpenSSL can be supplied by a vcpkg CMake toolchain configured
with the `x64-windows-static-md` triplet. The CMake option fetches the pinned
libdatachannel source and dependencies.
