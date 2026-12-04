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
