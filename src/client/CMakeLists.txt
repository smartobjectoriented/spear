# One subdirectory per block of the source architecture
# (doc/source/operations/directory_layout.rst), then one per program.

add_subdirectory(cli)
add_subdirectory(bridge)
add_subdirectory(supervisor)
add_subdirectory(task)
add_subdirectory(context)
add_subdirectory(agent)
add_subdirectory(normative)
add_subdirectory(exploration)
add_subdirectory(learning)
add_subdirectory(runtime)
add_subdirectory(models)
add_subdirectory(retrieval)
add_subdirectory(standard)
add_subdirectory(harness)
add_subdirectory(evidence)
add_subdirectory(completion)
add_subdirectory(state)
add_subdirectory(training)
add_subdirectory(eval)
add_subdirectory(benchmarks)

add_subdirectory(spear-chat)
add_subdirectory(spear-embed-probe)
add_subdirectory(spear-network-watch)

spear_component(client)

add_subdirectory(tests)
