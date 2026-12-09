# Design

## Lifter

`lib/xboxrecomp` (MIT, upstream v0.18.0, 37b61d5) lifts x86 to C. It only knew XBE files; the PE
front end (`tools/xbe_parser/pe_loader.py` plus four small hooks) makes `XBEParser(path).parse()`
return the same `XBEFile` shape for a PE32 i386 image. Toolkit changes live in
`patches/xboxrecomp/*.patch`, never committed inside the submodule.

PE imports are reported as kernel imports: one per IAT slot, ordinal = slot index, name
`DLL!Function`. `kernel_thunk_addr` = IAT start (0x61A000 for WA.exe 3.8.1).

Generated code reaches guest memory through `MEM32(va) = *(va + g_xbox_mem_offset)`.

## Stage 1: Windows x86 host (validation)

Goal: prove the lifted code and the lockstep (LAN game against the original WA.exe) before any
Android work. Everything Windows-side stays real.

- 32-bit host, `g_xbox_mem_offset = 0`: guest pointers are host pointers, so APIs take them as
  they are.
- WA.exe needs 0x400000-0x984000, and Windows fills that range (main stack, heaps, mapped files)
  before any code of ours runs. So the process exe is a tiny stub (`src/stub/stub.c`, no CRT)
  fixed at 0x400000 whose image is WA's size (a 0x990000 `.bss`). It loads `wa_core.dll`
  (runtime + lifted code, base 0x10000000) and calls `wa_core_main`, which copies WA.exe's headers
  and sections over the stub image, resolves the imports itself, installs the IAT hooks, makes
  `.text` non-executable and enters the guest entry point. `GetModuleHandle(NULL)` is then the
  stub module, whose resources Windows reads from the image in memory: WA's own.
- The guest sees no SSE2 (`xbox_Cpuid` masks it): the CRT then takes its x87 paths, which the
  lifter translates. Possible cross-play risk if game logic uses CRT math (see cpu_state.c).
- Functions reached only through pointers can be missed by the disassembler; run
  `tools/find_hidden_funcs.py` after a regen to write `config/seed_hidden.json`, then regen again.
- Guest -> native: an indirect call to an address outside guest code (IAT entries, COM vtables,
  GetProcAddress results) goes through one thunk that switches esp to the guest stack and calls
  the native function. The callee pops its own args; the new guest esp is read back from esp.
- Native -> guest: Windows calling a guest address (WndProc, DlgProc, thread start, timer,
  enum callbacks) faults on the non-executable `.text`; a vectored handler sends the thread to a
  trampoline that runs the lifted function on the host stack, then returns to Windows with the
  stack the guest function left (stdcall or cdecl alike).
- Guest stacks live inside each host thread's real stack (fully committed), so the TEB stack
  limits hold for API code and SEH validation.
- Intercepted: GetModuleHandle(NULL) -> 0x400000, GetModuleFileName(NULL) -> the real WA.exe path,
  LoadLibrary of WormKit modules (wk*.dll) refused, LoadWormKitModules read as 0 and never written
  back (WA saves all options on exit), the single-instance semaphore renamed so the original can
  run beside the recomp.
- The stub's manifest matches WA.exe's: no UAC `trustInfo`, so file virtualization stays on. WA
  keeps its network settings (player name, `Location` = nation flag, addresses) in win.ini via
  WriteProfileStringA; for WA.exe they live in `%LOCALAPPDATA%\VirtualStore\Windows\win.ini`.
  A stub with `requestedExecutionLevel` read the real (empty) win.ini and showed a default flag.
  Android needs its own place for these settings.

## Stage 2: portable host (desktop first, then Android arm64)

Same generated code, no real Windows underneath: our own implementation of the Win32 surface WA
uses, on SDL3. It is built and debugged on the PC first (64-bit, MSYS2 clang64 + SDL3, both
already installed), where it can be checked against the original WA.exe exactly like stage 1
(replay logs, LAN). Android is then a cross-compile of the same code plus packaging. The stage 1
host stays as the reference build.

### Surface to cover (WA.exe 3.8.1)
- Static imports: 455 (KERNEL32 179, USER32 160, GDI32 49, WSOCK32 26 by ordinal, ADVAPI32 17,
  WINMM 12, LeadTools LTKRN10N 6 + LTFIL10N 4, DSOUND 1, WS2_32 1).
- Delay-loaded: DDRAW, OPENGL32 (28), SHELL32, SHLWAPI, ole32, OLEAUT32, oledlg, comdlg32,
  WINSPOOL, VERSION, WININET (7), OLEACC, steam_api (5).
- Runtime: d3d9, dsound COM, wglGetProcAddress (GLSL entry points), GetProcAddress for a few
  kernel32/user32 extras (Fls*, ActCtx, FlashWindowEx...).
- Frontend: 45 dialog templates (MFC), only standard classes: Button 588, Static 303, Edit 98,
  ListBox 39, ScrollBar 3. No ComboBox or RichEdit in templates. No CreateFont: the game's text
  is its own bitmap fonts.
- Rendering: the game draws everything in software into an 8-bit paletted buffer; the seven
  renderers (DIRECTDRAW8/32, DIRECT3D_7, DIRECT3D_9_SOFTWARE/SHADER, OPENGL_SOFTWARE/SHADER) only
  present it. OPENGL_SHADER uses ~35 GL calls (1D palette texture, 2D index texture, one GLSL
  program, a GL_QUADS quad, glOrtho). We implement that subset on GLES 3 / GL 3.3 and force the
  renderer in the emulated registry.

### Layout
- `src/w32/`: one file per DLL (kernel32, user32, gdi32, advapi32, winmm, dsound, opengl32,
  wsock32, wininet, shell32, ...). Each export is `void w32_<name>(void)` reading its stdcall args
  from the guest stack. A generated table maps (dll, name or ordinal) to the handler and to a
  bridge VA 0xFE000000 + 4*i; the loader fills WA's IAT with bridge VAs, `recomp_lookup_kernel`
  dispatches them. Unimplemented imports get a stub that logs the name and stops, so the needed
  surface is found by running, not guessed. GetProcAddress / LoadLibrary return the same bridges.
  COM objects (IDirectSound, IDirectSoundBuffer) live in guest memory with vtables of bridges.
- `src/host/`: the only code that knows the platform: SDL3 window + GL context, input (mouse,
  keyboard, text input, touch, gamepad), audio stream, sockets (BSD; Winsock on the desktop
  build), file system, threads.
- `src/runtime/`: shared pieces (cpu_state, AI coroutine, guest call helpers) made portable; the
  stage 1 parts (VEH, native_invoke, stub) stay Windows-only.

### Memory and execution
- 4 GB guest space reserved at startup; `g_xbox_mem_offset` = its base. WA.exe mapped at
  0x400000 by our PE loader; resources read from the guest image.
- Guest heaps (HeapAlloc, VirtualAlloc, Global/LocalAlloc), guest thread stacks and per-thread
  TIBs (`g_fs_base`) are carved from guest space by our allocator.
- Guest threads are host threads (registers are already thread-local). Callbacks (window procs,
  dialog procs, timer and thread entry points) are plain calls into lifted code through a
  `guest_call(va, args...)` helper that pushes the args and a return address on the guest stack.
- AI coroutine: no fibers outside Windows. A dedicated host thread per coroutine with a strict
  handoff (only one side runs at a time; the guest registers and the fs base move with the
  switch). Swap in a small context-switch library later if the handoff costs show up.

### USER32 / GDI
- One SDL window is WA's top-level window; everything else is our own window tree: classes,
  window objects (rect, style, parent, visibility, props, window longs), per-thread message queue,
  timers, Send/Post/Peek/GetMessage, focus and capture, hit testing, dialog manager (templates
  from WA's resources, dialog units), standard control procs (Button, Static, Edit, ListBox,
  ScrollBar) with their messages; painting only as far as WA relies on it (it subclasses and
  draws its own controls).
- Input state for GetKeyState / GetAsyncKeyState / GetCursorPos comes from SDL events, which also
  become WM_ mouse and key messages for the focused window.
- GDI: DCs over DIB sections and memory bitmaps, BitBlt / StretchBlt, palettes, rectangles; text
  only for message boxes, with a bundled font.

### Files, registry, settings
- Paths: `X:\...\Worms Armageddon\...` maps to a game root; lookups are case-insensitive (WA's
  data mixes case, Android file systems do not). On the desktop the root is the user's Steam
  install read-only plus an overlay folder for every write (no writes into the real install).
- Registry and win.ini profile strings: a text store in the app's data folder, seeded from an
  export of the user's PC settings (registry key + VirtualStore win.ini NetSettings). The real
  Windows registry is never touched.

### Sound, timers, network
- DirectSound: buffers in guest memory, Lock/Unlock/Play/GetCurrentPosition/volume/pan/frequency;
  our mixer feeds one SDL audio stream. WINMM multimedia timers run on a host thread.
- WSOCK32 / WS2_32: host sockets, guest-memory hostent/fd_set translation, WSAAsyncSelect
  through a poller thread that posts the window messages. WinInet: a small HTTP client for
  WormNET lists. steam_api: the Steam build quits when SteamAPI_Init fails, so our steam_api
  succeeds and hands out guest objects whose vtables are host bridges (ISteamApps 6
  BIsSubscribedApp = true, ISteamUtils 10 SetOverlayNotificationPosition); any other slot stops
  with its interface and index.
- LeadTools (image loading, 10 ordinals): find what calls them; reimplement with stb_image or
  lift the DLLs into guest space.

### Determinism on arm64 (cross-play with PC)
- Generated code compiled with `-ffp-contract=off`, no fast-math; x87 stays modelled as double, as
  in stage 1 (whose replay logs match the original).
- Float to int already follows x86 on any host: `recomp_fist` (guest RC bits, integer-indefinite
  on overflow) and `recomp_sse_d2i` / `MMX_CVT_F2I` (non-x86 branch returns 0x80000000 where arm64
  would saturate). Still to check: any other C behaviour that differs by target (shift counts,
  division edge cases). Gate: replay logs identical on arm64 too.
- Guest C++ exceptions (RaiseException through the guest SEH chain) are not handled in stage 1
  either; log them first, implement dispatch if WA really throws.

### Phases
1. Inventory on the stage 1 build: log every import and COM method actually called (boot, menus,
   offline match, LAN game) and settle the renderer value and LeadTools use.
2. Portable skeleton (desktop x64): guest memory, PE loader, import bridges, kernel32 core, settings
   store; reach WinMain and the first CreateWindowEx.
3. USER32 + renderer + input: title screen and menus.
4. DirectSound + timers: offline match; replay logs identical to the original.
5. Sockets + WinInet: LAN game against the original WA.exe on the PC; WormNET.
6. Android: NDK build, APK (game data installed into app storage on first run), run on the phone.
7. Controls: touch overlay, gamepad, soft keyboard.

### Phase 2 result (2026-12-07)
The portable host (`port/CMakeLists.txt`, build dir `build64`, MSYS2 clang64 + SDL3; iterate
with `tools/port_iter.sh`) runs WA.exe from the CRT entry through the CRT and MFC start-up,
the registry and win.ini reads, the writable-folder test and Steam start-up, up to the main
frame's `CreateWindowExA` ("Worms Armageddon", class `Afx:00400000:0:...`, style 0x90CA0000,
646x509), where it stops by design.
- `src/port/`: guest memory and heap, PE loader, bridges, CPU state, threads/TIBs, AI coroutine
  (host thread handoff), settings store (`<data>/registry.reg`, `<data>/win.ini`), paths.
- Paths: `C:\WA` is the game folder. Writes go to `<data>/c/...`; an existing game file opened
  for writing is copied there first; deleting or moving a game file away records a whiteout
  (`<data>/whiteouts.txt`) that hides it. WA's start-up test renames `steam.dat` to `steam.dat~`
  and back; without whiteouts it warns that the folder is not writable.
- `src/w32/`: kernel32 (core, files, sync), advapi32 (registry over the store), user32 and gdi32
  (only what start-up needs), shlwapi/ole32/comctl32/wtsapi32/version/comdlg32/shell32, steam_api.
- Delay-loaded DLLs (`tools/list_delay_imports.py`): DDRAW, comdlg32, WINSPOOL, SHELL32, SHLWAPI,
  oledlg, ole32, OLEAUT32, steam_api, OPENGL32, VERSION, WININET, OLEACC. A missing one makes
  WA's `__delayLoadHelper2` raise 0xC06D007E/7F.
- Open: guest SEH dispatch (RaiseException, C++ throw 0xE06D7363 seen once at start-up after
  CreateFileW); one start-up run where the game folder briefly read as missing (not reproduced
  in 8 runs since; `WA_TRACE_FILES=1` logs directory listings); `WritePrivateProfileStringA`
  and profile enumeration are stubs.

### Phase 3 result (2026-12-07)
WA runs the Team17 intro, the title screen and the frontend through real OpenGL (8-bit texture,
palette texture and shader, as on the PC), at about 60 frames/s. The main menu, the single
player submenu and the options screen open and work by mouse; Esc goes back a screen and Quit
leaves cleanly. Past the goal, "Quick game against the CPU" starts a match: the landscape, the
worms and the HUD draw at the full window size (1914x1051 here) and the turns run, silent.
- `src/w32/window.c`: classes, the window tree, hit testing, window longs, props, hooks.
- `src/w32/message.c`: per-thread queues (posted and input messages share one FIFO; WM_PAINT,
  WM_TIMER and WM_QUIT are made when it is empty), cross-thread SendMessage, timers, focus,
  activation and capture, DefWindowProc, the SDL window (the first visible unowned top-level
  window becomes it; guest screen coords = client origin + pixel), SDL input to WM_ messages,
  WH_KEYBOARD / WH_MOUSE / WH_GETMESSAGE hooks.
- `src/w32/dialog.c`: the dialog manager (DLGTEMPLATE and DLGTEMPLATEEX, modal and modeless,
  IsDialogMessage navigation) and the Button, Edit, Static, ListBox, ComboBox and ScrollBar
  classes. WA moves and draws its own controls, so the dialog-unit conversion only has to be
  plausible; its dialogs end up 640x480 with the controls where WA puts them.
- `src/w32/opengl.c`: WGL over one SDL GL 2.1 compatibility context, the GL 1.1 entry points,
  the 2.0 ones through `wglGetProcAddress`, pixel formats; `SwapBuffers` logs frames/s.
- `src/w32/gdi32.c`: DIB sections, memory DCs and bitmaps, BitBlt / StretchBlt with the
  common rops, colour tables (WA builds its cursors with GDI and draws nothing else there).
- `src/w32/winmm.c`: multimedia timers on host threads; `src/w32/wsock.c`: inert sockets
  (start-up only, IPv4 only) and DirectSoundCreate failing with DSERR_NODRIVER (WA runs silent).
- The settings store forces `Options\Renderer` = 6 (OpenGL): the user's seed says 4 (D3D9).
- `CreateToolhelp32Snapshot` is refused (WA walks the module list when a match starts and
  copes with the failure); `CoCreateInstance` is refused.
- Test aids: `WA_SHOT=N` saves the back buffer every N frames (`WA_SHOT_KEEP=1` numbers them),
  `WA_INPUT="ms:click X Y;ms:rclick X Y;ms:move X Y;ms:key VK;ms:text S;ms:dump"` plays input
  from the SDL window's creation (clicks and keys held 150 ms, since WA polls GetKeyState;
  `dump` logs the window tree), `WA_TRACE_INPUT=1`, `WA_TRACE_DIALOGS=1`. `tools/port_iter.sh`
  keeps test windows from taking the focus (`WA_KEEP_FOCUS=1`). The main menu is up about 18 s
  after start with a click at 14 s to skip the title.
- Open: sound (phase 4), sockets (phase 5), the cursor is SDL's arrow and not WA's, guest SEH
  is still fatal, the frontend runs at up to ~120 frames/s (swap interval not checked yet).

### Phase 4 result (2026-12-07)
WA has sound on the portable host, and its replay logs match the original WA.exe byte for byte:
`tools/port_getlogs.sh local/replays/orig local/replays/port` then
`tools/cmplogs.sh local/replays/port local/replays/orig` gives SAME for all 8 replays of the
stage 1 set (two 5-player online games, Quick CPU and offline games).
- `src/w32/dsound.c`: IDirectSound and IDirectSoundBuffer as guest objects with host-bridge
  vtables (every method of both interfaces). Buffer memory is guest heap, so Lock gives WA guest
  pointers; DuplicateSoundBuffer shares the data. Our mixer (SDL audio thread, 44.1 kHz stereo
  float, 512-frame device buffers) reads every playing buffer (8/16-bit, mono/stereo, any rate,
  linear interpolation) with volume, pan and frequency, sums and clips. The play cursor is where
  the mixer has read; the write cursor runs 15 ms ahead. WA asks for a 22.05 kHz 16-bit stereo
  primary buffer and mixes its streams from a 400 ms WINMM timer (0x5753A0).
- `src/w32/winmm.c`: mmioOpenA (read-only files) / Read / Seek / Descend / Ascend / Close.
- Switches: `WA_MUTE=1` plays silence but mixes as usual (`tools/port_iter.sh` sets it unless
  given), `WA_WAV_DUMP=file.wav` records the mix, `WA_TRACE_SOUND=1` logs buffer creation,
  `WA_NO_SOUND=1` refuses DirectSoundCreate as before.
- `/getlog` works (`wa_port.exe -- /getlog "C:\WA\...\x.WAgame"`; arguments with spaces are now
  quoted into the command line), with GetTextMetricsA for its progress window.
- The "game folder briefly missing" of phase 2 was SDL's UTF-8 -> UTF-16 path conversion: SDL3
  uses libiconv-2.dll, and when the exe ran without MSYS2's clang64 on PATH it loaded Git's copy,
  built on msvcrt. That one sets errno in the other C runtime, SDL read a stale errno, took the
  conversion as failed and cut paths in half, now and then. The build copies clang64's
  libiconv-2.dll beside wa_port.exe. (Its symptom here: a C++ throw "Can't open language file".)
- AI coroutine: when WA restarts the AI before it finished (a turn cut short), the parked host
  thread is now woken and leaves through `__builtin_longjmp` to its base, and its slot is freed;
  before, slots ran out after 16 restarts ("too many coroutines", ~9 minutes into a CPU game).
- RaiseException logs the thrown C++ type and the code addresses on the stack before stopping.
- Open: the sound is checked by its levels only (continuous in a 2.5 minute CPU match, no
  dropouts); an ear test against the PC is pending. The title explosion clips, as any
  saturating mix of those sounds would.

### Phase 5 result (2026-12-07)
Two copies of the portable host on this PC play a LAN game: the second one sees the room, joins,
gets the map thumbnail, both mark ready and the host starts. Their replays give the same
`/getlog` up to the moment the test stopped the joiner (two minutes of turns, no desync).
- `src/host/net.c`: portable sockets (Winsock here, BSD sockets elsewhere), IPv4, Winsock error
  codes and option numbers on every host, `net_poll`, name resolution, local addresses.
- `src/w32/wsock.c`: WSOCK32 over it. WA only uses `WSAAsyncSelect` (no `select`): every socket
  is non-blocking and a poller thread posts FD_READ / FD_WRITE / FD_ACCEPT / FD_CONNECT / FD_CLOSE
  to the window with Winsock's re-enabling rules (FD_READ again after each recv, FD_WRITE after
  a send that would block, FD_ACCEPT after accept). `WSAAccept` calls the game's condition
  function. `gethostbyname` of our own name (or "") gives the interface addresses. LAN uses
  TCP 17011 (host) and UDP 17010/17012 broadcasts, all with SO_REUSEADDR, so two copies (or a
  copy and the original) share one PC.
- Global atoms (`GlobalAddAtomA` and co., the network window asks for one) share USER32's
  name table.
- `src/w32/lead.c` + `src/host/lmb.c`: LEADTOOLS 10. A joiner gets the host's map thumbnail
  (data\current.thm: WA's 0x2C-byte header, then a LEAD 1-bit file, 1920x696) and loads it with
  `L_LoadFileOffset` / `L_ConvertToDIB`; a host making a thumbnail saves one with
  `L_ConvertFromDIB` / `L_SaveFileOffset`. LMB ("LTRI" header, 28 bytes) is CCITT G4 whose
  codes are symbols of an adaptive arithmetic coder (Witten/Neal/Cleary, 17-bit registers):
  mode symbols in 81 contexts (the two previous modes), run lengths in one 104-symbol model per
  colour. Flag 0x40 in the header means rows stored bottom-up (LEADTOOLS 10 writes that for a
  bitmap made from a DIB). Rewritten from lflmb10N.dll; `tools/lmbref` checks it: `lmbref.exe`
  (32-bit, calls the game's own LEAD DLLs) against `lmbtest.exe` (our codec) on generated
  images, encoder output identical byte for byte, decoding identical. The placeholder thumbnail
  inside WA.exe ("Please wait while the level file loads", older writer, rows top-down) also
  re-encodes to the same bytes. Image import (L_FileInfo, L_LoadFile, colour reduction,
  resampling) is not done.
- WININET: WA only uses it to upload a crash dump to the developers. The port refuses it
  (`InternetOpenA` fails; the game would show its own message). WormNET goes through WSOCK32.
- Test aids: `WA_TRACE_NET=1` logs socket calls and posted events. Two copies need their own
  `--data` folder (copy `registry.reg`, `win.ini` and `c/`) and another `PlayerName` in its
  win.ini. A joiner only sees rooms created while its list is open (as in stage 1).
- Against the original WA.exe (user test, same PC): the port hosts, the original joins, and a
  full 17-minute game (21 turns each, chat both ways) plays to the end. The two replays give
  the same `/getlog` except the local-player marks and the arrival times of chat and of the
  end-of-round acknowledgements (network timing, as between two originals). Fixes it needed:
  `GetLocaleInfoA` (chat typing asks for the keyboard's ANSI code page); SDL relative mouse
  mode while WA hides the cursor (WA re-centres it with `SetCursorPos` every frame, and
  warping the real mouse lost to queued motion: a fast mouse stuck in a box); the map
  editor's GDI (logical palettes, `LineTo`, `Ellipse`, `GetPixel`, `ExtFloodFill`, `SaveDC`)
  on 1-bit DIB sections; the text clipboard (chat paste) on SDL's; `GetComputerNameA`.
- The GL frame log notes gaps of 1 s or more (`[GL] no frame for N ms`). Gaps of 5-9 s were
  seen on the room list while network messages kept flowing; probably the window inactive
  (the user was in the original's window), not confirmed.
- Still not modelled (stop with "not implemented" if reached): GDI text output, viewport and
  mapping-mode calls, `CreateProcessA`, `WinHelpA`, `mouse_event`, `CompareStringA/W`.
- WormNET: the lobby crashed on open (WA creates a strip window with height -4, Windows makes
  a negative size 0, we did not; WA sized a surface from it and MFC threw a memory
  exception). With the clamp the port fetches the server list over HTTP
  (wormnet1.team17.com:80), logs in over IRC (port 6667) and lists channels and players.
  Joining a stranger's room with a colour map stopped at `L_ColorResBitmap`: the joiner
  gets the map's preview as a 240x87 24-bit DIB and LEAD reduces it to 8 bits into WA's
  lobby palette (flag 2; entries with rgbReserved = 2 are free, LEAD fills them with the
  image's colours in 5-bit steps and writes them back; flag 0x10000 dithers). Display only,
  so `src/host/colorres.c` does its own version: free entries by count x distance^2 over a
  5-bit histogram, Floyd-Steinberg to the nearest entry. `tools/lmbref` (`cres`) runs the real
  call, `crestest` ours: about 30% of pixels identical, lower colour error than LEAD's.
  With that the user joined a stranger's 7-player WormNET game (host and players on the
  original game, colour map) and played until their own turn: three turns of others replayed
  on the port without an error, the port's log has no warning. Phase 5 done.

### Phase 6 plan (2026-12-07)
Toolchain: nothing to install. Another project on this PC keeps a private one (NDK
28.2.13676358, platforms 34-36, build-tools 36.0.0, CMake 3.22.1, JDK 17, adb, emulator with an
android-34 x86_64 image). `tools/android_env.sh` points at such a folder (`WA_ANDROID_TOOLS`, or
the path in the git-ignored `local/android_tools_path.txt`) for one shell only; it is read,
never changed. SDL3: `SDL3-devel-3.4.20-android.zip` (the PC's version, 16.7 MB from
the libsdl-org release, into `local/`, not in git): prebuilt `libSDL3.so` per ABI and the
SDLActivity Java classes.
1. Host fixes for Linux/Android: guest space with mmap (`src/host/host_mem.c`), game files
   found case-insensitively (Android storage is case-sensitive, WA asks for "DATA\Gfx" and
   "data\gfx"), the game thread on a pthread with a 64 MB stack (the PC links that size in),
   BSD sockets (`net.c` already has the branch), log and data paths under app storage.
2. Native build: the same CMake with the NDK toolchain, `libmain.so` for arm64-v8a (phones)
   and x86_64 (emulator smoke test); the 69 MB of generated C are the slow part.
3. APK without Gradle: build-tools' aapt2 (manifest, icon), javac + d8 (SDL's Java glue and a
   small `WaActivity`), the .so files, zipalign, apksigner with a local debug key. Script
   `tools/apk.sh`; output in `local/apk/`.
4. Game data: pushed with adb into the app's storage (`Android/data/<package>/files/game`)
   from the user's own install; never inside the APK in this phase, never in git.
5. Emulator: boot to the menus. Phone (USB debugging): menus, offline match, sound.
6. Gate: `/getlog` of the 8 stage-1 replays on the phone (arm64) byte-identical to the PC's,
   then a LAN game phone vs PC (original WA.exe). Controls stay mouse/keyboard emulation until
   phase 7 (touch = mouse clicks for now).

### Phase 6 progress (2026-12-07)
- SDL3 for Android: the zip's .aar is laid out as the "SDK" its `SDL3Config.cmake` wants by
  `tools/sdl3_android_sdk.sh` (copies only; the .aar's own `__main__.py` is not run), into
  `local/sdl3-android/sdk`. `tools/android_env.sh` keeps adb keys, caches and our emulator
  (`local/android-user/avd/wa_a14`, made from the shared android-34 x86_64 image) inside
  `local/`: nothing is written into the borrowed toolchain folder.
- `tools/android_build.sh <abi>`: `libmain.so` (host + all lifted code, 72 MB for arm64)
  with the NDK. API level 29 (Android 10): the guest registers are thread-locals, and below 29
  the NDK emulates TLS with a call per access; 29 has ELF TLS.
- Host changes: `-fsigned-char` with the other safe flags (ARM's `char` is unsigned, x86's is
  signed); the AI coroutine's jump back uses `setjmp`/`longjmp` off x86 (the builtin pair is
  x86 only); off Windows the game runs on a 64 MB SDL thread; on Android the game folder is
  `<files>/game`, ours `<files>/data`, `<files>/env.txt` sets test switches, the log also
  goes to logcat (tag WA). Case-insensitive file lookup was already in `files.c`.
- Renderer: `opengl.c` has a GLES mode (Android always, the PC with `WA_GLES=1`): immediate
  mode to vertex arrays, matrices kept on our side and applied by our vertex shader linked into
  WA's program (WA brings only a fragment shader), WA's shader rewritten to GLSL ES 1.00 (1D
  sampler as a one-row 2D texture), per-unit 1D/2D binding shadows (WA uploads its palette and
  frame on one unit; ES has one binding per unit), BGRA/RED/sized formats converted, and
  alpha forced to 1 for textures made without alpha (the palette is `GL_RGB8` fed BGRA: ES
  kept WA's zero alpha). Checked on the PC: the main menu identical to desktop GL.
- `tools/apk.sh [abi...]`: aapt2 link, d8 of SDL's classes jar, libs zipped in, zipalign,
  apksigner with `local/apk/debug.keystore`. No Java of ours: the manifest names SDL's own
  `SDLActivity`, which loads `libSDL3.so` and `libmain.so`.
- `tools/android_run.sh`: installs, copies the game folder once, starts the app, follows
  logcat into `local/apk/logcat.txt`. The emulator runs headless (software GPU) unless
  `WA_EMU_WINDOW=1`.
- Game folder: pushing it into `Android/data/<package>/files` (shared storage, FUSE) rebooted
  the emulator twice mid-copy. It now goes to the app's internal `files/game`: a tar pushed to
  `/data/local/tmp`, unpacked by the app's own uid (`run-as`, so the APK is debuggable). The
  host looks there first, then in `Android/data/.../files/game`; our data and logs stay in
  `Android/data/.../files/data` (readable with adb).
- Screen: in GLES mode WA draws into a frame buffer of its window's size, and SwapBuffers
  scales it to the real surface, fitted and centred with black bars (`user_view_rect` in
  `message.c`); mouse and touch points are mapped back through the same rectangle (desktop:
  unchanged, the window is the guest's size). SDL text input is not started on Android at
  first (it opens the on-screen keyboard; the frontend's keyboard button does, phase 7).
- Emulator result (x86_64, Android 14, software GPU): boot, intro, title screen and main menu
  (a tap is a click), ~66 frames/s. Not yet: sound, a match, the phone (arm64), the gate.
- Private full APK (owner's tests only, never published): `WA_BUNDLE_GAME=1 tools/apk.sh`
  puts the game folder in as `assets/game.tar` (deflated: 487 MiB APK) plus `assets/game.id`;
  the app unpacks it into its internal `files/game` on the first start of each id (~6-9 s on
  the emulator). If the external data folder is not writable (left by an earlier install's
  uid), the data goes to internal `files/data`.
- First phone (POCO F8 Pro, arm64, HyperOS), 2026-12-07: the full APK installed by hand;
  intro, menus and a quick match start. Nothing to do in the match yet: no in-game controls
  (phase 7). That phone's USB adb link kept dropping ("read failed" right after connecting),
  so no phone logcat yet; wireless debugging is the way to get one.

### Phase 7 progress (2026-12-07)
- Whole screen: the SDL window is fullscreen on Android, so SDL hides the system bars
  (immersive) and lets it run under the camera cutout. Menus (640x480) fill the height.
- Match size: a phone has a PC monitor's pixels in a twentieth of its area, and WA draws a
  match 1:1, so at the native size the worms were tiny. The game now sees a smaller screen of
  the phone's shape (`user32.c`: 600 lines by default, `WA_SCREEN_H`), and EnumDisplaySettings
  lists that shape at 480-1080 lines plus the native size: WA's own resolution option is the
  zoom. A saved size that is not in that list (other screen, "Custom Resolution") reads as
  unset. The GLES frame buffer is that size, scaled to the screen.
- Locked options (`settings.c`, `option_locked`): the renderer (OpenGL shader, everywhere),
  windowed mode and WormKit modules (Android). WA's options still show them and keep a choice
  in memory, but it applies them only after a restart, and the registry then reads our value:
  a match after picking Direct3D still drew with OpenGL.
- Touch (`message.c`, `touch_event`): a tap is a left click, a finger moved first is a left
  drag. In a match (relative mouse) a drag only moves the camera, never clicks. A finger held
  still for 450 ms presses nothing yet (`T_HELD`): moved after that it is a left drag from where
  it landed (a frontend scroll bar, the team list), lifted it is a right click outside a match
  (map editor, team list) and nothing in a match, where the weapons button opens the panel. It
  used to press the right button at once, so holding opened the panel and a scroll bar could
  not be dragged (phone test, 2026-12-08).
- Aiming by touch (`aim.c`): in a match WA adds up WM_MOUSEMOVE motion and its mouse object
  hands it each frame to whoever reads it: the camera, or the cursor of a weapon that wants a
  target (teleport, air strike, girder...). That reader (the object's second method) is a host
  function doing what WA's does, and it sees who reads. A drag moves the camera's target
  (DDGame +0x8CBC) as the mouse would. A tap while a cursor reads hands it, once, the exact
  motion from the cursor to the map point under the finger, and a frame later `message.c`
  clicks: the click is what reaches the other players, as from a mouse.
- Pinch zoom: two fingers on the map zoom in and out around the point between them (that point
  also drags the map), from the frame's size down to 296 lines, and the zoom lasts the match.
  WA makes its frame (display object, DDGame +4) at the match's start and never grows it, and
  some HUD keeps its place on that frame (the team bars). So the window shrinks to the zoom's
  size and `aim.c` hooks three methods of the display: its size answers the smaller view, and
  the origin and clip rectangle WA sets go to the frame's middle by half the difference, where
  WA then lays out the view and its HUD (timer, team bars, wind). `opengl.c` keeps its buffer
  at the frame's size while zoomed and shows its middle (a clip-space shift of WA's drawing,
  with a viewport larger than the buffer, did nothing on the emulator's GLES). WA opens no
  weapon panel in a view shorter than the panel: the right button in a closer view first
  brings the whole view back and goes down once WA draws at that size, and a box seen in a
  closer view (the match menu) does the same; the closer view returns 500 ms after the box is
  gone. In a match the mouse sits where WA re-centres it, the middle of the match's window,
  which a closer view no longer contains: clicks go to the window regardless. The state is
  dropped when WA shows its cursor again (out of the match).
- Match buttons (`touchpad.c`, drawn by `opengl.c` over the frame in the GLES present pass):
  d-pad (walk, aim), fire (held: power), jump, high jump, weapons (right button), match menu
  (Esc) and next worm (Tab), several fingers at once. A button stays down at least 90 ms: WA
  reads keys once a frame, and a quick tap would come and go unseen. They show while WA hides
  its cursor outside the 640x480 frontend. The four arrows are one stick: a finger on them
  holds the arrows of its direction from their middle, wherever it slides, diagonals as two
  arrows (jet pack, rope, aiming while walking); straight directions get 60 degrees each,
  diagonals 30, and the middle presses nothing.
- WA opens and closes its boxes (panel, menu, "are you sure?") with a short animation: found
  in every frame, they move and grow. `touchpad.c` takes a box only once it has kept still
  for 3 frames (edges within 4 px: WA's arrow may sit on the border), so the large copy shows
  once WA's box is up and goes at the first frame of its closing. `WA_TRACE_BOX=1` logs what
  each frame shows.
- Box flicker (phone test, 2026-12-08): the panel and the menu blinked now and then, even held
  still. A frame where the search missed, or measured the box a few pixels off (WA's arrow on a
  border line), restarted the 3-frame wait, so the copy went for 3-4 frames. Now a box already
  shown is first checked where it was (`box_still_there`: all four borders at least 85% grey),
  and only a box that is gone is searched again. The search measures the box strictly
  (`box_refine`: the longest grey run along the top line, gaps up to 16 px bridged for the
  arrow, then the far edge as the first column grey from top to bottom), so the same box gives
  the same rectangle every frame. The dimmed game behind it also has a short memory: it stays
  through up to 2 frames without a box, so a miss no longer flashes the match.
- Analog stick for the ninja rope and the jet pack (`touchpad.c`): while a worm hangs on the
  rope or flies the jet pack, the d-pad gives way to a stick, a ring with a knob. Its middle is
  where the finger lands and the knob follows the finger; it presses the same arrows as the
  d-pad (8 directions: WA reads keys, not an analog value), but a thumb can slide around it
  without looking. `aim.c` (`aim_worm_flying`) finds the worms in the guest heap every 2 s
  (`guest_heap_find`: blocks of 0x41C bytes starting with the worm vtable 0x6644C8) and reads
  their state word (+0x44): 0x7B on the rope, 0x78 with the jet pack (found by diffing heap
  dumps, `WA_MEMSNAP`: with it set, a file `snap_req` holding a tag in the app's data folder
  makes the next frame write `snap_<tag>.bin`, the image and every heap chunk).
- Stick or arrows (`touchpad.c`): on the rope or the jet pack a small button above the stick
  switches between the stick and the four arrows; the choice is kept in the registry
  (`HKCU\Software\WAPort\Touch`, `FlyStick`), stick by default.
- Fuse (`touchpad.c`): with a grenade, cluster bomb or banana bomb in hand (weapon ids 6-8) a
  stopwatch button shows beside jump; it opens a row of 1-5 (WA's own fuse keys, one digit
  pressed for 90 ms) that closes once a digit is picked. The weapon in hand is the dword
  +0x1BC of WA's weapon block (a 0x208-byte heap block at DDGame +0x548, `aim_weapon`; ids in
  WA's weapon order, 1 bazooka). `WA_TRACE_WEAPON=1` logs that block's changes.
- Box flicker, second phone test: still blinking on the phone, never on the emulator. A box
  shown now survives up to 3 frames where nothing is found (`BOX_GRACE`; a box that moved
  still goes at once, which is WA's closing animation), and when a shown box is lost the
  frame's grey borders are logged to `port_log.txt` in the app's data folder (`[BOX] lost`,
  300 lines at most) so a phone's log tells why.
- On-screen keyboard: the frontend (640x480) has one button, a keyboard in the black bar at
  the top right (1.75 U in: Android's navigation bar shows up at the edge while a keyboard is
  up, with its own keyboard icon), that opens and closes Android's keyboard (SDL text input,
  no autocorrection asked) for names, chat and WA's secret codes. The keyboard is closed
  when a match starts. The soft keyboard sends each character's key down and up at once:
  `message.c` holds such an up back 80 ms (`key_up_tick`), as a real key would be held.
  Emulator: "boggysentme" typed on the main menu with the keyboard made WA play its sound;
  a word that is no code did not.
- Training (phone test): "the mission found is not the mission defined - -1". WA's mission
  files (`DATA/Mission/*.wam`) indent their keys with tabs, and our GetPrivateProfileString
  only skipped spaces, so no key matched. Like Windows, blanks around the key, the `=` and the
  value are now trimmed. The training's one-row weapon panel is found like the full one.
- Weapon panel: in a match WA takes the mouse from WM_MOUSEMOVE and puts it back in the middle
  with SetCursorPos; its panel cursor adds up the moves and stops at the panel's edges. A move
  WA sees whole goes at most half the window from the middle, so longer ones go in pieces.
  While the buttons show, `opengl.c` (`gles_find_panel`) reads the rightmost 32 columns of each
  frame and looks for the panel's grey border (156,157,156: a long vertical line with a black
  cell column beside it, then the top and bottom lines leftward); WA's own cursor may cover
  bits of it. Found, it is the panel's rectangle: its size changes (a team-colour row in
  multiplayer), so nothing is assumed about it, and the panel is open exactly while it is seen.
  Then the buttons step aside and `touchpad.c` draws that rectangle again, whole, on the right,
  as tall as the screen allows (nearest filtering), over the dimmed game: ammo, greyed weapons
  and the weapon's name stay WA's. A tap on that copy pushes WA's cursor into the panel's
  bottom-right corner (2 px inside the border), moves it from there to the matching panel
  pixel and clicks, one step every 40 ms (`message.c`, `box_click`); a tap beside it closes
  the panel (right click). An earlier try guessed the panel's state from our own right clicks
  and its place from fixed offsets: on a phone in multiplayer both went wrong.
- Match menu (Esc): the same for WA's menu, found by its grey border in the leftmost 32
  columns (`gles_find_box`: the panel first, then the menu), drawn large in the middle with
  room below for its yellow "are you sure?" box, which is found under the menu's middle column
  and drawn too. WA's cursor stays inside the menu, or inside that box while it is up, so a
  tap pushes it into the top-left corner of the one tapped (the border's outer edge) and
  moves from there. While the box is up, taps on the menu do nothing; a tap beside sends Esc,
  which closes the box, then the menu: what is drawn is always what WA has open. The first
  line, "Minimise game", is dimmed and takes no taps: minimised, WA stops drawing until the
  window comes back, and a phone has no taskbar. If a mouse minimises it anyway, `window.c`
  keeps the window up, deactivates WA and 300 ms later sends what Windows sends on a restore
  (SC_RESTORE, activation, WM_SIZE): WA comes back by itself.
- App icon: `tools/exe_icon.py` takes WA.exe's own icon (48x48) at build time, scaled with
  sharp pixels for every density, plus an adaptive icon (Android 8+, what most launchers show:
  without it a phone's launcher kept the default robot) of that icon on a dark square, inside
  the safe zone. It stays in local/.
- The bundled game leaves out its owner's play data: teams (the save), replays, logs, saved
  maps, last maps and thumbnails, WormKit modules. WA starts fine without them.

### Public APK (2026-12-08)
- `WA_RELEASE=1 tools/apk.sh` builds `local/apk/WA-Port-<version>.apk` for the GitHub
  releases: no game files, not debuggable, version name from `VERSION` in `tools/apk.sh`, and
  an icon of our own (`tools/make_icon.py`, a grenade drawn in code) instead of WA.exe's. Same
  signing key as the test builds (`local/apk/debug.keystore`, never committed), so it installs
  over them and later releases must use it too.
- First start (`android/java/org/waport/android/SetupActivity.java`, the launcher activity;
  compiled by `tools/apk.sh` with javac and d8, still no Gradle): with no `files/game/WA.exe`
  (internal or external) and no bundled game it asks for the player's own game folder, picked
  with the system picker (`ACTION_OPEN_DOCUMENT_TREE`; WA.exe searched up to 3 folders deep,
  since Android will not hand out `Download` itself) or a .zip of it (`ACTION_OPEN_DOCUMENT`,
  unpacked with `ZipInputStream`, entries outside the target dropped). `WA.exe` must be the
  Steam 3.8.1 file: its SHA-256 is checked (before copying a folder, after unpacking a .zip),
  since the lifted code is that file's. Files go to `files/game.import` and are renamed to
  `files/game` once whole, then SDLActivity starts; later starts go straight to it. Texts in
  English, or Portuguese when the phone is set to it.
- Emulator (x86_64 build): a fake WA.exe was refused with the message; the game as a .zip
  (539 MB) and as a folder (560 MB, a few minutes through the picker) were copied and the game
  started; a restart from the launcher went straight to the game.
- `README.md` is the player's guide (install, controls, limits) and the build overview.
- 1.0.1: the Network menu stopped the game on a fresh install ("not implemented: steam
  ISteamFriends slot 0"). With no player name saved, WA asks Steam for the persona name
  (`GetPersonaName`, its only ISteamFriends call, at 0x4A8B5C); our stub now answers NULL and WA
  falls back to "Player", as without Steam. Earlier tests always had a name saved.
- Phone vs PC (2026-12-08): a 28-minute LAN game, phone (1.0.1, arm64) hosting, PC (Steam
  WA.exe) joining, 4 teams: both replays give the same `/getlog` except the local-player marks
  and the order in which the two players acknowledged the end of the round
  (`local/replays/pvp1`). `tools/port_getlogs.sh` now waits 30 s of a still log, not 3 s: long
  replays write the header first and the rest only at the end.
- 1.0.2, from that game:
  - Rope, bungee, parachute, jet pack: WA's keys mean other things there (its update notes):
    Space lets go / gets off, Enter uses the weapon taken from the panel meanwhile. The fire
    button now shows "let go" and the jump button "use weapon" (a bomb) while the thumbstick
    is up, and the fuse button stays available. `aim_worm_flying` also counts the bungee
    (0x7C) and the parachute (0x7D): never measured, read from WA's code, which tests 0x7C
    beside the rope and 0x7D beside the jet pack; neither value came up in hours of other
    play (`WA_TRACE_WORM=1` logs every state change and a few other worm fields).
  - The fuse button stayed into the next turn (with the bazooka in hand): DDGame+0x548 +0x1BC
    is the weapon the panel last gave, not the worm's. It now counts only from a change of that
    field (the panel sets 0 as it opens, then the weapon) until another worm gets its turn
    (0x65 -> 0x67 of a worm other than the last one: the worm on its turn also passes 0x65 ->
    0x67 when it lets go of the rope). Emulator: grenade taken, thrown; next turn the bazooka
    and no fuse button.
  - Enter dropping a weapon from the rope or jet pack: two emulator tries did nothing (the
    worm had landed, or hung touching the ground); the user's phone test (2026-12-08)
    confirmed both new flight buttons work.
- 1.0.3, a friend's test: typing was hard. A text box did not open the keyboard, and the
  keyboard covered the lower half of the screen, the chat lines with it.
  - A tap (left button down) on an Edit that takes typing (not disabled or read-only, visible)
    opens the keyboard (`message.c`, `keyboard_open`); it closes again when the focus goes to
    a window that is not such an Edit (`set_focus`; focus 0 alone does not close it). One
    opened by the keyboard button stays until closed.
  - While the keyboard is up in the frontend, the focused Edit (`user_text_box`, its rect in
    the 640x480 client, 2 pixels around it) is drawn again at the top of the screen
    (`touchpad_text_quads`): a dark band, then the frame's own pixels, unfiltered, within the
    picture's width, at most 22% of the screen height and 3 times the frontend's scale. A box
    already in the top 40% of the screen is left alone.
  - Not run on the emulator (the PC was busy and short of memory; the AVD was removed in the
    clean-up); the user's phone test (2026-12-09) confirmed it works.
