cmake_minimum_required(VERSION 3.16)
project(SidMeister C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CURSES_NEED_NCURSES TRUE)
set(CURSES_NEED_WIDE TRUE)
find_package(Curses REQUIRED)

option(SIDMEISTER_BUILD_TESTS "Build SidMeister unit tests" ON)
option(SIDMEISTER_USE_SANITIZERS "Enable Address/Undefined sanitizers" OFF)

if(SIDMEISTER_USE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-fsanitize=address,undefined)
    add_link_options(-fsanitize=address,undefined)
endif()

add_subdirectory(src)

if(SIDMEISTER_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
