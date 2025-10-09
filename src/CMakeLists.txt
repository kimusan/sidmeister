set(SIDMEISTER_SOURCES
    sidmeister.c
    core/player.c
    core/playlist.c
    audio/audio_backend.c
    audio/linux_alsa.c
    emu/cpu_6510.c
    emu/memory.c
    emu/memory_map.c
    emu/cia.c
    emu/sid_chip.c
    emu/execution_context.c
    loader/psid_loader.c
    tui/tui.c
    util/ring_buffer.c
    util/threading.c
)

add_library(sidmeister_core OBJECT ${SIDMEISTER_SOURCES})

target_include_directories(sidmeister_core PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${CURSES_INCLUDE_DIR}
)

target_compile_options(sidmeister_core PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_executable(sidmeister $<TARGET_OBJECTS:sidmeister_core>)

target_link_libraries(sidmeister PRIVATE m pthread ${CURSES_LIBRARIES} asound)
