cmake_minimum_required(VERSION 3.20)

project(spear LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(SPEAR_GC "Collect memory with the Boehm collector (OFF: never free, for sanitizer runs)" ON)
option(SPEAR_BUILD_TESTS "Build the test programs" ON)
option(SPEAR_WERROR "Treat warnings as errors" OFF)

list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
include(SpearBlock)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
pkg_check_modules(PCRE2 REQUIRED IMPORTED_TARGET libpcre2-8)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(LIBXML2 REQUIRED IMPORTED_TARGET libxml-2.0)
pkg_check_modules(OPENSSL REQUIRED IMPORTED_TARGET openssl)
pkg_check_modules(LIBEDIT REQUIRED IMPORTED_TARGET libedit)

if(SPEAR_GC)
  pkg_check_modules(BDWGC REQUIRED IMPORTED_TARGET bdw-gc)
endif()

if(SPEAR_BUILD_TESTS)
  enable_testing()
endif()

add_subdirectory(support)
add_subdirectory(client)
add_subdirectory(server)

# Build and documentation tools; they use the client library.

if(TARGET spearclient)
  add_subdirectory(scripts/docker)
  add_subdirectory(doc/design)
endif()
