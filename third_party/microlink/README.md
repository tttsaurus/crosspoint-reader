# MicroLink vendor snapshot

Upstream: `https://github.com/CamM2325/microlink`

Pinned revision: `ebfd26ac770422f84492756efc298a11363d0f30`.

The source files are from `components/microlink/` at that revision. WireGuard
lwIP sources are included from the component's `components/wireguard_lwip/src`
directory. `library.json` selects the required source subset for the
downstream PlatformIO environment. MicroLink's MIT license and WireGuard's
BSD-3-Clause license are included separately.

Local patch: the public `microlink_tcp_connect_bounded()` and
`microlink_tcp_send_bounded()` entry points support cancellation and a total
timeout for finite reader requests. The existing TCP connect path now fails
closed if binding the source VPN address fails; this prevents a `100.64.0.0/10`
destination from escaping through a non-VPN default route. The old public TCP
entry points remain available. MicroLink PSRAM allocation helpers now fail
instead of falling back to internal RAM, and required Noise-registration
buffers propagate allocation failure instead of returning success with an
incomplete response. These changes are limited to `src/microlink.h`,
`src/ml_tcp.c`, `src/microlink_internal.h`, and `src/ml_coord.c`.

The source subset also includes `ml_at_validate.c`: initialization uses its
hostname validator even when cellular support is disabled. Do not update the pin or broaden the source filter without re-auditing
the component closure and licenses.
