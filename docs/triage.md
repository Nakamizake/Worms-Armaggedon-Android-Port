# Worms Armageddon -> Android: triage (2026-12-06)

Base: the user's own Steam copy, `C:\Program Files (x86)\Steam\steamapps\common\Worms Armageddon`.
No game files go into this folder or any repo.

## Goals (user)
- Native Android port of the classic W:A 3.8.1, not OpenWA.
- Multiplayer: Wi-Fi LAN + internet, **cross-play with PC players on 3.8.1** (lockstep must match).
- Bluetooth: dropped for now (maybe an offline alternative later).
- Inputs: on-screen touch controls + gamepad + physical keyboard.
- Private experiment at the end: an APK that bundles the whole game (never distributed).

## WA.exe 3.8.1
- PE32 i386, GUI, ImageBase 0x400000, entry RVA 0x1D8B6C.
- Not packed: sane sections; `.text` 0x2184D3 (~2.1 MB code), `.rdata`, `.data`, `.rsrc`, `.reloc` (relocations present: helps tell code pointers from data).
- MSVC build, **MFC 8.0 statically linked** (AfxWnd80s etc.): the frontend menus are Win32 dialogs (CreateDialogIndirectParamA, IsDialogMessageA, RICHED32, comctl32, comdlg32).
- Static imports: WSOCK32, WS2_32, WINMM, DSOUND, KERNEL32, USER32, GDI32, ADVAPI32, LeadTools (LTKRN10N, LTFIL10N; image loading).
- Loaded at runtime: DDRAW, d3d9, OPENGL32 (has a GLSL renderer: glCreateShader...), WININET, SHELL32, SHLWAPI, OLEAUT32, VERSION, dbghelp.
- Settings live in the registry (Tweaks\*.reg).
- `wkSuperFrontend.dll` 0.4.4 = community frontend HD module (WormKit-style).
- Data: DATA 501 MB, graphics 44 MB, User 10 MB, FESfx 2 MB.

## Hard parts
1. x86 static recompilation (variable-length instructions, jump tables, x87 FPU; determinism must be bit-exact for cross-play).
2. Win32 surface on Android: kernel32/user32/gdi32 incl. MFC dialog frontend, registry, DirectDraw/D3D9/OpenGL, DirectSound, Winsock.
3. Touch controls for a mouse+keyboard game.
