file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/sp_*.c)

add_library(spsupport STATIC ${sources})
target_include_directories(spsupport PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(spsupport PUBLIC _GNU_SOURCE)
target_compile_definitions(spsupport PRIVATE SPEAR_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(spsupport PRIVATE ${SPEAR_WARNINGS})
target_link_libraries(spsupport PUBLIC
  PkgConfig::CURL PkgConfig::PCRE2 PkgConfig::SQLITE3 PkgConfig::LIBXML2
  PkgConfig::OPENSSL PkgConfig::LIBEDIT Threads::Threads m)

if(SPEAR_GC)
  target_link_libraries(spsupport PUBLIC PkgConfig::BDWGC)
else()
  target_compile_definitions(spsupport PUBLIC SP_NO_GC)
endif()

add_subdirectory(tests)
