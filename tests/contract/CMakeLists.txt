# One program for each subject of the README. Every case makes its files in a folder nobody else
# uses (scratch.hpp). No case has a time limit.
foreach(subject IN ITEMS canonical shape import paths queries redundancy diff store recovery
                         attempts files concurrency model tool examples report)
  set(contract_target test_contract_${subject})
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${contract_target}.cpp")
    continue()
  endif()
  if((subject STREQUAL "tool" AND NOT TARGET ctopctl) OR
     (subject STREQUAL "examples" AND NOT TARGET cooling_topology_example_durable_store) OR
     (subject STREQUAL "report" AND NOT TARGET cooling_topology_benchmarks))
    continue()
  endif()
  add_executable(${contract_target} ${contract_target}.cpp end_children.cpp)
  target_link_libraries(${contract_target} PRIVATE cooling_topology_test_support)
  target_include_directories(${contract_target} PRIVATE ${PROJECT_SOURCE_DIR}/src)
  set_target_properties(${contract_target} PROPERTIES CXX_EXTENSIONS OFF)
  foreach(program IN ITEMS ctopctl cooling_topology_benchmarks
                           cooling_topology_example_plant_redundancy
                           cooling_topology_example_primary_secondary_circuit
                           cooling_topology_example_stale_update
                           cooling_topology_example_durable_store)
    if(TARGET ${program})
      string(TOUPPER "PROGRAM_${program}" program_name)
      target_compile_definitions(${contract_target} PRIVATE
        "${program_name}=\"$<TARGET_FILE:${program}>\"")
      add_dependencies(${contract_target} ${program})
    endif()
  endforeach()
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/${subject}")
  add_test(NAME ${contract_target} COMMAND ${contract_target}
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/${subject}")
  set_tests_properties(${contract_target} PROPERTIES TIMEOUT 0)
endforeach()
