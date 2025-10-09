add_executable(cpu_decimal_tests
    cpu_decimal_tests.c
    ${CMAKE_SOURCE_DIR}/src/emu/cpu_6510.c
    ${CMAKE_SOURCE_DIR}/src/emu/memory.c
)

target_include_directories(cpu_decimal_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)

add_test(NAME cpu_decimal COMMAND cpu_decimal_tests)

add_executable(memory_map_tests
    memory_map_tests.c
    ${CMAKE_SOURCE_DIR}/src/emu/memory_map.c
    ${CMAKE_SOURCE_DIR}/src/emu/memory.c
)

target_include_directories(memory_map_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)

add_test(NAME memory_map COMMAND memory_map_tests)
