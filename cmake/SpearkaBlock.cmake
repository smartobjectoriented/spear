# One architecture block is one directory and one object library: every .cpp
# file directly in the directory belongs to it. Headers live under
# src/include/<component>/, and every source includes them as
# <component/block/file.h>. A program is a directory too (spearka_program()).

set(SPEARKA_WARNINGS -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

if(SPEARKA_WERROR)
  list(APPEND SPEARKA_WARNINGS -Werror)
endif()

# spearka_block(<name> <component>): <component> is client, server or tools,
# and names the library the block goes into.

function(spearka_block name component)
  file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
  file(GLOB tests CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp)

  if(tests)
    list(REMOVE_ITEM sources ${tests})
    set_property(GLOBAL APPEND PROPERTY SPEARKA_${component}_TESTS ${tests})
  endif()

  if(NOT sources)
    return()
  endif()

  add_library(spearka_${component}_${name} OBJECT ${sources})

  if(component STREQUAL "tools")
    target_link_libraries(spearka_${component}_${name} PUBLIC spearkaclient)
  else()
    target_link_libraries(spearka_${component}_${name} PUBLIC spearkacommon)
  endif()

  target_compile_options(spearka_${component}_${name} PRIVATE ${SPEARKA_WARNINGS})
  set_property(GLOBAL APPEND PROPERTY SPEARKA_${component}_BLOCKS spearka_${component}_${name})
endfunction()

# spearka_program(<component>): the directory of one program, named after the
# executable (src/client/spearka-chat/). Its .cpp files are the code only this
# program runs, the main() at the end of one of them (SP_PROGRAM). The
# executable is built from them; they also go into the component's library
# like a block's, where the tests reach them. The executable lands in bin/.

function(spearka_program component)
  get_filename_component(exe ${CMAKE_CURRENT_SOURCE_DIR} NAME)
  spearka_block(${exe} ${component})
  add_executable(${exe} $<TARGET_OBJECTS:spearka_${component}_${exe}>)
  target_link_libraries(${exe} PRIVATE spearka${component})
  set_target_properties(${exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${SPEARKA_BIN_DIR})
  install(TARGETS ${exe} RUNTIME DESTINATION bin)

  # The program's name of before 0.7, for one version.

  string(REPLACE "spearka-" "spear-" former ${exe})
  add_custom_command(TARGET ${exe} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E create_symlink ${exe} ${SPEARKA_BIN_DIR}/${former})
endfunction()

# Links every block and program directory of a component into the static
# library spearka<component>. Tests a block directory holds (test_*.cpp) are
# built against the library.

function(spearka_component component)
  get_property(blocks GLOBAL PROPERTY SPEARKA_${component}_BLOCKS)
  get_property(tests GLOBAL PROPERTY SPEARKA_${component}_TESTS)
  set(objects)

  foreach(block ${blocks})
    list(APPEND objects $<TARGET_OBJECTS:${block}>)
  endforeach()

  add_library(spearka${component} STATIC ${objects})

  if(component STREQUAL "tools")
    target_link_libraries(spearka${component} PUBLIC spearkaclient)
  else()
    target_link_libraries(spearka${component} PUBLIC spearkacommon)
  endif()

  if(SPEARKA_BUILD_TESTS)
    foreach(source ${tests})
      spearka_test(${component} ${source} spearka${component})
    endforeach()
  endif()
endfunction()

# spearka_test(<prefix> <source> <library>): one ctest program, run from the
# directory of its source.

function(spearka_test prefix source library)
  get_filename_component(test ${source} NAME_WE)
  get_filename_component(dir ${source} DIRECTORY)
  add_executable(${prefix}_${test} ${source})
  target_link_libraries(${prefix}_${test} PRIVATE ${library})
  target_compile_options(${prefix}_${test} PRIVATE ${SPEARKA_WARNINGS})
  set_target_properties(${prefix}_${test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
  add_test(NAME ${prefix}_${test} COMMAND ${prefix}_${test} WORKING_DIRECTORY ${dir})
  # This machine's own configuration (~/.config/spearka) is no test's input.

  set_tests_properties(${prefix}_${test} PROPERTIES
    ENVIRONMENT "SPEARKA_CONFIG_DIR=${CMAKE_BINARY_DIR}/test-config")
endfunction()

# The tests directory of a component: every test_*.cpp is one ctest program;
# any other .cpp file is a helper program the tests start, with its own main(),
# built next to them where sp_app_program() finds it.

function(spearka_tests component library)
  if(NOT SPEARKA_BUILD_TESTS)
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
    string(REPLACE "_" "-" exe "spearka-${name}")
    add_executable(${exe} ${source})
    target_link_libraries(${exe} PRIVATE ${library})
    target_compile_options(${exe} PRIVATE ${SPEARKA_WARNINGS})
    set_target_properties(${exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
    list(APPEND helper_targets ${exe})
  endforeach()

  foreach(source ${tests})
    spearka_test(${component} ${source} ${library})
    get_filename_component(test ${source} NAME_WE)

    if(helper_targets)
      add_dependencies(${component}_${test} ${helper_targets})
    endif()
  endforeach()
endfunction()
