# Setting up a CoD4x server for the PS2 client

This guide shows how to run a Call of Duty 4 server that CoD4PS2 can join. It covers what the client needs, how to start the server, how to open it to your network, and what to expect.

Status: written from the maintainer's tests with **CoD4x server 21.3 (build 1231) on Windows**, with the client in PCSX2 and on one PlayStation 2 Slim. Other CoD4x versions, Linux servers and public hosting were not tested.

## 1. What the PS2 client needs from a server

| Requirement | Why |
|---|---|
| A **CoD4x** dedicated server (21.3 tested) | The client speaks CoD4x's protocol. It does not join the original 1.7 dedicated server. |
| `sv_noauth 1` | CoD4x normally authenticates every client against its master servers. This project does not imitate or work around that: a server has to switch it off. |
| `sv_pure 0` | A pure server wants file checksums of the game's archives first. The PS2 client has none to send, and stays on "loading". |
| A stock map the converter has made | The PS2 loads its own converted files, not the game's. A map you have not converted is a map the PS2 cannot draw. |
| UDP reachable from the PS2 | The default port is 28960. |

Not supported: mods, custom maps, custom weapons and servers that insist on authentication. The client reads the game's own stock data only.

## 2. Security: read this before you switch authentication off

`sv_noauth 1` lets any client in without checking its identity or key. Keep such a server on your own network, or protect it with a password or a firewall rule that only lets your own console in. Do not put it on the open internet. This project does not provide a way to join other people's servers without their consent, and will not.

## 3. Get the files

1. Install **Call of Duty 4: Modern Warfare** on the PC that will host the server, patched to 1.7. The server reads the game's `main` and `zone` folders. Never publish or share these files.
2. Download the CoD4x server package for your system from the CoD4x project ([github.com/callofduty4x](https://github.com/callofduty4x)). Version 21.3 is the one tested.
3. Unpack it over, or beside, your game folder as that package's instructions say, so that `cod4x18_dedrun.exe` sits next to the game's `main` and `zone` folders.

## 4. Start the server

`sv_noauth` must be on the **startup command line**. `server.cfg` runs too late for it. From a terminal in the server folder:

```powershell
.\cod4x18_dedrun.exe +set dedicated 1 +set net_ip 192.168.1.20 +set net_port 28960 +set sv_noauth 1 +set sv_pure 0 +map mp_shipment
```

- Replace `192.168.1.20` with the PC's LAN address (`ipconfig`, the IPv4 line).
- `dedicated 1` is a LAN server that is not announced to the master list; `dedicated 2` announces it to the internet list. For a private server use 1.
- If a host does not let you edit the startup line, create `main/default_mp_controls.cfg` containing the single line `set sv_noauth "1"`. The server runs that file during start-up, before `sv_noauth` exists, so it takes effect. Keep `sv_pure 0` on the command line.

### A starting `server.cfg`

Put this in `main/server.cfg`. These are ordinary settings; none of them is special to the PS2 client:

```text
set sv_hostname "My PS2 Server"
set sv_maxclients 12
set g_gametype "war"
set scr_war_timelimit 10
set scr_war_scorelimit 0
set sv_pure "0"
```

Team Deathmatch (`war`) on `mp_shipment` is what has been tested. Other stock modes should work but were not tried.

## 5. Let the console reach it

1. **Windows Firewall:** allow the server on private networks when it asks, or add an inbound UDP rule for port 28960.
2. **Same network:** the console and the PC must be on one subnet, or the router must route between them.
3. **Playing from outside your network** needs a UDP port forward of 28960 to the server PC. Only do this with a password, a restricted source address or both. See section 2.

## 6. Point the PS2 at it

On the USB drive, next to `cod4ps2.elf`, the `cod4ps2` folder can hold a `server.txt`. One line is enough:

```text
192.168.1.20:28960
```

Then in the game choose **FIND GAME** and the top row (the server from `server.txt`), or **CONNECT TO IP** and type the address. The client picks a team by itself and opens CHOOSE CLASS; pick one with X to spawn. Servers you have joined are remembered in `servers.txt`.

If the console's network settings need to be fixed rather than automatic (some bridges), `server.txt` takes more lines; see the network section of the [README](../README.md).

## 7. Making it run well on a PS2

The console is far smaller than the PC that serves it. These settings keep it comfortable. They come from how the client works, not from measured limits.

| Setting | Advice | Reason |
|---|---|---|
| Players (`sv_maxclients`) | 8 to 12 | Every extra player adds to each snapshot, and the PS2 draws and decodes all of them. Larger matches were not tested on a console. |
| Message size | Prefer smaller matches | A message of 1300 bytes or more is sent in fragments, one per server frame, so a busy match's snapshots can arrive at a third of the rate. |
| Maps | The lighter stock maps | Heavy maps (Showdown, Overgrown) run at 20 to 30 frames per second on the maintainer's console and in PCSX2. See [PERFORMANCE.md](PERFORMANCE.md). |
| Bots | Few, or none | `bot_count` works only on the `cod4e-server` used for development. For CoD4x see section 8. |
| Restarts | Restart the client when you restart the server | A stale slot on the server can time the new connection out. |

## 8. Optional: bots with Bot Warfare

A match needs players to be worth testing. [Bot Warfare](https://github.com/ineedbots/iw3_bot_warfare) is a community mod for CoD4 that fills a server with computer-controlled players, and it supports CoD4x servers. It is a separate project with its own licence and maintainers; this project does not include or modify it.

**Status: reported working.** The maintainer has played CoD4PS2 on a CoD4x server running Bot Warfare. The steps below follow Bot Warfare's own instructions; versions, maps and the number of bots used in that test were not recorded here. If a setup does not work, run the plain server from section 4 to separate the mod from the rest.

1. Download the latest release from the [Bot Warfare repository](https://github.com/ineedbots/iw3_bot_warfare) and read its README. Use the files for **CoD4x servers** (the folder marked for adding to the root of the server).
2. Copy them into your CoD4x server folder so that the mod appears under `mods/`. The folder name differs between releases (`mp_bots` in the current CoD4x one, `bots` in older ones): use the name your release has.
3. Add the mod to the start-up line:

```powershell
.\cod4x18_dedrun.exe +set dedicated 1 +set net_ip 192.168.1.20 +set net_port 28960 +set sv_noauth 1 +set sv_pure 0 +set fs_game "mods/mp_bots" +map mp_shipment
```

4. Useful settings (in the mod's own config or `server.cfg`; the full list is in its README):

| Setting | Meaning |
|---|---|
| `bots_main` | Turns the bot logic on. |
| `bots_skill_min` / `bots_skill_max` | Difficulty range of the bots. |
| `bots_main_firstIsHost 0` | The first player to join is host by default, with access to the in-game bot menu. Set this to 0 on any server others can reach. |

Keep the number of bots plus players inside the `sv_maxclients` you chose in section 7. Every bot is another player in each snapshot sent to the console, so fewer bots keep the PS2 smoother.

## 9. If it will not join

| What you see | Likely cause |
|---|---|
| Stays on "loading" after connecting | `sv_pure` is not 0, or `sv_noauth` was set too late (use the command line). |
| Dropped with an authorization timeout | `sv_noauth` is not on. Check the start-up line, not `server.cfg`. |
| "Unpure client detected" | `sv_pure` is not 0. |
| Cannot find the server | Wrong address, a firewall blocking UDP 28960, or the console on another subnet. |
| Joins but players look like red markers | The `players` file for that map was not converted. Run the converter's `players` step for it. |
| Joins but nothing moves | The converted map files are missing or are from an older converter. Convert again. |

Protocol details, for the curious or for server authors, are in [NETWORK_PROTOCOL.md](NETWORK_PROTOCOL.md) and [TESTING_PCSX2.md](TESTING_PCSX2.md).
