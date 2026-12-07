cmake_minimum_required(VERSION 3.20)
project(wa_port C)

# Stage 2 host: portable (64-bit desktop first, then Android). On this PC:
#   cmake -G Ninja -S port -B build64 -DCMAKE_C_COMPILER=clang
#         -DCMAKE_PREFIX_PATH=C:/msys64/clang64
#   ninja -C build64
# (MSYS2 clang64 toolchain with its SDL3 package.)
# Android: tools/android_build.sh (NDK toolchain, SDL3 from the SDL3-devel android .aar).

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(SDL3 REQUIRED CONFIG)

# Lockstep with PC players needs the same float results as x86: no fused
# multiply-add, wrapping integer math, x86's signed char (ARM's is unsigned), and no
# aliasing assumptions about guest
# memory.
set(WA_SAFE_FLAGS -ffp-contract=off -fno-strict-aliasing -fwrapv -fsigned-char)

file(GLOB GEN_SOURCES ${ROOT}/src/recomp/gen/*.c)
add_library(wa_gen STATIC ${GEN_SOURCES})
target_include_directories(wa_gen PUBLIC ${ROOT}/src/recomp/gen)
target_compile_options(wa_gen PRIVATE -O2 -w ${WA_SAFE_FLAGS})

file(GLOB PORT_SOURCES ${ROOT}/src/port/*.c ${ROOT}/src/w32/*.c ${ROOT}/src/host/*.c)
if(ANDROID)
    # SDLActivity loads libmain.so and calls SDL_main (main.c includes SDL_main.h).
    add_library(wa_port SHARED ${PORT_SOURCES} ${ROOT}/src/runtime/mmx_state.c)
    set_target_properties(wa_port PROPERTIES OUTPUT_NAME main)
else()
    add_executable(wa_port ${PORT_SOURCES} ${ROOT}/src/runtime/mmx_state.c)
endif()
target_include_directories(wa_port PRIVATE ${ROOT}/src/port ${ROOT}/src/w32 ${ROOT}/src/host)
target_compile_options(wa_port PRIVATE -Wall -Wno-unused-function ${WA_SAFE_FLAGS})
target_link_libraries(wa_port PRIVATE wa_gen SDL3::SDL3)
if(ANDROID)
    target_link_libraries(wa_port PRIVATE log android)
endif()
if(WIN32)
    # Lifted code keeps a host frame per guest frame: give the game thread room.
    target_link_options(wa_port PRIVATE -Wl,--stack,0x4000000)
    target_link_libraries(wa_port PRIVATE ws2_32)
    # SDL3 needs the libiconv built with it, beside the exe: another libiconv-2.dll on
    # PATH (Git's, on msvcrt) sets errno in the wrong C runtime, and SDL then cuts
    # UTF-8 -> UTF-16 paths short at random (the game folder "disappears").
    get_filename_component(WA_CC_DIR ${CMAKE_C_COMPILER} DIRECTORY)
    find_file(WA_ICONV_DLL libiconv-2.dll HINTS ${WA_CC_DIR} NO_DEFAULT_PATH)
    add_custom_command(TARGET wa_port POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3::SDL3-shared>
                $<TARGET_FILE_DIR:wa_port>)
    if(WA_ICONV_DLL)
        add_custom_command(TARGET wa_port POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${WA_ICONV_DLL} $<TARGET_FILE_DIR:wa_port>)
    else()
        message(WARNING "libiconv-2.dll not found next to the compiler: copy SDL3's libiconv beside wa_port.exe")
    endif()
endif()
