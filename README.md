# W:A Port: Worms Armageddon 3.8.1 on Android

An unofficial port of **Worms Armageddon 3.8.1** (the Steam release) to Android phones.
It is not an emulator and not a remake: the code of the game's own `WA.exe` is translated
ahead of time into native ARM64 code, which runs on a small Windows layer written for this
port on top of SDL3. It is the same game, which is meant to let it play **LAN and WormNET
games against PC players** on 3.8.1 (see [Playing with PC players](#playing-with-pc-players)
for how far that is checked).

> **You need your own copy of the game.** The app contains no game files. On its first start
> it asks for your Worms Armageddon folder, copied from your PC.

## What works

- The game on the phone: intro, menus, quick matches against the computer, training,
  multiplayer menus, map editor, sound and music.
- Wi-Fi LAN and WormNET (the original game's online lobby).
- Touch controls made for a phone (see [Controls](#controls)).
- A keyboard button in the menus for team names, chat and the game's secret codes.

## What you need

- An Android phone with **Android 10 or newer** and a **64-bit ARM** processor (arm64-v8a:
  nearly every phone from the last several years).
- **Worms Armageddon on Steam**, updated to **3.8.1** (Steam's current version). The port
  runs code translated from that exact `WA.exe`, so the app checks it (SHA-256) and refuses
  any other one: other releases, or a `WA.exe` changed by a patch or mod.
- About **600 MB** of free space for the game's files, plus the app (about 25 MB).

## Install

1. Download `WA-Port-<version>.apk` from the
   [Releases](https://github.com/Nakamizake/Worms-Armaggedon-Android-Port/releases) page.
2. On your PC, open the game's folder: in Steam, right-click **Worms Armageddon** >
   **Manage** > **Browse local files**.
3. Copy that whole folder to your phone, in either of these ways:
   - **As a folder**: plug the phone in with a USB cable and copy the folder into the phone's
     `Download` folder.
   - **As a .zip**: right-click the folder > **Send to** > **Compressed (zipped) folder**, then
     get the .zip onto the phone any way you like (cable, cloud drive...).
4. Install the APK on the phone (Android asks once to allow installs from this source).
5. Open **W:A Port** and tap **Choose the game folder** (pick the `Worms Armageddon` folder
   itself: Android does not let apps pick the whole `Download` folder) or **Choose a .zip of
   the game**.
6. Wait for the copy (a few minutes). The game starts by itself, and from then on the app
   opens straight into the game. You can delete the copy you made in step 3.

Your teams and their stats (the folder's `User` folder) come along with the copy.

**Updating:** install the new APK over the old one. The game files and your settings stay.

**Starting over** (another copy of the game, or a clean start): Android **Settings** > **Apps**
> **W:A Port** > **Storage** > **Clear data**, then open the app again.

## Controls

**Menus**
- Tap: click. Drag: drag.
- Hold still, then drag: scroll bars and lists. Hold still and lift: right click (map editor,
  team list).
- Tap a text box (names, chat) and Android's keyboard opens; the box you type in shows large
  at the top of the screen while the keyboard covers the bottom.
- Keyboard button (top right, in the black bar): opens and closes Android's keyboard, also
  where there is no text box (the game's secret codes). Tap it again, or press Back, to close it.

**In a match**
- Arrows (left side): walk and aim; slide your thumb for diagonals.
- Fire (hold for more power), jump, high jump.
- Weapons button: opens the weapon panel, drawn large. Tap a weapon to take it, tap beside the
  panel to close it.
- Menu button (the game's Esc menu, also drawn large) and next worm (Tab).
- Drag on the map: move the camera. Pinch: zoom in and out (the zoom lasts the match).
- Weapons that need a target (air strike, teleport, girder...): tap the spot.
- Grenade, cluster bomb, banana bomb: a stopwatch button sets the fuse (1-5 s).
- Ninja rope, bungee, parachute and jet pack: an analog stick appears; a small button above it
  switches between the stick and the four arrows. Fire turns into **let go** (an arrow down
  from a bar: off the rope, off the jet pack) and jump into **use weapon** (a bomb): take a
  weapon from the panel while hanging or flying (dynamite, a grenade, a sheep...) and tap the
  bomb to drop it without letting go. The fuse button stays there too.

## Playing with PC players

Both sides must run Worms Armageddon 3.8.1, without mods that change the game.
- **Your name**: the **Network** screen starts with the name `Player`. Tap the name box and
  type yours with the keyboard button: two players with the same name cannot join each other.
- **LAN**: phone and PC on the same Wi-Fi, then **Network** > **LAN** on both.
- **Online**: **Network** > **WormNET**, as on the PC.

How far this is checked: a full LAN game between a phone (this APK) and a PC (Steam
`WA.exe`), 4 teams and 28 minutes, gave the same replay log on both sides; the port's PC build
also plays full LAN games against the original and joined a 7-player WormNET game. If a game
ever goes out of sync, please open an issue with both players' replays.

## Known limits

- Some options are fixed on Android: the renderer (OpenGL), windowed mode and WormKit
  modules. The game's options still show them.
- No game controller support yet, and no keyboard button during a match (chat).
- 32-bit phones cannot run it: the port needs a 64-bit address space.
- Bug reports: please attach `port_log.txt` from `Android/data/org.waport.android/files/data/`
  on the phone.

## How it works

- **Lifting**: [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) (with a PE front end and
  fixes in `patches/xboxrecomp/`) disassembles `WA.exe` and writes every function as C. The C
  is generated from your own `WA.exe` and is never committed.
- **Windows layer** (`src/w32/`): the parts of USER32, GDI, KERNEL32, DirectSound, WinSock,
  the registry and the Steam API that the game uses, on SDL3. The game's OpenGL renderer runs
  on OpenGL ES.
- **Host** (`src/port/`): loads `WA.exe` into a 32-bit guest address space and runs the lifted
  code; the game keeps its own x86 arithmetic rules, so matches stay in step with PCs.
- **Android** (`android/`): SDL's activity, and a first-start screen that copies the player's
  game folder into the app.

The full design, phase by phase, is in [docs/design.md](docs/design.md).

## Building

You need your own `WA.exe` (Steam 3.8.1) for this too: the lifted code is made from it.

- **Lifting**: put the game folder's `WA.exe` in `local/game/`, apply `patches/xboxrecomp/` to
  the `lib/xboxrecomp` submodule, then run `tools/regen.sh` (Git Bash, MSYS2 Python).
- **Android**: the Android NDK (r28), build-tools, platform 34 and a JDK 17
  (`tools/android_env.sh` says where it looks for them), and the SDL3 3.4.20 Android package
  laid out by `tools/sdl3_android_sdk.sh`. Then:
  - `tools/apk.sh` builds a test APK (`local/apk/wa_port.apk`); `tools/android_run.sh` installs
    it, copies the game folder to the device and follows its log.
  - `WA_RELEASE=1 tools/apk.sh` builds the public APK (`local/apk/WA-Port-<version>.apk`), with
    no game files in it.
- **Desktop** (for testing): MSYS2 clang64 with SDL3, `port/CMakeLists.txt` (see
  `tools/port_iter.sh`).

## Legal

This is a fan project, not affiliated with or endorsed by Team17. Worms Armageddon is
© Team17 Digital Ltd. This repository contains no game files and no code generated from the
game. The APK contains the port's own code, SDL3 (zlib license) and the program of `WA.exe`
translated to ARM64; it runs only with the files of a copy of the game you own. If you hold
rights to the game and object to this project, please open an issue.
