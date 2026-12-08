# Network protocol

**Status:** protocol layer ported to portable C and unit-tested on the desktop; **no network transport exists on the PS2 yet and nothing
has been run against a server.**

Plan: speak cod4-decomp's native protocol (`crates/net`, `oob::PROTOCOL = 28` at pinned rev c468876) against a pinned `cod4e-server`.
Not wire-compatible with CoD4x/original CoD4; the transport will sit behind a backend interface so a legacy backend can be added later.

## Done (verified on the desktop only)
- `src/network/netchan.{c,h}`: sequenced channel (u32 LE sequence, fragment bit, 1200-byte fragments, trailing empty fragment on exact
  multiples, wrap-safe ordering, stale/duplicate drop, out-of-order reassembly, caller-owned 64 KiB reassembly buffer, no allocation).
- `src/network/conn.{c,h}`: client handshake state machine (getchallenge, connect, connected, resend/timeout/dead-server handling), transport-agnostic, tested in `tests/network/test_conn.c` against a scripted in-process server.
- `src/network/oob.{c,h}`: client subset of the out-of-band packets: encode getchallenge / connect / getinfo / disconnect, parse
  challengeResponse / connectResponse / infoResponse / error. Truncated input is handled without overruns.
- `tests/network/test_net.c` (in `scripts/test_native.ps1`): mirrors the Rust netchan unit tests and checks encoded bytes against the
  format strings in oob.rs. **Caveat:** the expected bytes were derived by reading the Rust source, not by running the Rust crate or a
  real server, so interoperability is unverified.

## Not done
- Rcon / print / getfile / filechunk / manifest / master OOB packets; the snapshot, usercmd and reliable-command layers above netchan.
- PS2 transport: NETMAN + smap + lwIP, non-blocking UDP, bounded per-frame work, validated parsing.
- Connection state machine (getchallenge -> connect -> connectResponse -> netchan) and a loopback test against the Rust server.

## PS2 transport (implemented 2026-12-06; PCSX2 only, not tested on hardware or against a real server)

`src/platform/net_udp.{h,c}`: embeds `dev9`, `netman` and `smap` through `embed_irx`, loads them with `SifExecModuleBuffer` after `sbv_patch_enable_lmb()` (the BIOS loader refuses buffer loads without it; without the patch the calls return success-looking ids and nothing loads), then `NetManInit`, `ps2ipInit`, a non-blocking lwIP UDP socket and one DHCP poll per second. `main.c` drives `conn_update` / `conn_receive` once per frame (at most 4 datagrams) and the overlay shows `NET <ip> -> <server> | CONN <state>`.

Configuration is the optional file `cod4ps2/server.txt` next to the data (git-ignored `build/bin`): line 1 `a.b.c.d[:port]` is the server, an optional line 2 `ip mask gateway` selects a static address instead of DHCP.

Observed in PCSX2 with a PCAP-bridged Wi-Fi adapter (2026-12-06): modules load, SMAP comes up, DHCP never completed (the Wi-Fi bridge does not pass the PS2's own MAC; with and without "Intercept DHCP"), a static address works, the socket opens, the handshake is sent and the connection state goes to FAILED after the 10 s timeout because no server was listening. Not yet verified: that the datagrams reach a real server, a completed handshake, and anything on real hardware.

Local loopback check (PCSX2, 2026-12-06, emulator only): with PCSX2's network set to **Sockets** mode the PS2 got `192.0.2.100` by DHCP and reached a Python UDP stand-in on the PC (`10.0.0.24:28960`). The stand-in saw `getchallenge`, answered `challengeResponse 12345`, and the client then sent `connect 12345 28 <qport> 0 "CoD4PS2" ""` and repeated it every 2 s, as `conn.c` specifies. This shows the transport and the handshake sequence run on the PS2 side; it does not show that a real `cod4e-server` accepts the packets (not run). A PCAP-bridged adapter cannot reach the PC that hosts the emulator (frames sent through the bridge are not looped back to the host's own IP), so a server on the same PC needs Sockets mode, or the server on another machine.

Real server check (PCSX2 in Sockets mode, 2026-12-06, emulator only): `cod4e-server` (built from `references/cod4-decomp` into `build/rust-target-server`, run with `--install <CoD4 dir> +set sv_pure 0 +map mp_shipment`) accepted the PS2 client: `client connected client=0 name=CoD4PS2`, and the overlay showed `CONN CONNECTED`. With `sv_pure` on the server refuses the connect ("Unpure client detected"), because the client sends no IWD checksums (the pure field is 0). About 45 s later the server dropped the client with `reason="timed out"`: after the handshake the client sends no netchan traffic yet (no keepalive/usercmds, no gamestate acknowledgement), and the server's gamestate messages are received but not interpreted. Next: parse the server's gamestate stream and send the client messages (acknowledgement, usercmds) that keep the slot alive.

Keep-alive (2026-12-06, PCSX2 Sockets mode, real `cod4e-server` with `sv_pure 0`): `src/network/session.{c,h}` implements the client message and the reliable part of the server message of `net::session` (bit order, `uvar`, byte-aligned strings). It is checked byte for byte against the real crate: `tests/network/test_session.c` holds datagrams produced by `ClientLink::send` / `ServerLink::send` (generated with a throwaway crate in `build/nettest`, which depends on the reference crate by path and writes nothing into `references/`). On the PS2 side `main.c` sends a client message every 50 ms once connected (qport, reliable ack, snapshot ack 0, no usercmds) and takes/acknowledges the server's reliable commands. Result: the client stayed connected for the 70 s observed (the server log shows no timeout; before this the server dropped it after ~45 s) with 1005 server messages and 111 reliable commands taken, at 59.9 fps. Not done: snapshots are not decoded (so the server sends full snapshots every time), no usercmds are sent (the player does not exist in the server's world), and the reliable commands are not acted on (e.g. `map`). Not verified on real hardware.

Snapshot header + player state (2026-12-06): `session.c` decodes the snapshot number, server time and the `PlayerState` field table (`src/network/ps_fields.h`, generated from `crates/net/src/ps.rs`, 122 fields) of full snapshots (delta 0; the client acknowledges snapshot 0, so the server never sends a delta). Verified byte-exact against `ServerLink::send` output (`tests/network/test_session.c`: server time, origin, velocity, view angles, health, command time) and live in PCSX2 against the real server: 650 snapshots decoded, 0 malformed, overlay `SNAP <n> OK <n> BAD 0 HP 0 POS 652 -556 344` (health 0 and a fixed position because no usercmds are sent yet, so the client is not spawned). Not decoded yet: weapon inventory, entities, actors, hud elements, objectives, follow info (these sit after the player state in the same message), so delta snapshots (ack > 0) are not possible yet; reliable commands are received but not acted on; no usercmds are sent.

Client reliable commands and usercmds (2026-12-06): `session_command` / `session_push_cmd` / `session_build` write the client's reliable block (with the server's acknowledgement of it) and the newest 3 usercmds as net::usercmd deltas (20-field table, ivar time delta). Byte-exact against `ClientLink::send` (two commands, four pushed usercmds; `tests/network/test_session.c`). Live (PCSX2 Sockets mode, real server, 2026-12-06): `main.c` sends `statsdone` after the first snapshot and, every 50 ms, a usercmd with the server's own view angles, the left stick as `forwardmove`/`rightmove` and the server time estimated from the newest snapshot; the server accepted them (no warnings in its log, the client stayed connected, the server's reliable commands such as `cs "11" "619770"` keep arriving and show on the overlay). The player did not spawn: health stayed 0 and the position stayed at the spectator point (652 -556 344). What the server needs to begin the client (its `begin_waits` / `statsdone` handling, `menuresponse` for team and class, which it expects as `mr <server_id> <menu> <response>`) has not been worked out; no input is steered by the pad's right stick or buttons, and the local camera still runs on the tour, not on the server position.

## Joining a game (observed 2026-12-06; PCSX2 Sockets mode against a local cod4e-server, not hardware)

- The server flags the client begun after `statsdone` (or the stats wait timeout) and sends `openmenu "team_marinesopfor" "1"`.
- Client commands are sent as `mr <sv_serverid> <menu> <response>` (the server also accepts `menuresponse`, but only `mr`, `team`, `score`, `statsync`, `statsdone` and `disconnect` skip flood protection; a `menuresponse` right after another command is dropped).
- `sv_serverid` is read from the `cs` command that carries configstring 1: its text is `...sv_serverid` then a run of backslashes (the command escapes the separator, so the digits follow two 0x5c bytes) and the number.
- Team: `mr <id> team_marinesopfor autoassign`. The server answers `closemenu`, `openmenu "changeclass_marines"`.
- Class: the script compares against the menu `changeclass` and a class-map key, so send `mr <id> changeclass assault_mp` (not the `changeclass_marines` popup name).
- After that the snapshot player state shows HP 100 and a spawn origin; 1273 snapshots decoded with 0 bad in PCSX2.

## Snapshot after the player state (decoded 2026-12-06; PCSX2 only)

Full snapshots (delta 0): player state, then the inventory as sparse (gap uvar, ivar delta) pairs ended by gap 0, then the entity list and the actor list. Each list is (gap uvar, removal bit, delta) entries ended by gap 0; the delta is a 7-bit field count then, per field, a changed bit and a value over a 74-field table: etype 4 bits, origin and launch point 22-bit fixed (step 1/16), velocity 17-bit fixed (step 1/4), angles 16-bit (360/65536), the rest plain bit widths (`session.c` `ent_field`). The HUD, objectives and follow sections after the actors are not decoded yet. Against a local server 812 snapshots decoded with 0 bad; the entity list held 2 entries, one of them our own player.

The rest of the snapshot (decoded 2026-12-06; PCSX2 only): the HUD list is (gap uvar, removal bit, delta) entries over a 39-field table with a 6-bit count (floats use the 13-bit small-int shortcut or 32 bits; the widths are in `session.c` `read_hud_list`), then 16 objectives (a changed bit, then a 3-bit count over 6 fields: state 2 bits, three 22-bit fixed origins, entity 10 bits, icon 10 bits), then a follow flag with five uvars when set. 908 snapshots parsed to the end with 0 bad against a server with 6 bots (17 HUD elements, no active objectives in Shipment TDM).

## CoD4x master list and server info (observed 2026-12-07 from this PC and PCSX2; the client no longer fetches the list)

- Master: TCP port 20810 (`cod4master.cod4x.ovh`, `cod4master.ax-servers.hu`); send `\xff\xff\xff\xffgetservers 21 full empty` with a terminating zero. Reply: `getserversResponse`, then per server a backslash, four zero bytes and (type 4 = IPv4 or 5 = IPv6, address, big-endian port) groups, ending with `\EOF`.
- Info: UDP `\xff\xff\xff\xffgetinfo <word>`, reply `infoResponse` with backslash-separated keys (`hostname`, `mapname`, `gametype`, `clients`, `sv_maxclients`, `pswrd`, `mod`, `game`, `hc`, `shortversion`, `protocol`). CoD4x reports `protocol 6`, `shortversion x21`.
- Joining such a server is implemented only up to the game state (below).

## Joining CoD4x (probed 2026-12-07 with `tools/cod4x_probe.py` against a private 21.2 server; the 21.2 results are from the desktop probe)

1. `getchallenge 0 "<guid>"` -> `challengeResponse <challenge> <n> 0 xproto 18`.
2. `connect "<userinfo>"` with `protocol 21`, `challenge`, `qport`, `name`, `xver` -> `connectResponse`. The probe identifies itself as `xver CoD4PS2` and sends no key-derived guid.
3. Reliable channel, both ways: packet = u32 0xfffffff0, u16 qport, i32 fragment number (-1: acknowledge only), i32 acknowledge, u8 flags, u8 selective-ack count and that many u16 pairs, u16 window, u16 length, data. The joined fragments hold messages: i32 length, i32 command, body.
4. The server asks for Steam authorisation (command 8) and stats (command 9). The probe answers "no Steam" and "no stats", as the CoD4x client does in those cases; the server logs both.
5. **The server then drops the client: "Authorization failed to complete within the timeout limit."** No game state is sent. Same result with `sv_authorizemode 0`.

### With `sv_noauth 1` (21.3, build 1231, 2026-12-07, private server on this PC)

Steps 1 to 3 are the same. No command 8 arrives; the server sends command 9 (stats), and after the probe answers it, command 1 (the game state, 48,849 bytes in 42 fragments on `mp_shipment`). The probe does not decode it. Without `sv_noauth` the same build sends command 8 and disconnects. `getinfo`, `getstatus` and `challengeResponse` look the same either way.

### In the PS2 client (`src/network/cod4x.c`, 2026-12-07)

- `conn.c` sees `xproto` after the challenge number and hands over. The connect line sends `protocol 21`, `challenge`, `qport`, `name`, `xver CoD4PS2`, `rate 25000`, `snaps 20`.
- After `connectResponse` the client sends an empty netchan packet every 100 ms (u32 sequence, u16 qport, four zero i32). Its server id of 0 does not match the level, which makes the server send the game state.
- Reliable fragments are taken in order only; others are left for the server to send again. Command 9 (stats) is answered with length 5, command 9, byte 0. Command 8 (authorisation) ends the join without an answer.
- Game state (command 1) body: u8 1, i32 command sequence, u8 2, i32 count, then count times (i32 index, zero-ended string); then entity baselines (operation 3) and client names (operation 11), u8 7, and as the last 16 bytes i32 config data sequence, i32 client number, i32 checksum feed, i32 0. Configstring 0 is the server info, 1 the system info (`sv_serverid`); there are up to 4883.
- After the game state the client acknowledges it and goes on to netchan messages (below).

### Netchan messages and disconnect (2026-12-07, desktop and PCSX2)

- Compression: a static Huffman code over bytes, built from 256 frequencies held in `iw3mp.exe` plus an unused zero-weight escape leaf. The lighter node of each pair is the 0 branch; among equal weights the lower byte goes first, except that 205 goes before 155. Bits are sent first-bit-lowest. All 256 codes match the reference server's table.
- Server to client: i32 sequence (top bit: fragment, then i32 start and u16 length; a 1300-byte fragment means more follow). The joined data is i32 last client command the server has, then the compressed operations, XOR-ed with the low byte of `challenge ^ sequence` (more generally mixed with that client command's text; empty while we have sent none).
- Operations: 0 nop; 4 server command (i32 number, string); 11 client info changed (i32 config data number, u8 client, name, clan tag); 7 end. Others end the reading of that message.
- Client to server: i32 sequence, u16 qport, i32 server id, i32 newest message sequence, i32 newest server command number, i32 config data number, then compressed operations XOR-ed with a key starting at the low byte of `challenge ^ server id ^ message sequence` and mixed with the text of that server command.
- Client operations are 3 bits each: 2 = command (then i32 number, string), 3 = end. In one command message both share the first byte (`0x1a`); an empty message is the byte `0x03`.
- The client acknowledges every 100 ms. With a correct server id and no user command it stays "primed" (connected, loading) and does not time out. `disconnect` sent as a client command frees the slot at once (sent three times).
- A new level arrives as another reliable game state; command numbers carry on.
- A server on the local network sends a message to a loading client every frame (20 a second seen).

### The match (`src/network/x4game.c`, 2026-12-07, desktop and PCSX2)

- Bit packing: whole bytes are read in order from the stream; single bits come from the last byte taken for bits.
- Needs `sv_pure 0`. A pure server expects the client's file checksums first; none are sent.
- Client operations: 2 = command (as above); 0 = movement, next snapshot as a delta on the acknowledged message; 1 = movement, next snapshot whole (both: u8 count 1, one keyed user command, four zero i32); 3 = end. The client sends 0 only while it still holds the snapshot of that message. The movement key is checksum feed ^ newest message sequence ^ a hash of the first 32 characters of the acknowledged server command. Sent with each new command (every frame), or repeated after 33 ms.
- Snapshot (operation 6): i32 time, u8 delta (0 = whole; else against the snapshot of the message that many before), u8 flags, player state with stats, ammo, clips, objectives, HUD elements and weapon models, then entities (number-coded, 1023 ends; fields as differences from the baseline, the table chosen by entity type), then clients.
- Delta rules: what is not mentioned is as in the base (entities and clients are merged by number; removals are explicit). Player fields, stats, ammo, clips, objectives and HUD elements (by position in their list) carry over. Player fields with hint 3 (origin, velocity) are sent coded against zero. An entity new to the snapshot is coded against its baseline.
- A message of 1300 bytes or more is sent as fragments, one per server frame: whole snapshots of a busy match arrive at a third of the rate.
- Field order and widths come from `netfields.tbl`, made from the user's `iw3mp.exe`.
- Server commands used: `d <index> <value>` (configstring), `t <number>` (open menu; names are configstrings 1970..2001). A menu answer is `mr <server id> <menu number> <response>`.
- Weapons are numbered by the server's list (configstring 2258) and translated to this client's numbers by name (`weapons.nam`). Player names come in operation 11, not in snapshots.
- Player stats: the answer to reliable command 9 is length 8201, command 9, u8 2, i32 8192, then the 8192-byte stat block encrypted with AES-128-CBC (key: the challenge number four times, little-endian; fixed IV `4f1162eb44619966a4cf4173991255b9`), sent in 1024-byte pieces. A "none" answer is accepted by the server but leaves the class stats empty.

### CoD4x: kills, scores and movement

- A kill is an entity of type 17 + 66 (the obituary event) that stays for several snapshots: other entity number = victim, attacker entity number = killer (1022: the world), parameter = weapon, or with bit 7 set the means of death (7 melee, 8 headshot).
- The client sends `score`; the server answers `b <rows> <axis score> <allies score> <limit>` and per row `<client> <score> <ping> <deaths> <icon> <kills> <assists>`. It also sends it unasked, for example on death.
- Movement is four bits (forward, back, right, left); the server reads each as 127.
