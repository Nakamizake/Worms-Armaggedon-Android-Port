# Native surface actually used (stage 2, phase 1)

How: stage 1 build with `WA_INVENTORY=1` (src/runtime/native_call.c) counts every guest -> native
call per target and every native -> guest callback, and writes `build32/inventory.txt`; COM methods
are named from the vtable offset at the guest call site. Session 2026-12-06: boot, menus, a Quick
CPU match, quit; renderer forced to OpenGL shader (`WA_RENDERER=6`, registry untouched).
Raw list: `local/inventory_play.txt` (not in git). 342 distinct targets.

Counts below are for that ~16 minute session; they show what is hot (per frame) and what is
one-off. Anything not listed was not called and gets a logging stub first.

## Rendering: OPENGL_SHADER (`Options\Renderer` = 6)
- Setup: ChoosePixelFormat, SetPixelFormat, wglCreateContext / MakeCurrent / GetCurrentDC /
  DeleteContext, wglGetProcAddress (14 names), glGetString, glHint, glViewport, glMatrixMode,
  glLoadIdentity, glOrtho, glEnable/Disable, glEnableClientState, glPixelStorei, glGenTextures,
  glTexParameteri, glTexImage1D (palette), glTexImage2D (frame).
- Shader setup through the wglGetProcAddress table (WA keeps it at this+0x4C..0x78):
  glCreateShader, glShaderSource, glCompileShader, glGetShaderiv, glGetShaderInfoLog,
  glCreateProgram, glAttachShader, glLinkProgram, glGetProgramiv, glGetUniformLocation,
  glUniform1i, glUseProgram, glActiveTexture, wglSwapIntervalEXT.
- Per frame: glTexSubImage2D (8-bit frame), glTexSubImage1D (palette), glActiveTexture x2,
  glBindTexture x3, glUseProgram, glBegin(GL_QUADS) + 4 glVertex2i + glEnd, SwapBuffers;
  glGetError ~10 times.
- The frontend goes through the same path. GDI is only used for small DIB work (cursor and icon
  bitmaps: CreateDIBSection, CreateCompatibleDC, BitBlt, Set/GetDIBColorTable, CreateIconIndirect).

## Sound: DirectSound + WINMM
- DirectSoundCreate; IDirectSound: SetCooperativeLevel (0x18), GetCaps (0x10), CreateSoundBuffer
  (0x0C), DuplicateSoundBuffer (0x14), Release.
- IDirectSoundBuffer: Lock (0x2C) / Unlock (0x4C) ~2.5k, GetCurrentPosition (0x10), Play (0x30),
  SetCurrentPosition (0x34), SetVolume (0x3C) ~48k, SetPan (0x40) ~17k, SetFrequency (0x44),
  Stop (0x48), SetFormat (0x38, primary buffer), GetStatus-like hot call ~36k, Release.
- WAV files through mmioOpenA / mmioDescend / mmioAscend / mmioRead / mmioSeek / mmioClose.
- Timers: timeSetEvent / timeKillEvent / timeBeginPeriod / timeEndPeriod / timeGetDevCaps /
  timeGetTime. The timer callback (0x005753A0, ~2.2k calls) is the sound mixer tick, on a WINMM
  thread.

## Window, input, dialogs (USER32)
- Hot: IsWindowVisible (~720k), PeekMessageA (~84k), GetPhysicalCursorPos (~67k, from
  GetCursorPos), CallWindowProcA (~39k), GetFocus, GetKeyState, PtInRect, ScreenToClient,
  GetParent, CallNextHookEx, CloseDesktop + OpenInputDesktop (~32k each: a per-frame
  "is the session locked" check), MapVirtualKeyA, WindowFromPoint, SetCursor, SetCursorPos.
- Dialogs: CreateDialogIndirectParamA, IsDialogMessage, GetDlgItem, GetDlgCtrlID, EndDialog,
  MapDialogRect, Get/SetWindowTextA, EnableWindow / IsWindowEnabled, SendMessageA, PostMessageA.
- Windows: RegisterClassA, CreateWindowExA (50), DestroyWindow, ShowWindow, MoveWindow,
  SetWindowPos, Get/SetWindowLongA, SetParent, Get/SetPropA, GetWindow, GetTopWindow, IsChild,
  IsWindow, Get/SetCapture, ReleaseCapture, SetFocus, SetActiveWindow, ClipCursor, ShowCursor,
  LoadCursorA, LoadImageA, SetWindowsHookExA (3), SetTimer/KillTimer, LockWindowUpdate,
  ValidateRect, UpdateWindow, Get/ReleaseDC, EnumDisplaySettingsA, MonitorFromRect,
  GetMonitorInfoA, GetSystemMetrics, SystemParametersInfoA, FlashWindowEx, MessageBeep.
- Guest callbacks (roles are guesses until checked): 0x005C3C8E (~35k, window proc), 0x00572660 (~13k),
  0x004E4300 (~9.5k, hook proc), 0x005C4D8D, 0x005C4C43, 0x005CAA74, 0x005C886C (dialog procs),
  0x00590BE0 (network window), 0x00472080 (~7k, thread or timer started by native code).

## KERNEL32 / ntdll / ADVAPI32
- CRT plumbing (hot): TlsGetValue, FlsGetValue, Enter/LeaveCriticalSection, HeapAlloc / HeapFree /
  HeapReAlloc / HeapSize, Get/SetLastError, QueryPerformanceCounter (~160k), Sleep (~34k),
  GetSystemTimeAsFileTime, Encode/DecodePointer.
- Files: CreateFileA/W, ReadFile (~20k), WriteFile (~30k), SetFilePointer, GetFileSize,
  GetFileType, SetEndOfFile, DeleteFileA, MoveFileA, CreateDirectoryA, FindFirst/NextFileA,
  FindClose, GetFullPathNameA, Get/SetCurrentDirectoryA, GetDiskFreeSpace(Ex)A, GetDriveTypeA,
  GetVolumeInformationA, CreateFileMappingA / MapViewOfFile / UnmapViewOfFile, FileTimeTo*.
- Resources: FindResourceA, LoadResource, LockResource, SizeofResource.
- Misc: activation contexts (Create/Activate/DeactivateActCtx), CreateToolhelp32Snapshot +
  Module32First/Next (module scan, WormKit), GetVersion(Ex)A, locale/code page queries,
  GlobalAddAtomA, GlobalAlloc/Lock, LocalAlloc/ReAlloc, environment strings, GetProfileIntA /
  GetProfileStringA (win.ini NetSettings), GetCommandLineA, GetStartupInfoA, GetStdHandle.
- ADVAPI32: RegOpenKey(Ex)A, RegCreateKeyExA, RegQueryValueExA, RegSetValueExA, RegCloseKey,
  CryptAcquireContextA + CryptGenRandom (random seeds; presumably not part of the lockstep, the host
  sends the game seed).
- COM/OLE: CoInitialize, OleInitialize, CoRegisterMessageFilter, CoCreateInstance (shell taskbar
  list: explorerframe, 2 calls), CoUninitialize. InitCommonControlsEx. WTSRegisterSessionNotification.

## Network
- Seen in this session (LAN lobby opened, no network game): WSAStartup, socket, bind,
  WSAAsyncSelect, closesocket, gethostname, gethostbyname, inet_ntoa, htonl, ntohs.
- WSOCK32 imports by ordinal (all 26 to implement): bind 2, closesocket 3, connect 4,
  getpeername 5, getsockname 6, htonl 8, htons 9, inet_addr 10, inet_ntoa 11, ioctlsocket 12,
  listen 13, ntohl 14, ntohs 15, recv 16, recvfrom 17, send 19, sendto 20, setsockopt 21,
  socket 23, gethostbyname 52, gethostname 57, WSAAsyncSelect 101, WSAGetLastError 111,
  WSASetLastError 112, WSAStartup 115, WSACleanup 116; plus WS2_32 WSAAccept. No select: all
  socket events come as window messages (WSAAsyncSelect). WININET for WormNET lists (not seen yet).
- To do: one more inventory session with a LAN game (host and join) to see the hot path.

## Steam
- steam_api: SteamAPI_Init, SteamAPI_RestartAppIfNecessary, SteamApps()->BIsSubscribedApp,
  SteamUtils()->SetOverlayNotificationPosition. Only startup; absent on Android.

## LeadTools (not called in this session)
- LTKRN10N: L_InitBitmap 134, L_ConvertFromDIB 110, L_ConvertToDIB 111, L_FreeBitmap 125,
  L_ColorResBitmap 108 (colour reduction), L_ResampleBitmap 198. LTFIL10N: L_FileInfo 100,
  L_LoadFile 102, L_LoadFileOffset 113, L_SaveFileOffset 112.
- Called through thunks at 0x5F0E8C..0x5F0EC2 from image code around 0x43D5xx, 0x4496xx,
  0x48Axxx-0x4910xx: loading and saving images (map import from a picture, map/thumbnail export).
  Decide when the map editor is exercised: lift the two DLLs into guest space (exact output) or
  write the few calls on stb_image.
