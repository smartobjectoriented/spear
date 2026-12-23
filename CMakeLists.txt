cmake_minimum_required(VERSION 3.20)

project(spearka LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(SPEARKA_GC "Collect memory with the Boehm collector (OFF: never free, for sanitizer runs)" ON)
option(SPEARKA_BUILD_TESTS "Build the test programs" ON)
option(SPEARKA_WERROR "Treat warnings as errors" OFF)

list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
include(SpearkaBlock)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
pkg_check_modules(PCRE2 REQUIRED IMPORTED_TARGET libpcre2-8)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(LIBXML2 REQUIRED IMPORTED_TARGET libxml-2.0)
pkg_check_modules(OPENSSL REQUIRED IMPORTED_TARGET openssl)

if(SPEARKA_GC)
  pkg_check_modules(BDWGC REQUIRED IMPORTED_TARGET bdw-gc)
endif()

if(SPEARKA_BUILD_TESTS)
  enable_testing()

  # The project-content overlay and the source-backed session start are shell,
  # with no C++ to compile; the test drives both with temporary fixtures.

  add_test(NAME shell_project_content
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/src/client/tests/test_project_content.sh
            ${CMAKE_CURRENT_SOURCE_DIR})

  # The launcher binds the machine's registry and its trees; the test runs its
  # functions on fixtures, without docker.

  add_test(NAME shell_registry_mounts
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/src/client/tests/test_registry_mounts.sh
            ${CMAKE_CURRENT_SOURCE_DIR})

  add_test(NAME shell_embed_remote
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/src/client/tests/test_embed_remote_launcher.sh
            ${CMAKE_CURRENT_SOURCE_DIR})

  add_test(NAME shell_image_launcher
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/src/client/tests/test_image_launcher.sh
            ${CMAKE_CURRENT_SOURCE_DIR})

  add_test(NAME shell_editor_launcher
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/src/client/tests/test_editor_launcher.sh
            ${CMAKE_CURRENT_SOURCE_DIR})

  add_test(NAME shell_former_names
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/src/client/tests/test_former_names.sh
            ${CMAKE_CURRENT_SOURCE_DIR})

  # The VS Code extension, where this machine has a Node recent enough.

  find_program(NODE_PROGRAM node)

  if(NODE_PROGRAM)
    execute_process(COMMAND ${NODE_PROGRAM} -p process.versions.node OUTPUT_VARIABLE NODE_VERSION)
  endif()

  if(NODE_VERSION AND NODE_VERSION VERSION_GREATER_EQUAL 20)
    add_test(NAME node_vscode_extension
      COMMAND ${NODE_PROGRAM} --test ${CMAKE_CURRENT_SOURCE_DIR}/client/extensions/vscode/test/test.js)
  endif()
endif()

# Every program lands in bin/ at the top of the checkout, whatever the build
# directory, where the launchers and sp_app_program() find it.

set(SPEARKA_BIN_DIR ${CMAKE_SOURCE_DIR}/bin CACHE PATH "Directory of the built programs")

add_subdirectory(src)
