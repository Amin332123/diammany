cmake_minimum_required(VERSION 3.16)
project(diammany CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF) # strict C++20: no GNU extensions (MSVC parity)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(ENGINE_BUILD_TESTS "Build unit tests" ON)
option(ENGINE_BUILD_BENCH "Build benchmark" ON)
option(ENGINE_ENABLE_LTO "Link-time optimization in Release" OFF)

# Safe baseline for old CPUs: optimization in Release only, NO -march=native.
# AVX2/FMA kernels are selected at runtime only when the CPU supports them
# (see kernels.cpp). Debug/sanitizer builds keep their own flags.
function(engine_apply_flags target)
  if(MSVC)
    target_compile_options(${target} PRIVATE
      /W4 /wd4100 /permissive-
      $<$<CONFIG:Release>:/O2>)
    # Static CRT so the .exe runs without VC redistributables.
    set_target_properties(${target} PROPERTIES
      MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  else()
    target_compile_options(${target} PRIVATE
      -Wall -Wextra -Wpedantic -Wno-unused-parameter
      $<$<CONFIG:Release>:-O3>
      $<$<CONFIG:RelWithDebInfo>:-O2>)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      target_compile_options(${target} PRIVATE -fstack-protector-strong)
      target_compile_definitions(${target} PRIVATE
        $<$<CONFIG:Release>:_FORTIFY_SOURCE=2>)
    endif()
  endif()
  if(WIN32)
    target_compile_definitions(${target} PRIVATE _WIN32_WINNT=0x0601 WIN32_LEAN_AND_MEAN)
  endif()
  if(ENGINE_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ipo_ok OUTPUT ipo_msg)
    if(ipo_ok)
      set_target_properties(${target} PROPERTIES
        INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    else()
      message(WARNING "LTO requested but not supported: ${ipo_msg}")
    endif()
  endif()
endfunction()

add_library(engine_core
  src/gguf.cpp
  src/kernels.cpp
  src/tokenizer.cpp
  src/model.cpp
  src/json.cpp
  src/generate.cpp)
target_include_directories(engine_core PUBLIC include)
find_package(Threads REQUIRED)
target_link_libraries(engine_core PRIVATE Threads::Threads)
engine_apply_flags(engine_core)

# Embedded tiny demo model (generated header, committed to the repo).
# Re-run configure if the header appears/disappears after first configure.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/src/demo_model.h)
add_executable(engine src/main.cpp)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/demo_model.h)
  target_compile_definitions(engine PRIVATE ENGINE_HAVE_DEMO_MODEL)
  target_include_directories(engine PRIVATE src)
endif()
target_link_libraries(engine PRIVATE engine_core)
set_target_properties(engine PROPERTIES OUTPUT_NAME "engine-core")
engine_apply_flags(engine)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  if(MINGW)
    # Fully static: no libwinpthread-1.dll / libstdc++-6.dll dependency, so
    # the .exe runs on a clean Windows install.
    target_link_options(engine PRIVATE -static -static-libstdc++ -static-libgcc)
  else()
    target_link_options(engine PRIVATE -static-libstdc++ -static-libgcc)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      target_link_options(engine PRIVATE -pie -Wl,-z,relro,-z,now)
    endif()
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS engine RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(ENGINE_BUILD_TESTS)
  add_executable(engine_tests tests/test_main.cpp)
  target_link_libraries(engine_tests PRIVATE engine_core)
  engine_apply_flags(engine_tests)

  add_executable(engine_audit_tests tests/test_audit.cpp)
  target_link_libraries(engine_audit_tests PRIVATE engine_core)
  engine_apply_flags(engine_audit_tests)

  enable_testing()
  add_test(NAME unit COMMAND engine_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures)
  add_test(NAME audit COMMAND engine_audit_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures)
endif()

if(ENGINE_BUILD_BENCH)
  add_executable(engine_bench tests/bench_main.cpp)
  target_link_libraries(engine_bench PRIVATE engine_core)
  engine_apply_flags(engine_bench)
endif()
