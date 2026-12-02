idf_component_register(
    SRCS
        "music_player_08.cpp"
        "music_backend_08.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        board
        hal_glue
        78__xiaozhi-fonts
        esp_http_client
        mbedtls
        fatfs
        cjson
        vfs
        libgooglepinyin
        esp_driver_jpeg
        espressif__brookesia_service_manager
        espressif__brookesia_service_helper
        espressif__brookesia_service_audio
        espressif__brookesia_agent_xiaozhi
        espressif__brookesia_mcp_utils
        hermes_terminal_08
)

set_source_files_properties(
    "music_player_08.cpp"
    "music_backend_08.cpp"
    PROPERTIES COMPILE_FLAGS "-fpermissive -Wno-missing-field-initializers -Wno-unused-variable -Wno-deprecated-declarations"
)
