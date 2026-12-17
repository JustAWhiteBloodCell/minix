# A small CMake project for the cmake suite: a shared library, a program
# in C++ that uses it and threads, and a static program in C. The harness
# builds it with minix/cmake/minix-amd64.cmake and runs the programs on a
# node.
cmake_minimum_required(VERSION 3.16)
project(mxh_cmake C CXX)

# CMake must know the C++ standards of the compiler (Clang).
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Minix")
  message(FATAL_ERROR "CMAKE_SYSTEM_NAME is ${CMAKE_SYSTEM_NAME}, not Minix")
endif()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)

add_library(square SHARED square.c)
set_target_properties(square PROPERTIES VERSION 1.0 SOVERSION 1)

add_executable(threads threads.cpp)
target_link_libraries(threads square Threads::Threads ZLIB::ZLIB)
set_target_properties(threads PROPERTIES
  BUILD_RPATH_USE_ORIGIN ON BUILD_RPATH "\$ORIGIN")

add_executable(hello hello.c)
target_link_options(hello PRIVATE -static)
