file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/sp_*.cpp)

add_library(spearcommon STATIC ${sources})
target_include_directories(spearcommon PUBLIC ${CMAKE_SOURCE_DIR}/src/include)
target_compile_definitions(spearcommon PUBLIC _GNU_SOURCE)
target_compile_definitions(spearcommon PRIVATE SPEAR_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(spearcommon PRIVATE ${SPEAR_WARNINGS})
target_link_libraries(spearcommon PUBLIC
  PkgConfig::CURL PkgConfig::PCRE2 PkgConfig::SQLITE3 PkgConfig::LIBXML2
  PkgConfig::OPENSSL Threads::Threads m)

if(SPEAR_GC)
  target_link_libraries(spearcommon PUBLIC PkgConfig::BDWGC)
else()
  target_compile_definitions(spearcommon PUBLIC SP_NO_GC)
endif()

add_subdirectory(tests)
