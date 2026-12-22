cmake_minimum_required(VERSION 3.5)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(vtatheme C CXX ASM)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -O2 -fno-builtin -std=gnu17 -fno-math-errno")
# (a Release build type would add -O3 after these: measured on the Vita, it made the plugin a third
# bigger and its per-frame work no faster than -O2; -fno-math-errno: sqrtf stays one instruction)
set(CMAKE_C_FLAGS_RELEASE "")
set(CMAKE_CXX_FLAGS_RELEASE "")

# Development builds (-DVTA_DEV=ON): crash markers that switch the plugin off after a crash.
# Releases (the default, and the CI build) are tested on the Vita and have none.
option(VTA_DEV "development build with crash markers" OFF)
if(VTA_DEV)
  add_compile_definitions(VTA_DEV)
endif()
# Measurement builds (-DVTA_BENCH=ON): frame times logged, for comparing builds on the Vita.
option(VTA_BENCH "measurement build" OFF)
if(VTA_BENCH)
  add_compile_definitions(VTA_BENCH)
endif()

add_executable(${PROJECT_NAME} src/main.c src/xml.c src/appdb.c src/paf_wave.c src/picker.c src/tileart.c src/fx.c src/music.c src/video.c src/iconload.c src/page.cpp src/anim.cpp src/settings.c src/vmath.c src/paf_stubs.S)

# Paf's C++ headers (ScePaf-RE, a submodule; build input only, nothing of it is shipped).
set(PAF_RE_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ScePaf-RE/include" CACHE PATH "ScePaf-RE include folder")
target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE ${PAF_RE_INCLUDE})
# (code that runs rarely: theme loading, the picker, Settings, start-up: built small; what runs
# every frame (video.c, fx.c, music.c, anim.cpp, page.cpp) stays -O2: built small, the wave
# drawing measured ~40% slower)
set_source_files_properties(src/settings.c src/xml.c src/picker.c src/main.c src/appdb.c src/iconload.c src/tileart.c src/paf_wave.c
  PROPERTIES COMPILE_OPTIONS "-Os")
target_compile_options(${PROJECT_NAME} PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:-O2;-fno-math-errno;-Wall;-fno-rtti;-fno-exceptions;-fno-builtin;-fshort-wchar;-fno-threadsafe-statics;-fno-sized-deallocation;-fpermissive;-Wno-unused-function;-Wno-sign-compare;-Wno-template-body;-D__declspec(x)=>")

target_link_libraries(${PROJECT_NAME}
  taihen_stub
  SceLibKernel_stub
  SceIofilemgr_stub
  SceKernelThreadMgr_stub
  SceKernelModulemgr_stub
  SceSysmem_stub
  SceGxm_stub_weak
  SceAudio_stub
  SceMotion_stub_weak
  SceCtrl_stub_weak
  z
  gcc
)

set_target_properties(${PROJECT_NAME}
  PROPERTIES LINK_FLAGS "-Wl,-q -nostdlib -nostartfiles"
  COMPILE_FLAGS "-D__PSP2_USER__"
)

vita_create_self(${PROJECT_NAME}.suprx ${PROJECT_NAME}
  CONFIG exports.yml
  UNSAFE
  STRIPPED
  REL_OPTIMIZE
)
