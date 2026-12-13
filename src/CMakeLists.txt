# src/common: the library client and server share; src/client and
# src/server: one subdirectory per architecture block
# (doc/source/operations/directory_layout.rst); src/tools: the build and
# documentation tools, which use the client library.

add_subdirectory(common)
add_subdirectory(client)
add_subdirectory(server)
add_subdirectory(tools)
