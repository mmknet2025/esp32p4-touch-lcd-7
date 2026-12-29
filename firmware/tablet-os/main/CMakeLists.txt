idf_component_register(
    SRCS
        "main.cpp"
        "ui_shell.cpp"
        "fb_server.cpp"
        "assets/visionos_icons.c"
        "assets/font_clock_thin_84.c"
    INCLUDE_DIRS "."
    EMBED_FILES "assets/wp_snowlake_v12.rgb565"
    REQUIRES board hal_glue gen_bmgr_codes espressif__brookesia_agent_xiaozhi
             hermes_terminal_08 music_player_08
             espressif__brookesia_service_audio espressif__brookesia_mcp_utils
             espressif__brookesia_service_manager espressif__brookesia_agent_manager
             espressif__brookesia_service_helper espressif__esp_lvgl_adapter nvs_flash
             esp_lcd lwip esp_http_client cjson
)
