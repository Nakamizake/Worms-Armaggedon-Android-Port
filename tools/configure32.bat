@echo off
rem Configure the stage 1 (Windows x86) build in build32\.
rem clang-cl is MSYS2 clang64's clang.exe copied to local\bin\clang-cl.exe (cl driver
rem mode comes from the name). A copy looks for clang's own headers next to itself and,
rem not finding them, silently falls back to MSVC's vadefs.h: inlined varargs then read
rem garbage (printf("%s") crashed before main). -resource-dir points it back at MSYS2.
rem Usage: tools\configure32.bat   then   tools\cl32.bat ninja -C build32
setlocal
set ROOT=%~dp0..
if not exist "%ROOT%\local\bin\clang-cl.exe" (
  mkdir "%ROOT%\local\bin" 2>nul
  copy /y C:\msys64\clang64\bin\clang.exe "%ROOT%\local\bin\clang-cl.exe" >nul || exit /b 1
)
call "%~dp0cl32.bat" cmake -G Ninja -S "%ROOT%" -B "%ROOT%\build32" ^
  -DCMAKE_C_COMPILER="%ROOT%\local\bin\clang-cl.exe" ^
  -DCMAKE_LINKER=lld-link ^
  "-DCMAKE_C_FLAGS=--target=i686-pc-windows-msvc /clang:-resource-dir=C:/msys64/clang64/lib/clang/23 /D_CRT_SECURE_NO_WARNINGS" ^
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
