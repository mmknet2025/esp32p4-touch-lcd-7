cmake_minimum_required(VERSION 3.16)

# ESP32-P4 Tablet OS v0.8.0 (ESP-IDF v6.1.1 + Brookesia 0.8 + VisionOS Glass UI)
# Standalone self-contained production project decoupled from upstream/board-repo.
set(COMPONENTS main board hal_glue gen_bmgr_codes espressif__brookesia_agent_xiaozhi libgooglepinyin hermes_terminal_08 music_player_08)
add_compile_definitions(BOARD_DISPLAY_LVGL_BUFFER_HEIGHT=20)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(p4-tablet-os)

if(TARGET __idf_espressif__mcp-c-sdk AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(__idf_espressif__mcp-c-sdk PRIVATE -Wno-error=stringop-truncation)
endif()
