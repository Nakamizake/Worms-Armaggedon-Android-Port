cmake_minimum_required(VERSION 3.20)
project(wa_port C)

# Stage 2 host: portable (64-bit desktop first, then Android). On this PC:
#   cmake -G Ninja -S port -B build64 -DCMAKE_C_COMPILER=clang
#         -DCMAKE_PREFIX_PATH=C:/msys64/clang64
#   ninja -C build64
# (MSYS2 clang64 toolchain with its SDL3 package.)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(SDL3 REQUIRED CONFIG)

# Lockstep with PC players needs the same float results as x86: no fused
# multiply-add, wrapping integer math, and no aliasing assumptions about guest
# memory.
set(WA_SAFE_FLAGS -ffp-contract=off -fno-strict-aliasing -fwrapv)

file(GLOB GEN_SOURCES ${ROOT}/src/recomp/gen/*.c)
add_library(wa_gen STATIC ${GEN_SOURCES})
target_include_directories(wa_gen PUBLIC ${ROOT}/src/recomp/gen)
target_compile_options(wa_gen PRIVATE -O2 -w ${WA_SAFE_FLAGS})

file(GLOB PORT_SOURCES ${ROOT}/src/port/*.c ${ROOT}/src/w32/*.c ${ROOT}/src/host/*.c)
add_executable(wa_port ${PORT_SOURCES} ${ROOT}/src/runtime/mmx_state.c)
target_include_directories(wa_port PRIVATE ${ROOT}/src/port ${ROOT}/src/w32 ${ROOT}/src/host)
target_compile_options(wa_port PRIVATE -Wall -Wno-unused-function ${WA_SAFE_FLAGS})
target_link_libraries(wa_port PRIVATE wa_gen SDL3::SDL3)
if(WIN32)
    # Lifted code keeps a host frame per guest frame: give the game thread room.
    target_link_options(wa_port PRIVATE -Wl,--stack,0x4000000)
    add_custom_command(TARGET wa_port POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3::SDL3-shared>
                $<TARGET_FILE_DIR:wa_port>)
endif()
