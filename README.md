# Learn with Pokémon: Typing Adventure — Native PC Recompilation (Linux & Windows)

A native static recompilation of *Learn with Pokémon: Typing Adventure* (**Europe / GameCode `UZPP`**) for **Linux** and **Windows** that lets you play with **any standard PC keyboard** (no Bluetooth Nintendo Wireless Keyboard peripheral, no emulator, and no external Lua script required).

Currently, the only way to play this game is to either buy the original with the keyboard it came with, buy the game card and hope your own wireless keyboard is compatible with your DS, or use a .lua script with the Desmume DS emulator.

This recompilation is designed to make this game much easier to play by turning it into a native PC game. This has been tested from beginning to end on a Linux computer. It has not been tested on windows yet.

Note that this is vibe-coded, so you may want to stay away if that bothers you. If not, enjoy!

> **Legal Notice:** This repository contains **only** the recompiler, hardware runtime, and build scripts. It does **not** include the Nintendo DS ROM, extracted binaries, recompiled game code, or any copyrighted Nintendo / The Pokémon Company / Genius Sonority assets. You must provide your own legally dumped **Europe (`UZPP`)** `.nds` ROM to build and play.

## Requirements

- A legally dumped **Europe (`UZPP`)** ROM of *Learn with Pokémon: Typing Adventure* (`.nds`).

### Linux
- `python3`, `gcc`, `g++`, `SDL2`, and OpenGL development headers:
  - **Ubuntu / Debian:**
    ```bash
    sudo apt install build-essential python3 libsdl2-dev libgl-dev
    ```
  - **Fedora:**
    ```bash
    sudo dnf install gcc gcc-c++ python3 SDL2-devel mesa-libGL-devel
    ```
  - **Arch Linux:**
    ```bash
    sudo pacman -S base-devel python sdl2 mesa
    ```

### Windows
- **Python 3** ([python.org](https://www.python.org/downloads/) — check *"Add Python to PATH"*).
- **MinGW-w64 GCC/G++** (64-bit) in `PATH`, via either:
  - **WinLibs** ([winlibs.com](https://winlibs.com/) — extract and add `mingw64\bin` to `PATH`), or
  - **MSYS2** ([msys2.org](https://www.msys2.org/) — install `mingw-w64-x86_64-gcc` and run from the MSYS2 MinGW64 shell).

---

## How to Build & Run

Download the repository, then follow either the Linux steps or Windows steps depending on your operating system.

### Linux
1. Place your Europe (`UZPP`) `.nds` ROM into this folder (any filename works — it is auto-detected by its `UZPP` header).
2. Run the Linux builder:
   ```bash
   ./build_linux.sh
   ```
   *(Or pass a ROM path explicitly: `./build_linux.sh /path/to/your_rom.nds`)*
3. Launch the game:
   ```bash
   ./build/pokemon_typing_adventure
   ```

### Windows
1. Place your Europe (`UZPP`) `.nds` ROM into this folder (any filename works — it is auto-detected by its `UZPP` header).
2. Double-click **`build_windows.bat`** (or run `build_windows.bat path\to\your_rom.nds` from Command Prompt / PowerShell).
3. Launch the game:
   ```bat
   build\pokemon_typing_adventure.exe
   ```
---

## Default Controls

| Action | PC Input |
| :--- | :--- |
| **Typing (Letters, Numbers, Symbols)** | Any PC keyboard layout |
| **DS `HOME` Key** | `Esc`, `Home`, `Super/Win` *(rebindable in `F1` → Controls)* |
| **DS `Fn` Key** | `F2`–`F9`, `F12`, `Delete`, `Insert`, `Menu`, laptop `Fn` *(rebindable)* |
| **Pound (`£`) / Euro (`€`)** | `Right Ctrl` / `End` *(rebindable; UK/EU keyboards also work natively)* |
| **Left / Right Shift** | `Left Shift` / `Right Shift` |
| **Control / Alt / AltGr** | `Left Ctrl` / `Left Alt` / `Right Alt` |
| **DS Touch Screen** | Left-click / drag on the bottom screen |
| **Settings Menu** | `F1` |
| **Toggle Fullscreen** | `F11` or `Alt + Enter` |

In the settings menu, you can toggle fullscreen, integer scaling, and the level of voice acting during levels (if you get tired of hearing "Sharp and speedy!" over and over again).

---

## Credits & Licenses

- Uses **Dear ImGui** (MIT License) for the in-game `F1` Settings & Controls menu.
- Uses **Mario Kart DS Recompiled** as a base for learning how to recompile DS games.
- Uses **Google Antigravity** to code the project
