@echo off
rem Run a command inside the MSVC x86 (32-bit) environment, e.g.
rem   tools\cl32.bat ninja -C build32
rem Uses VS 2022 Community; clang comes from MSYS2 clang64 (clang --driver-mode=cl,
rem target i686-pc-windows-msvc).
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul || exit /b 1
set "PATH=C:\msys64\clang64\bin;%PATH%"
%*
