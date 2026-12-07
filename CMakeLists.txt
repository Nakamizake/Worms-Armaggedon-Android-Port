cmake_minimum_required(VERSION 3.20)
project(wa_recomp C)

# Stage 1 host: 32-bit Windows. Configure with tools\configure32.bat, build with
#   tools\cl32.bat ninja -C build32
# (clang-cl = MSYS2 clang64 clang in cl mode, target i686-pc-windows-msvc.)

file(GLOB GEN_SOURCES ${CMAKE_SOURCE_DIR}/src/recomp/gen/*.c)

add_library(wa_gen STATIC ${GEN_SOURCES})
target_include_directories(wa_gen PUBLIC ${CMAKE_SOURCE_DIR}/src/recomp/gen)
# Lifted code: warnings are noise; keep it optimized even in debug builds.
target_compile_options(wa_gen PRIVATE /w /O2)

# Runtime + lifted code. Loaded by the stub; copies WA.exe over the stub's image.
add_library(wa_core SHARED
    src/runtime/main.c
    src/runtime/cpu_state.c
    src/runtime/native_call.c
    src/runtime/manual.c
    src/runtime/ai_coroutine.c
    src/runtime/mmx_state.c
)
target_link_libraries(wa_core PRIVATE wa_gen dbghelp)
# Above WA.exe's range. DEP stays on (the stub links /NXCOMPAT): callbacks into
# guest code are caught as execute faults on WA.exe's .text.
target_link_options(wa_core PRIVATE /BASE:0x10000000)

# The stub owns 0x400000..0xD90000 so nothing else can take WA.exe's range.
# Fixed base, no CRT. Its main-thread stack is reserved large: the guest stack
# (4 MB) and the host frames below it both live there (native_call.c commits it).
# Its manifest matches WA.exe's (see the file): no UAC trustInfo, so the
# game's win.ini settings come from the same VirtualStore copy.
add_executable(wa_recomp src/stub/stub.c src/stub/wa_recomp.manifest)
target_compile_options(wa_recomp PRIVATE /GS- /O1)
target_link_options(wa_recomp PRIVATE
    /BASE:0x400000 /FIXED /DYNAMICBASE:NO /NXCOMPAT /LARGEADDRESSAWARE
    /ENTRY:stub_entry /NODEFAULTLIB /STACK:0x2000000 /SUBSYSTEM:CONSOLE
    /MANIFESTUAC:NO)
target_link_libraries(wa_recomp PRIVATE kernel32)
add_dependencies(wa_recomp wa_core)
