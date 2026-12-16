# One architecture block is one directory and one object library: every .cpp
# file directly in the directory belongs to it. Headers live under
# src/include/<component>/, and every source includes them as
# <component/block/file.h>. A program is a directory too (spear_program()).

set(SPEAR_WARNINGS -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

if(SPEAR_WERROR)
  list(APPEND SPEAR_WARNINGS -Werror)
endif()

# spear_block(<name> <component>): <component> is client, server or tools,
# and names the library the block goes into.

function(spear_block name component)
  file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
  file(GLOB tests CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp)

  if(tests)
    list(REMOVE_ITEM sources ${tests})
    set_property(GLOBAL APPEND PROPERTY SPEAR_${component}_TESTS ${tests})
  endif()

  if(NOT sources)
    return()
  endif()

  add_library(spear_${component}_${name} OBJECT ${sources})

  if(component STREQUAL "tools")
    target_link_libraries(spear_${component}_${name} PUBLIC spearclient)
  else()
    target_link_libraries(spear_${component}_${name} PUBLIC spearcommon)
  endif()

  target_compile_options(spear_${component}_${name} PRIVATE ${SPEAR_WARNINGS})
  set_property(GLOBAL APPEND PROPERTY SPEAR_${component}_BLOCKS spear_${component}_${name})
endfunction()

# spear_program(<component>): the directory of one program, named after the
# executable (src/client/spear-chat/). Its .cpp files are the code only this
# program runs, the main() at the end of one of them (SP_PROGRAM). The
# executable is built from them; they also go into the component's library
# like a block's, where the tests reach them. The executable lands in bin/.

function(spear_program component)
  get_filename_component(exe ${CMAKE_CURRENT_SOURCE_DIR} NAME)
  spear_block(${exe} ${component})
  add_executable(${exe} $<TARGET_OBJECTS:spear_${component}_${exe}>)
  target_link_libraries(${exe} PRIVATE spear${component})
  set_target_properties(${exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${SPEAR_BIN_DIR})
  install(TARGETS ${exe} RUNTIME DESTINATION bin)
endfunction()

# Links every block and program directory of a component into the static
# library spear<component>. Tests a block directory holds (test_*.cpp) are
# built against the library.

function(spear_component component)
  get_property(blocks GLOBAL PROPERTY SPEAR_${component}_BLOCKS)
  get_property(tests GLOBAL PROPERTY SPEAR_${component}_TESTS)
  set(objects)

  foreach(block ${blocks})
    list(APPEND objects $<TARGET_OBJECTS:${block}>)
  endforeach()

  add_library(spear${component} STATIC ${objects})

  if(component STREQUAL "tools")
    target_link_libraries(spear${component} PUBLIC spearclient)
  else()
    target_link_libraries(spear${component} PUBLIC spearcommon)
  endif()

  if(SPEAR_BUILD_TESTS)
    foreach(source ${tests})
      spear_test(${component} ${source} spear${component})
    endforeach()
  endif()
endfunction()

# spear_test(<prefix> <source> <library>): one ctest program, run from the
# directory of its source.

function(spear_test prefix source library)
  get_filename_component(test ${source} NAME_WE)
  get_filename_component(dir ${source} DIRECTORY)
  add_executable(${prefix}_${test} ${source})
  target_link_libraries(${prefix}_${test} PRIVATE ${library})
  target_compile_options(${prefix}_${test} PRIVATE ${SPEAR_WARNINGS})
  set_target_properties(${prefix}_${test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
  add_test(NAME ${prefix}_${test} COMMAND ${prefix}_${test} WORKING_DIRECTORY ${dir})
  # This machine's own configuration (~/.config/spear) is no test's input.

  set_tests_properties(${prefix}_${test} PROPERTIES
    ENVIRONMENT "SPEAR_CONFIG_DIR=${CMAKE_BINARY_DIR}/test-config")
endfunction()

# The tests directory of a component: every test_*.cpp is one ctest program;
# any other .cpp file is a helper program the tests start, with its own main(),
# built next to them where sp_app_program() finds it.

function(spear_tests component library)
  if(NOT SPEAR_BUILD_TESTS)
    return()
  endif()

  file(GLOB tests CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp)
  file(GLOB helpers CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
  set(helper_targets)

  if(tests)
    list(REMOVE_ITEM helpers ${tests})
  endif()

  foreach(source ${helpers})
    get_filename_component(name ${source} NAME_WE)
    string(REPLACE "_" "-" exe "spear-${name}")
    add_executable(${exe} ${source})
    target_link_libraries(${exe} PRIVATE ${library})
    target_compile_options(${exe} PRIVATE ${SPEAR_WARNINGS})
    set_target_properties(${exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
    list(APPEND helper_targets ${exe})
  endforeach()

  foreach(source ${tests})
    spear_test(${component} ${source} ${library})
    get_filename_component(test ${source} NAME_WE)

    if(helper_targets)
      add_dependencies(${component}_${test} ${helper_targets})
    endif()
  endforeach()
endfunction()
