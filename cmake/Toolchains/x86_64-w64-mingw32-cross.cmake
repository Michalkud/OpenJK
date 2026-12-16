# 64-bit Windows cross build with mingw-w64 on macOS or Linux (e.g. brew install mingw-w64).
# Unlike x86_64-w64-mingw32.cmake it lets CMake identify the compiler, so the 64-bit file names (x86_64) come out right.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(TOOLCHAIN_PREFIX x86_64-w64-mingw32)
find_program(CMAKE_C_COMPILER ${TOOLCHAIN_PREFIX}-gcc REQUIRED)
find_program(CMAKE_CXX_COMPILER ${TOOLCHAIN_PREFIX}-g++ REQUIRED)
find_program(CMAKE_RC_COMPILER ${TOOLCHAIN_PREFIX}-windres REQUIRED)
get_filename_component(_mingw_bin "${CMAKE_C_COMPILER}" REALPATH)
get_filename_component(_mingw_root "${_mingw_bin}/../.." ABSOLUTE)
set(CMAKE_FIND_ROOT_PATH "${_mingw_root}/toolchain-x86_64/${TOOLCHAIN_PREFIX}" "${_mingw_root}/${TOOLCHAIN_PREFIX}" /usr/${TOOLCHAIN_PREFIX})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
