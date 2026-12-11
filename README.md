# CoD4PS2

A native PlayStation 2 client for the multiplayer of *Call of Duty 4: Modern Warfare* (PC, version 1.7), written from scratch
in C for the PS2's own hardware. It joins a CoD4x server over the network adapter and plays the match there.

> **Unofficial fan project.** Not affiliated with, authorised or endorsed by Activision or Infinity Ward. *Call of Duty* is
> their trademark. This repository and its releases contain **no game data**: you need your own copy of the PC game, and
> the included converter prepares its files for the PS2 on your computer.

## Status

Early, playable, and rough in places. Version 0.0.11 is a public preview.

| Where | State |
|---|---|
| PlayStation 2 Slim | Boots, connects over Ethernet and plays on a CoD4x server. Tested by the maintainer on one console. |
| PCSX2 | The main development target. Performance figures in `docs/` are from the emulator unless stated otherwise. |
| Other PS2 models, HDD, disc | Not tested. |

**What works**

- All 20 stock multiplayer maps of version 1.7, textured, drawn by a custom VU1 microprogram
- Precalculated occlusion culling (what is behind walls is not drawn) and smooth lighting baked into the maps
- Movement with prediction: walk, sprint, jump, crouch, prone
- Weapons with first-person models, camouflage, reload animation, aiming, grenades, knife and sounds
- Other players, kill feed, scoreboard, hit markers, map rotation and automatic rejoin
- Main menu, Create a Class, ranks and unlocks, options, connect by IP address and a list of servers you have joined

**What is limited or missing**

- Only servers that allow unauthenticated clients can be joined (see [Server requirements](#server-requirements))
- Few character animations, simple effects, no lightmaps, no voice chat or music
- Frame rate varies with the map; large maps run at about 20 to 30 frames per second
- No mantle or ladder prediction

The full list is in [`docs/KNOWN_ISSUES.md`](docs/KNOWN_ISSUES.md).

## What you need

- A legitimate PC installation of *Call of Duty 4: Modern Warfare*, patched to 1.7
- A Windows 10 or 11 (64-bit) PC to convert the files
- A PlayStation 2 that can start homebrew, with a network adapter (built in on Slim models)
- A USB drive (FAT32 or exFAT) or MMCE device with about 300 MB free
- A CoD4x server you run, or whose owner has opened it to this client

## Installation

1. Download the latest release and unzip it into an empty folder.
2. Run `cod4ps2-convert.exe`. It looks for your game in the usual Steam library folders and asks for the folder if it
   cannot find it. Converting all maps takes about half an hour on a recent PC,
   mostly to work out what is hidden behind walls. It creates a `cod4ps2` folder next to the program. Your game folder is only read, never changed.
3. Copy `cod4ps2.elf` **and** the `cod4ps2` folder, side by side, to your USB drive or MMCE device.
4. Start `cod4ps2.elf` with a homebrew launcher such as wLaunchELF.
5. In the main menu choose **Connect to IP**, type your server's address and press START.

The converted files are derived from your copy of the game. Keep them to yourself; do not upload or share them.

Windows may warn about running an unsigned program. If you prefer, build the converter from source (below).

### Network settings

The PS2 asks your router for an address automatically (DHCP). If that does not work, for example behind some wireless
bridges, create `cod4ps2/server.txt` with two lines: your server, then a free address on your network, the subnet mask and
the router.

```text
203.0.113.10:28960
192.168.1.50 255.255.255.0 192.168.1.1
```

The addresses above are examples. If joining fails, the join screen shows the link state and how many network frames went
in and out, which helps to tell a cabling or bridge problem from a server one.

## Server requirements

CoD4x normally authenticates each client. This project does not imitate or work around that: it can only join a server
whose owner has switched authentication off.

```text
set sv_noauth "1"
set sv_pure "0"
```

Tested with CoD4x server 21.3. `sv_noauth` must be set on the startup command line (or in a configuration file that runs
before the server registers it; `server.cfg` is too late), see [`docs/TESTING_PCSX2.md`](docs/TESTING_PCSX2.md). A server
without authentication lets unofficial clients in, so consider who can reach it.

## Controls

| Pad | Action |
|---|---|
| Left stick / right stick | Move / look |
| R2 / L2 | Fire / aim down sights |
| R1 / L1 | Frag grenade / special grenade |
| Cross | Jump, stand |
| Circle | Crouch, hold for prone |
| Square | Reload, hold to use |
| Triangle | Switch weapon |
| L3 / R3 | Sprint and hold breath / knife |
| D-pad | Equipment and night vision |
| Select / Start | Scoreboard / menu |

The **Controls** menu (main menu and pause menu) changes:

- Look sensitivity: left/right, up/down and while aiming, each 1 to 10
- Inverted look and the look response (linear, smooth or precise)
- Dead zone of the move and look sticks, 0 to 40%, with a live readout of the sticks to set them by
- Southpaw sticks, and four button layouts: default, tactical, bumper jumper and swapped triggers
- Hold or toggle for aiming and for sprinting
- Vibration on or off

## Building from source

**PS2 program.** Install [PS2Build](https://ps2build.dev), then in the repository root:

```powershell
ps2build build
```

The result is `build/bin/cod4ps2.elf`. `scripts/run_pcsx2.ps1` starts it in PCSX2.

**Converter.** Install Rust (the version in `rust-toolchain.toml` is selected automatically):

```powershell
cargo build --release -p cod4ps2-convert
```

**Tests.** The desktop tests of the portable C code need MSVC and a converted Shipment, see
[`scripts/test_native.ps1`](scripts/test_native.ps1). Converter tests run with `cargo test -p cod4ps2-convert`; those that
need the game are skipped when it is not found.

The VU1 microprogram is committed in assembled form. After editing `src/renderer/vu1_world.vsm`, rebuild it with
`scripts/build_vu1.py`.

## Repository layout

| Path | Contents |
|---|---|
| `src/` | The PS2 program: renderer, network, simulation, UI, platform code |
| `tools/asset_converter/` | `cod4ps2-convert`, which turns your install into PS2 packs |
| `third_party/cod4-decomp/` | Unmodified asset-reading and simulation crates from cod4-decomp |
| `tests/` | Desktop tests |
| `docs/` | [Architecture](docs/ARCHITECTURE.md), [asset formats](docs/ASSET_FORMAT.md), [network protocol](docs/NETWORK_PROTOCOL.md), [memory budget](docs/MEMORY_BUDGET.md), [server setup](docs/SERVER_SETUP.md), [PS2 hardware](docs/PS2_HARDWARE.md), [performance](docs/PERFORMANCE.md), [porting plan](docs/PORTING_PLAN.md) |

## Credits

- [cod4-decomp](https://github.com/jeiang/cod4-decomp) (GPL-3.0-only): the asset readers used by the converter, and the
  behavioural reference that parts of the PS2 code were written from. See
  [`docs/SOURCE_REFERENCES.md`](docs/SOURCE_REFERENCES.md).
- [PS2SDK](https://github.com/ps2dev/ps2sdk) and [gsKit](https://github.com/ps2dev/gsKit) (AFL-2.0), including lwIP (BSD),
  which the released program is built with.
- [CoD4x](https://github.com/callofduty4x), consulted for facts about the network protocol; none of its code is used here.

## License

[GPL-3.0-only](LICENSE). The license covers this project's code, not the game or anything converted from it.
