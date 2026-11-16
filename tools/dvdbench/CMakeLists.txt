# dvdbench: measures software MPEG-2 and AC-3 decoding on the Vita: FFmpeg's decoders as the
# reference, and our own MPEG-2 decoder (src/core/mpeg2dec.c). A test app only; it is
# not part of the player and is never shipped.
#   tools/dvdbench/build_ffmpeg.sh
#   cmake -S tools/dvdbench -B build/dvdbench/app && cmake --build build/dvdbench/app
cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED ENV{VITASDK})
  set(ENV{VITASDK} "$ENV{HOME}/vitasdk")
endif()
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
endif()

project(dvdbench C)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(TOP ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(FF ${TOP}/build/dvdbench/ffmpeg)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O2 -mcpu=cortex-a9 -mfpu=neon -Wall")

add_executable(dvdbench dvdbench.c ${TOP}/src/core/font8x8.c ${TOP}/src/core/mpeg2dec.c)
target_include_directories(dvdbench PRIVATE ${FF}/include ${TOP}/src/core)
target_link_libraries(dvdbench
  ${FF}/lib/libavformat.a
  ${FF}/lib/libavcodec.a
  ${FF}/lib/libavutil.a
  pthread
  m
  SceDisplay_stub
  SceCtrl_stub
  ScePower_stub
)

# FFmpeg's worker threads go through __wrap_pthread_create (stack size and core pinning).
target_link_options(dvdbench PRIVATE "-Wl,--wrap=pthread_create")

vita_create_self(dvdbench.self dvdbench)
vita_create_vpk(dvdbench.vpk DVDB00001 dvdbench.self
  VERSION 01.00
  NAME "DVD Bench"
)
