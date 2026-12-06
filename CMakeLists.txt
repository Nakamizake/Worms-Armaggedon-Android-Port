cmake_minimum_required(VERSION 3.20)
project(wa_recomp C)

# Stage 1 host: 32-bit Windows, configured from tools\cl32.bat with
#   cmake -G Ninja -B build32 -DCMAKE_C_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=RelWithDebInfo
# (clang-cl = MSYS2 clang64 clang in cl mode, target i686-pc-windows-msvc.)

file(GLOB GEN_SOURCES ${CMAKE_SOURCE_DIR}/src/recomp/gen/*.c)

add_library(wa_gen STATIC ${GEN_SOURCES})
target_include_directories(wa_gen PUBLIC ${CMAKE_SOURCE_DIR}/src/recomp/gen)
# Lifted code: warnings are noise; keep it optimized even in debug builds.
target_compile_options(wa_gen PRIVATE /w /O2)

add_executable(wa_recomp
    src/runtime/main.c
    src/runtime/cpu_state.c
    src/runtime/native_call.c
    src/runtime/manual.c
    src/runtime/mmx_state.c
)
target_link_libraries(wa_recomp PRIVATE wa_gen dbghelp)
# Keep the host image away from WA.exe's preferred base 0x400000, commit the
# whole main-thread stack (the guest stack lives inside it), and keep DEP on:
# callbacks into guest code are caught as execute faults on WA.exe's .text.
target_link_options(wa_recomp PRIVATE
    /BASE:0x10000000 /STACK:0x2000000,0x2000000 /NXCOMPAT /LARGEADDRESSAWARE
    /SUBSYSTEM:CONSOLE)
