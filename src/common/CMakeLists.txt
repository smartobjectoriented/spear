file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/sp_*.cpp)

add_library(spearkacommon STATIC ${sources})
target_include_directories(spearkacommon PUBLIC ${CMAKE_SOURCE_DIR}/src/include)
target_compile_definitions(spearkacommon PUBLIC _GNU_SOURCE)
target_compile_definitions(spearkacommon PRIVATE SPEARKA_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(spearkacommon PRIVATE ${SPEARKA_WARNINGS})
target_link_libraries(spearkacommon PUBLIC
  PkgConfig::CURL PkgConfig::PCRE2 PkgConfig::SQLITE3 PkgConfig::LIBXML2
  PkgConfig::OPENSSL Threads::Threads m)

if(SPEARKA_GC)
  target_link_libraries(spearkacommon PUBLIC PkgConfig::BDWGC)
else()
  target_compile_definitions(spearkacommon PUBLIC SP_NO_GC)
endif()

add_subdirectory(tests)
