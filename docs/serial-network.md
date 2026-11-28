# Serial reader network transport

The downstream X4 Classic build uses MicroLink revision
`ebfd26ac770422f84492756efc298a11363d0f30` for an on-demand tailnet session.
The source is under `third_party/microlink/`; `library.json` limits the
PlatformIO build to the required WireGuard/control-plane sources. The top-level
MicroLink license is MIT. WireGuard's separate BSD license is retained as
`WIREGUARD-LICENSE`.

`SerialReader::SerialTransport` is the sole owner of one MicroLink handle and
its HTTP socket. The serial operation owns the transport object and worker
until `stop()` returns true. On false, MicroLink reports that at least one
internal task may still be in a blocking network call; keep the operation alive,
reject a replacement session, and retry stop after the task returns. Do not
free the transport or disconnect Wi-Fi owned by this operation while stopping.
MicroLink's `microlink_destroy()` deliberately defers reclamation after a stop
timeout, but that does not make it safe to release the operation's own state.
`forgetTailnet()` is available only while the class-wide session lease is idle;
the owner must also ensure no other firmware activity owns Wi-Fi before asking
it to erase MicroLink's NVS namespaces.

The existing Wi-Fi chooser remains outside this transport. Call `start()` only
after the operation has acquired Wi-Fi. MicroLink is configured without a
reusable auth key, so the first enrollment uses the interactive login URL from
`poll()`. Surface `NeedsLogin` and `AuthenticationFailed` distinctly. The URL
is sensitive until enrollment completes; display it only to the owner and do
not log it. A later request uses the stored API device token independently of
the tailnet identity.

Each request is synchronous and must run on the finite network worker. It
connects only to the configured numeric tailnet IPv4 address and port. The
address must be inside `100.64.0.0/10`; ordinary LAN/public addresses are
rejected during configuration validation. The
request sends a bearer token, accepts JSON/EPUB, requests identity encoding,
closes the connection, and does not follow redirects. The response parser
streams body bytes to its sink; it does not allocate a whole-response buffer.
It accepts a bounded `Content-Length` body or chunked transfer encoding, rejects
ambiguous lengths, other encodings, close-delimited bodies, and oversized
headers/body. Use a 32 KiB body limit for JSON and 512 KiB for chapter EPUBs.
The caller validates HTTP status and the artifact descriptor/hash before
committing any file.

`RequestLimits` provides a total and no-progress deadline and `CancelCheck` is
checked between socket operations. In this MicroLink revision,
the original `microlink_tcp_connect()` used blocking connect/retry and
`microlink_tcp_send()` could loop forever on a blocked send. The vendor patch
adds bounded/cancellable variants used by this adapter: connect uses short
nonblocking `select()` slices and send uses short socket timeouts. Both check
cancellation and a total timeout. The adapter limits connect to ten seconds
and submits at most 1 KiB per send call. Cancellation is observed within a
bounded socket slice; deadline expiry still never substitutes for worker
completion. Both the new and legacy connect APIs now fail closed if the VPN
source bind fails or no VPN address exists.

The build profile in `microlink_build_config.h` mirrors selected upstream
Kconfig values without overwriting firmware `sdkconfig.h`: 4 active peers, 16
cached peers, 64 KiB each for control-plane H2 and JSON input, enforced packet
filtering, the `crosspoint` device-name prefix, no fixed priority peer, and DERP
certificate verification. A tailnet map above those limits
must fail explicitly and preserve offline reading. The configuration requires
the framework certificate bundle; compilation fails if it is absent rather
than silently weakening relay verification. The peer cache is intentionally
small for the X4 Classic's 20 KiB NVS partition. The IDF component CMake file
also names config web server, OTA, cellular and extra IDF driver dependencies;
the PlatformIO library manifest omits cellular sources and disables those
feature macros. The selected pioarduino framework supplies the required
headers and symbols; the enabled firmware has been compiled and linked.
Stock builds must continue to exclude the optional source and data.

The downstream `x4c-serial` PlatformIO environment includes
`third_party/microlink` and defines `CROSSPOINT_SERIAL_READER`. Stock
environments exclude this library. Do not add the auth key, API token, or host
address to build flags.
Pass durable shelf mutation IDs through the optional operation ID argument; it
adds the bounded `X-Operation-ID` header expected by the host contract.
The current source is a vendor snapshot of the exact revision above, not a
general SDK dependency. Recheck the source filter, licenses and pin if updating
MicroLink.

Device qualification is pending. In particular, the build/API source audit
does not prove direct or DERP traffic, relay certificate validation, stop latency,
or repeated-cycle heap/NVS behavior on the actual X4 Classic.
