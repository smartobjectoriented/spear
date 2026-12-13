# One architecture block is one directory and one object library: every .c
# file directly in the directory belongs to it. A sub-block has its own
# CMakeLists.txt and its own library.

set(SPEAR_WARNINGS -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

if(SPEAR_WERROR)
  list(APPEND SPEAR_WARNINGS -Werror)
endif()

# spear_block(<name> <component>): <component> is client or server, and
# selects the include root and the list the block is linked into.

function(spear_block name component)
  file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.c)

  if(NOT sources)
    return()
  endif()

  add_library(spear_${name} OBJECT ${sources})
  target_include_directories(spear_${name} PUBLIC ${CMAKE_SOURCE_DIR}/${component})
  target_link_libraries(spear_${name} PUBLIC spsupport)
  target_compile_options(spear_${name} PRIVATE ${SPEAR_WARNINGS})
  set_property(GLOBAL APPEND PROPERTY SPEAR_${component}_BLOCKS spear_${name})

  # A source file declares the programs it is the entry point of:
  #   SP_PROGRAM("spear-index", index_dir_main)

  foreach(source ${sources})
    file(STRINGS ${source} programs REGEX "^SP_PROGRAM\\(")

    foreach(line ${programs})
      string(REGEX MATCH "\"([^\"]+)\"[ \t]*,[ \t]*([A-Za-z0-9_]+)" _ "${line}")
      set_property(GLOBAL APPEND PROPERTY SPEAR_${component}_PROGRAMS "${CMAKE_MATCH_1}=${CMAKE_MATCH_2}")
    endforeach()
  endforeach()
endfunction()

# Links every block of a component into one static library and builds the
# programs its sources declared.

function(spear_component component)
  get_property(blocks GLOBAL PROPERTY SPEAR_${component}_BLOCKS)
  get_property(programs GLOBAL PROPERTY SPEAR_${component}_PROGRAMS)

  if(NOT blocks)
    return()
  endif()

  set(objects)

  foreach(block ${blocks})
    list(APPEND objects $<TARGET_OBJECTS:${block}>)
  endforeach()

  add_library(spear${component} STATIC ${objects})
  target_include_directories(spear${component} PUBLIC ${CMAKE_SOURCE_DIR}/${component})
  target_link_libraries(spear${component} PUBLIC spsupport)

  foreach(program ${programs})
    string(REPLACE "=" ";" parts "${program}")
    list(GET parts 0 exe)
    list(GET parts 1 SPEAR_ENTRY)
    configure_file(${CMAKE_SOURCE_DIR}/cmake/program_main.c.in
                   ${CMAKE_BINARY_DIR}/programs/${exe}.c @ONLY)
    add_executable(${exe} ${CMAKE_BINARY_DIR}/programs/${exe}.c)
    target_link_libraries(${exe} PRIVATE spear${component})
    set_target_properties(${exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    install(TARGETS ${exe} RUNTIME DESTINATION bin)
  endforeach()
endfunction()

# Every test_*.c in the directory is one ctest program. Another .c file
# that declares an SP_PROGRAM is a helper the tests start: it is built next
# to them, where sp_app_program() finds it, before any test runs.

function(spear_tests component)
  if(NOT SPEAR_BUILD_TESTS)
    return()
  endif()

  file(GLOB tests CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test_*.c)
  file(GLOB helpers CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.c)
  set(helper_targets)

  if(tests)
    list(REMOVE_ITEM helpers ${tests})
  endif()

  foreach(source ${helpers})
    file(STRINGS ${source} programs REGEX "^SP_PROGRAM\\(")

    foreach(line ${programs})
      string(REGEX MATCH "\"([^\"]+)\"[ \t]*,[ \t]*([A-Za-z0-9_]+)" _ "${line}")
      set(exe ${CMAKE_MATCH_1})
      set(SPEAR_ENTRY ${CMAKE_MATCH_2})
      configure_file(${CMAKE_SOURCE_DIR}/cmake/program_main.c.in
                     ${CMAKE_BINARY_DIR}/programs/${exe}.c @ONLY)
      add_executable(${exe} ${CMAKE_BINARY_DIR}/programs/${exe}.c ${source})

      if(TARGET spear${component})
        target_link_libraries(${exe} PRIVATE spear${component})
      else()
        target_link_libraries(${exe} PRIVATE spsupport)
      endif()

      target_compile_options(${exe} PRIVATE ${SPEAR_WARNINGS})
      set_target_properties(${exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
      list(APPEND helper_targets ${exe})
    endforeach()
  endforeach()

  foreach(source ${tests})
    get_filename_component(test ${source} NAME_WE)
    add_executable(${component}_${test} ${source})

    if(TARGET spear${component})
      target_link_libraries(${component}_${test} PRIVATE spear${component})
    else()
      target_link_libraries(${component}_${test} PRIVATE spsupport)
    endif()

    target_compile_options(${component}_${test} PRIVATE ${SPEAR_WARNINGS})

    if(helper_targets)
      add_dependencies(${component}_${test} ${helper_targets})
    endif()

    set_target_properties(${component}_${test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
    add_test(NAME ${component}_${test} COMMAND ${component}_${test}
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  endforeach()
endfunction()

# spear_tools(<name>): the build and documentation tools of one directory.
# Every .c file but the tests goes into one object library; a file declares
# its program with SP_PROGRAM as a block does, and every test_*.c is one
# ctest program. Tools may use the client library.

function(spear_tools name)
  file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.c)
  file(GLOB tests CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test_*.c)

  if(tests)
    list(REMOVE_ITEM sources ${tests})
  endif()

  if(NOT sources)
    return()
  endif()

  add_library(spear_tools_${name} OBJECT ${sources})
  target_include_directories(spear_tools_${name} PUBLIC ${CMAKE_SOURCE_DIR})
  target_link_libraries(spear_tools_${name} PUBLIC spearclient)
  target_compile_options(spear_tools_${name} PRIVATE ${SPEAR_WARNINGS})

  foreach(source ${sources})
    file(STRINGS ${source} programs REGEX "^SP_PROGRAM\\(")

    foreach(line ${programs})
      string(REGEX MATCH "\"([^\"]+)\"[ \t]*,[ \t]*([A-Za-z0-9_]+)" _ "${line}")
      set(exe ${CMAKE_MATCH_1})
      set(SPEAR_ENTRY ${CMAKE_MATCH_2})
      configure_file(${CMAKE_SOURCE_DIR}/cmake/program_main.c.in
                     ${CMAKE_BINARY_DIR}/programs/${exe}.c @ONLY)
      add_executable(${exe} ${CMAKE_BINARY_DIR}/programs/${exe}.c)
      target_link_libraries(${exe} PRIVATE spear_tools_${name})
      set_target_properties(${exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
      install(TARGETS ${exe} RUNTIME DESTINATION bin)
    endforeach()
  endforeach()

  if(NOT SPEAR_BUILD_TESTS)
    return()
  endif()

  foreach(source ${tests})
    get_filename_component(test ${source} NAME_WE)
    add_executable(tools_${name}_${test} ${source})
    target_link_libraries(tools_${name}_${test} PRIVATE spear_tools_${name})
    target_compile_options(tools_${name}_${test} PRIVATE ${SPEAR_WARNINGS})
    set_target_properties(tools_${name}_${test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
    add_test(NAME tools_${name}_${test} COMMAND tools_${name}_${test}
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  endforeach()
endfunction()
