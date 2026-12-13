# NewSuperMarioBros2-X360

*English | [Português](LEIAME.md)*

An unofficial, native Xbox 360 port of **New Super Mario Bros. 2** (Nintendo 3DS), **in development**.

It isn't a 3DS emulator. The game is translated from your own copy into a native `.xex` that runs directly on the Xbox 360, with the console's own graphics, sound and controller. Both 3DS screens are shown side by side on the TV. Base version: the European release.

**Status:** it already plays well on a real Xbox 360. In my tests I played from a new game up to level 1-4 (the levels, the map, the tower and its boss) and the Coin Rush with the DLC packs. It runs at close to 60 fps most of the time, with a small hitch now and then. I'm still testing the rest of the game and polishing the details.

**No game data is or will be included:** no ROM, no game files, no DLC, no keys and no Nintendo assets. You need your own copy of the game. Never share the files the build produces: they contain code translated from the game. Please don't ask me for ROMs.

## Screenshots (real Xbox 360 hardware)

| | |
|---|---|
| ![World 1-2](screenshots/01-world-1-2-underground.jpg) | ![World 1 map](screenshots/02-world-1-map.jpg) |
| ![World 1-3](screenshots/03-world-1-3.jpg) | ![World 1 tower](screenshots/04-world-1-tower.jpg) |
| ![Tower boss](screenshots/05-tower-boss.jpg) | ![World 1-4](screenshots/06-world-1-4.jpg) |

## Building it yourself

**You need:**
- Windows with Visual Studio 2010 and the Xbox 360 SDK (XDK) installed (the `XEDK` environment variable set).
- Visual Studio 2022 Build Tools with the C++ workload (the recompiler is linked with it).
- Python 3.
- Your own dump of the European cartridge (`CTR-P-ABEP`, revision 0), decrypted, as a `.3ds` file.
- The [Clockwork](https://github.com/watchmakerers/clockwork) recompiler source, commit `3047d9e`, in `Reference/clockwork-3047d9e`:
  `git clone https://github.com/watchmakerers/clockwork Reference/clockwork-3047d9e`
  `git -C Reference/clockwork-3047d9e checkout 3047d9e`
- Optional, for the Coin Rush DLC: the DLC `.cia` from your own 3DS and your console's keys (`aes_keys.txt`, Citra format) in `3DS-AES-Keys/`.

**Steps** (from the repository folder):
1. Extract your cartridge: `python -I Tools\ctr_extract.py "<your dump>.3ds" --verify-romfs`
2. Get Rust and build the recompiler: `python -I Tools\fetch_rust.py` and then `python -I Tools\prepare_recomp.py`
3. Translate the game: `Tools\recomp\recomp.exe emit GameData\NSMB2-EUR Generated\nsmb2-eur-pc`
4. Prepare the code for the Xbox 360 compiler: `python -I Tools\xenon_postpass.py`
5. Make the system files the game asks for (Mii data and font, from free replacements): `powershell -ExecutionPolicy Bypass -File Tools\prepare_system.ps1`
6. Optional, DLC: `python -I Tools\dlc_decrypt.py "<your DLC>.cia"`
7. Build: `powershell -ExecutionPolicy Bypass -File Xbox360\build_xex.ps1 -Gen`
8. Put it all together: `powershell -ExecutionPolicy Bypass -File Xbox360\package_console.ps1`

The result is the `Builds\stage\NSMB2X360` folder. Copy it to the console (for example `Hdd1:\Games\NSMB2X360`) and start `default.xex` from your dashboard (Aurora, FSD...). Saves go to the `save` folder next to it. On the first run the game prepares its shaders in the `shadercache` folder, so it may hitch a bit until that's done.

`PC\build_pc.ps1` builds a PC version of the same runtime. I only use it for testing.

## Online (2 players)

The game's "Two Players" mode works between two Xbox 360 consoles, on the same network or over the internet. Put
`Online/nsmb2_online.txt` next to `default.xex`. Same network: nothing to set. Internet: one player forwards UDP port
47340 to their console, the other puts that player's public IP on the `parceiro=` line. Guide (in Portuguese):
`Online/TUTORIAL_ONLINE.txt`.

## Controls

- A, B, X, Y are the same as on the 3DS. LB/RB = L/R. Left stick = Circle Pad. D-pad. Start. Back = Select.
- Hold LT for touch mode (the cursor moves with the right stick, A taps). R3 switches the screen layout. Hold L3 to show the bottom screen full size.
- Back + Start for 2 seconds quits.

## Found a bug or a glitch? Please tell me

If something goes wrong (graphics, sound, a crash, a freeze, slowdown...), please open an [issue](../../issues/new/choose). It helps a lot to include the **`nsmb2.log`** file that the game writes next to `default.xex`, what you were doing, and a short video or photo if you can.

## Credits

- [Clockwork](https://github.com/watchmakerers/clockwork) by watchmakerers (MIT): the recompiler and the runtime this port is built on (license in `licenses/`)
- [New Super Mario Bros. 2 Recompiled](https://github.com/Okxmir/new-super-mario-bros-2-recompiled) by Okxmir (MIT): the PC port whose game fixes and preparation steps I adapted for the console (license in `licenses/`)
- [citra_system_archives](https://github.com/B3n30/citra_system_archives) by B3n30 (GPL-2.0): makes free replacements for the 3DS system files the game needs (Mii data and the shared font, made from the Montserrat and GNU Unifont fonts). `prepare_system.ps1` downloads it and runs it on your PC; nothing from it is included here
- Used as reference: [nsmb2-headers](https://github.com/SMBNext/nsmb2-headers) by SMBNext, [nsmb2-linux-recompiled](https://github.com/HassanB48/nsmb2-linux-recompiled) by HassanB48 and [Luigi's Mansion 2 Recompiled](https://github.com/Okxmir/luigis-mansion-2-recompiled) by Okxmir
- File formats from the public documentation on [3dbrew](https://www.3dbrew.org)
- Tested along the way with [Xenia](https://github.com/xenia-canary/xenia-canary) and Citra

New Super Mario Bros. 2, Mario and Nintendo 3DS are trademarks of Nintendo. This is an unofficial fan project, not affiliated with or endorsed by Nintendo.
