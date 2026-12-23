# =============================================================================
# Full Tilt! Pinball (Maxis / Cinematronics, 1996) - static recompilation host
# (32-bit, MSVC x86). Four programs, four executables, one host.c.
#
#   py -3 tools/rebase.py && py -3 tools/catalog.py && py -3 run_lift.py
#   build.cmd                # vcvarsall amd64_x86 + CMake + Ninja -> build/*.exe
#   build\fulltilt.exe --run # the launcher; build\cadet.exe --run is one table
# =============================================================================
cmake_minimum_required(VERSION 3.20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(fulltilt C)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "the host must be 32-bit: use build.cmd (vcvarsall amd64_x86)")
endif()
if(NOT MSVC)
  message(FATAL_ERROR "runtime/native32 is MSVC x86 inline assembly")
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout")
include("${PCRECOMP}/cmake/pcrecomp_present.cmake")
option(PCRECOMP_GEN_OPT "optimise the generated C" ON)
include(${PCRECOMP}/cmake/pcrecomp_gen.cmake)
set(FT_GEN_OPTIONS "/O1" CACHE STRING "extra compile options for the generated C (e.g. /O1)")
option(FT_TRACE "record a ring buffer of lifted function entries" OFF)

# program(<target> <guest exe> <its folder under game/, with a leading \\, or ""> <title>)
function(program name exe dir title)
  add_executable(${name}
    src/runtime/host.c
    ${PCRECOMP}/runtime/native32/native32.c
    ${PCRECOMP}/runtime/native32/modules32.c
    ${PCRECOMP}/runtime/recomp32/image_loader.c
    ${PCRECOMP}/runtime/recomp32/recomp_trace.c)
  string(TOUPPER ${name} mod)
  set(gen "${CMAKE_SOURCE_DIR}/src/recomp/gen/${mod}")
  pcrecomp_gen_sources(${name} DIR ${gen} OPTIONS ${FT_GEN_OPTIONS})
  target_include_directories(${name} PRIVATE
    src/runtime ${gen} ${PCRECOMP}/runtime ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32)
  target_compile_definitions(${name} PRIVATE RECOMP_RETADDR=0u _CRT_SECURE_NO_WARNINGS
    RECOMP_FLAT_MEMORY RECOMP_LOCAL_REGS
    "PROG_NAME=\"${name}\"" "PROG_EXE=\"${exe}\"" "PROG_DIR=\"${dir}\"" "PROG_TITLE=\"${title}\"")
  if(FT_TRACE)
    target_compile_definitions(${name} PRIVATE RECOMP_TRACE=1)
  endif()
  # Linked high and not relocatable, so the guest's 0x00400000.. is free.
  # /NXCOMPAT is load-bearing: a native call into guest code faults, and that
  # fault is the callback trampoline. A 256 KB first stack
  # (native32_hold_image); the guest runs on a 16 MB thread.
  target_link_options(${name} PRIVATE /BASE:0x70000000 /FIXED:NO /DYNAMICBASE:NO
    /NXCOMPAT /LARGEADDRESSAWARE /STACK:0x40000 /MANIFESTUAC:NO)
  pcrecomp_present(${name})
  target_link_libraries(${name} PRIVATE user32 gdi32 shell32 kernel32 advapi32 winmm dwmapi ole32 uuid dxguid
    psapi dsound msacm32 version comctl32)
endfunction()

program(fulltilt FULLTILT.EXE ""         "Full Tilt!")
target_compile_definitions(fulltilt PRIVATE PROG_LAUNCHER)
program(cadet    CADET.EXE    "\\\\CADET"  "Full Tilt! - Space Cadet")
program(dragon   DRAGON.EXE   "\\\\DRAGON" "Full Tilt! - Dragon's Keep")
program(pirates  PIRATES.EXE  "\\\\PIRATE" "Full Tilt! - Skulduggery")

# A controller for the tests (tools/fakepad.c); only when asked for.
add_library(xinput1_4 SHARED EXCLUDE_FROM_ALL tools/fakepad.c)
