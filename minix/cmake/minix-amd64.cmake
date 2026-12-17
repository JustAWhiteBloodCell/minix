# A CMake toolchain file for cross builds to MINIX-CS on amd64.
#
# Usage:
#   cmake -DCMAKE_TOOLCHAIN_FILE=<repo>/minix/cmake/minix-amd64.cmake \
#         -DMINIX_OBJDIR=<object directory of the build> <source>
#
# MINIX_OBJDIR is the object directory of "mxh build --arch amd64" (for
# example .mxh/obj.amd64-smp in the repository). It has the cross tools
# (tooldir.*) and the installed system (destdir.amd64), which is the
# sysroot. The default is .mxh/obj.amd64-smp, then .mxh/obj.amd64.

set(CMAKE_SYSTEM_NAME Minix)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}")

# try_compile() runs CMake again in a new project: give it the variable.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES MINIX_OBJDIR)

if(NOT MINIX_OBJDIR)
  foreach(dir obj.amd64-smp obj.amd64)
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../.mxh/${dir}/destdir.amd64")
      get_filename_component(MINIX_OBJDIR
        "${CMAKE_CURRENT_LIST_DIR}/../../.mxh/${dir}" ABSOLUTE)
      break()
    endif()
  endforeach()
endif()
if(NOT MINIX_OBJDIR OR NOT EXISTS "${MINIX_OBJDIR}/destdir.amd64")
  message(FATAL_ERROR "Set MINIX_OBJDIR to the object directory of an amd64 build")
endif()

file(GLOB _minix_tooldir "${MINIX_OBJDIR}/tooldir.*")
list(GET _minix_tooldir 0 _minix_tooldir)
set(_minix_prefix "${_minix_tooldir}/bin/x86_64-elf64-minix-")

set(CMAKE_SYSROOT "${MINIX_OBJDIR}/destdir.amd64")
set(CMAKE_C_COMPILER "${_minix_prefix}clang")
set(CMAKE_CXX_COMPILER "${_minix_prefix}clang++")
set(CMAKE_AR "${_minix_prefix}ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "${_minix_prefix}ranlib" CACHE FILEPATH "")
set(CMAKE_NM "${_minix_prefix}nm" CACHE FILEPATH "")
set(CMAKE_LINKER "${_minix_prefix}ld" CACHE FILEPATH "")

# Find programs on the host; find libraries, headers and packages only in
# the sysroot.
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
