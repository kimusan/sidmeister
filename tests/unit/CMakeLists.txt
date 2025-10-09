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
