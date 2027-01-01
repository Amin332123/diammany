# MinGW-w64 cross toolchain (Windows x86_64 from Linux).
# Compiler prefix can be overridden with -DMINGW_PREFIX=/path or the
# MINGW_PREFIX environment variable; defaults to the distro location.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_SYSTEM_VERSION 6.1) # Windows 7+

if(NOT DEFINED MINGW_PREFIX)
  if(DEFINED ENV{MINGW_PREFIX})
    set(MINGW_PREFIX "$ENV{MINGW_PREFIX}")
  else()
    set(MINGW_PREFIX "/usr")
  endif()
endif()

find_program(CMAKE_C_COMPILER
  NAMES x86_64-w64-mingw32-gcc
  HINTS "${MINGW_PREFIX}/bin" NO_DEFAULT_PATH)
find_program(CMAKE_CXX_COMPILER
  NAMES x86_64-w64-mingw32-g++
  HINTS "${MINGW_PREFIX}/bin" NO_DEFAULT_PATH)
find_program(CMAKE_RC_COMPILER
  NAMES x86_64-w64-mingw32-windres
  HINTS "${MINGW_PREFIX}/bin" NO_DEFAULT_PATH)
# Fall back to PATH lookup if the prefix layout differs.
if(NOT CMAKE_CXX_COMPILER)
  set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc)
  set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)
  set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)
endif()

if(EXISTS "${MINGW_PREFIX}/x86_64-w64-mingw32")
  set(CMAKE_FIND_ROOT_PATH "${MINGW_PREFIX}/x86_64-w64-mingw32")
endif()
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
add_compile_definitions(_WIN32_WINNT=0x0601)
