# nsmb2-fast-relay

A small, open-source room relay for New Super Mario Bros. 2 that is compatible
with the Azahar room protocol (network version 4) and the stock 3DS Link
1.1.5 plugin. It keeps the room handshake and control traffic reliable, but
forwards NSMB2 game broadcast traffic (beacons and SecureData frames) as plain
unreliable UDP so a lost Wi-Fi frame does not hold up the frames behind it.

## Why

The Azahar room server re-sends every `IdWifiPacket` with ENet's reliable flag,
even for game data the 3DS Link plugin already sent as unreliable. On a lossy
console Wi-Fi link, one lost frame blocks later frames until ENet retransmits
it, which makes NSMB2's lockstep game slow down.

The 3DS Link plugin already supports `radio_like=2`, which delivers room frames
out of order instead of waiting for a missing sequence number. This relay
removes the remaining reliable-delivery bottleneck on the server side:

- Broadcast `SecureData` (EtherType `0x876D`) and beacon frames are forwarded
  with `ENET_PACKET_FLAG_UNSEQUENCED | ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT`
  and flushed immediately.
- Handshake, authentication, EAPoL, node map and unicast frames stay reliable,
  as before.
- `--reliable-data` restores the old all-reliable behavior for A/B comparison.

## Safety

This project only runs a relay server on a PC or VPS. It does not install or
change any sysmodule, kernel, or firmware component, and it does not touch ROMs
or game files. The console continues to run the stock 3DS Link 1.1.5 plugin
through Luma's Plugin Loader, so the risk profile on the console is the same as
already using 3DS Link.

## Build and test

Requirements: a C++17 compiler (`g++`), `make`, and a POSIX system. ENet is
vendored under `third_party/enet` (MIT), so no system ENet package is needed.

```sh
make          # builds build/fast-relay and the test binaries
make test     # runs test_protocol, test_server and test_options
```

The tests are host-side only: protocol codec checks, loopback ENet clients
against the room server, and CLI option parsing. They do not exercise real
3DS consoles; real-console verification is a separate manual step on your VPS
and consoles.

## Usage

```sh
./build/fast-relay --help
./build/fast-relay --version
./build/fast-relay --bind 0.0.0.0 --port 24872 \
  --name "NSMB2 Fast Relay" --password-file /path/to/room-password --slots 2 --verbose
```

Options:

| Option | Description | Default |
|---|---|---|
| `--bind ADDR` | UDP address to listen on | `0.0.0.0` |
| `--port N` | UDP port, 1..65535 | `24872` |
| `--password STR` | Room password (visible in process arguments) | empty (none) |
| `--password-file PATH` | Read room password from a file (max 4096 bytes, trailing CR/LF stripped; exclusive with `--password`) | |
| `--name STR` | Room name | `NSMB2 Fast Relay` |
| `--slots N` | Maximum room members, 2..16 | `8` |
| `--reliable-data` | Forward all game data reliably (A/B baseline) | off (fast mode) |
| `--verbose` | Log connection, join and leave events and print stats every 10 s | off |
| `--help` | Print usage and exit | |
| `--version` | Print version and exit | |

On startup the server prints the bound address, actual port, room name, slot
count and mode (`fast` or `reliable-data`). With `--verbose` it prints a stats
line every 10 seconds while running. On `SIGINT` or `SIGTERM` it sends
`IdCloseRoom` reliably to joined members, stops cleanly and prints a final stats
line.

Stats fields:

- `joins` / `leaves`: successful joins and joined-member disconnects.
- `wifi_rx`: valid `IdWifiPacket` frames received from joined members
  (includes frames with no recipients and unknown-destination unicasts).
- `wifi_fast` / `wifi_reliable`: frames forwarded on the fast (unreliable) or
  reliable path, counted **once per received frame**, not per recipient copy.
  Frames with no recipients and unknown-destination unicasts are counted in
  `wifi_rx` only.
- `wifi_unknown_dest`: unicast frames addressed to a MAC that is not a joined
  member (not forwarded).

## Deploying on a VPS

Open UDP port `24872` (or whichever `--port` you choose) in the VPS firewall
and any cloud security group, for example:

```sh
sudo ufw allow 24872/udp
```

Keep the password in a mode-600 file instead of on the command line, so it is
not visible in `ps`:

```sh
install -d -m 700 ~/.config/fast-relay
printf '%s\n' 'secret' > ~/.config/fast-relay/password
chmod 600 ~/.config/fast-relay/password
```

Then run the binary directly, or build and run the container image (the image
runs as a non-root user; mount the password file read-only and run with the
host UID so it can read the 600 file):

```sh
docker build -t nsmb2-fast-relay .
docker run -d --name fast-relay --restart unless-stopped \
  --user "$(id -u):$(id -g)" \
  --read-only --cap-drop=ALL --security-opt no-new-privileges:true \
  --memory=64m --pids-limit=64 --cpus=0.5 \
  -p 24872:24872/udp \
  -v "$HOME/.config/fast-relay/password:/run/secrets/room-password:ro" \
  nsmb2-fast-relay \
  --name "NSMB2 Fast Relay" --password-file /run/secrets/room-password --slots 2
```

The Makefile builds with stack protector, `_FORTIFY_SOURCE=2`, PIE, RELRO and
`BIND_NOW`. The relay itself has no file-write, shell or outbound-network code;
keeping the room password out of argv, limiting the container and using a
strong password are the main operational precautions.

Use `--verbose` while verifying connectivity; leave it off for normal play.
Clients must be able to reach the VPS's public IP on UDP `24872`; there is no
TCP fallback.

## 3DS Link 1.1.5 settings

Use the stock 3DS Link 1.1.5 plugin on both consoles (no modified plugin is
required for Phase 1). In the 3DS Link configuration
(`SD:/3ds/3DSLink/AzaharLink.ini`, or through the 3DS Link settings app), point
the console at the VPS and enable out-of-order room frame delivery:

```ini
host=<VPS public IP>
port=24872
password=<same password passed to fast-relay>
radio_like=2
debug=0
```

- `radio_like=2` lets the plugin deliver frames out of order instead of
  blocking on a missing sequence number. `radio_like=1` does not.
- `debug=0` disables debug logging on the console.
- The password must match the server's `--password` (or be empty if the server
  has no password).

## A/B testing with `--reliable-data`

Run once in the default fast mode and once with `--reliable-data` on the same
VPS/consoles. With `--reliable-data`, every `IdWifiPacket` is forwarded
reliably, matching the old Azahar behavior. Compare the 3DS Link/game logs,
frame rate and stalls:

- Fast mode smooth, `--reliable-data` stalling: head-of-line blocking was the
  problem, and the fast path addresses it.
- Both modes similar: look at round-trip time or Wi-Fi loss instead; if RTT is
  above NSMB2's lockstep tolerance, transport changes alone will not fix it.

## Limitations

- Minimal room server: it implements the room protocol v4 subset needed for
  NSMB2 (join, room info, game info, Wi-Fi packet forwarding and join errors).
  It has no chat, moderation/ban tools, public lobby listing or Azahar UI.
- Phase 2 (a forked 3DS Link plugin with NSMB2-specific fast mode, broadcast
  deduplication and diagnostics) is not included; this repository is the Phase
  1 server for stock 3DS Link.
- If the network RTT itself exceeds NSMB2's lockstep tolerance, no transport
  change can fix it; lowering RTT (better route/city or direct connection) or
  a Phase 3 game netcode patch would be required.
- Server tests are host-side only. Real-console behavior has not been verified
  by this repository's automated tests.

## License and credits

- This project is licensed under GPL-2.0-or-later; see `LICENSE`.
- Vendored ENet in `third_party/enet` is MIT licensed (Lee Salzman); see
  `third_party/enet/LICENSE`.
- Room protocol compatibility is based on the Azahar room protocol version 4
  and the 3DS Link plugin (GPL-2.0-or-later). New Super Mario Bros. 2 is not
  included or distributed by this project.
