idf_component_register(
    SRCS "hermes_terminal.cpp" "google_pinyin_engine.cpp" "glass_ime_08.cpp" "assets/icons_vector.c"
    INCLUDE_DIRS "."
    REQUIRES
        board
        hal_glue
        78__xiaozhi-fonts
        esp_http_client
        cjson
        nvs_flash
        libgooglepinyin
        esp_partition
        vfs
)
set_source_files_properties("hermes_terminal.cpp" "google_pinyin_engine.cpp" "glass_ime_08.cpp"
    PROPERTIES COMPILE_FLAGS "-fpermissive -Wno-missing-field-initializers -Wno-unused-variable -Wno-deprecated-declarations")
