# Board information output
message(STATUS "Selected Board: esp32_p4_wifi6_touch_lcd_x")
message(STATUS "Board Path: ${CMAKE_SOURCE_DIR}/managed_components/waveshare__waveshare_boards/boards/esp32_p4_wifi6_touch_lcd_x")

idf_component_register(
    SRC_DIRS "." "../../managed_components/waveshare__waveshare_boards/boards/esp32_p4_wifi6_touch_lcd_x"
    INCLUDE_DIRS "." "../../managed_components/waveshare__waveshare_boards/boards/esp32_p4_wifi6_touch_lcd_x" "../../managed_components/waveshare__waveshare_boards/boards/esp32_p4_wifi6_touch_lcd_x/lcd_7_dsi_touch_a"
    REQUIRES esp_board_manager
)

# This is equivalent to adding WHOLE_ARCHIVE option to the idf_component_register call above:
idf_component_set_property(${COMPONENT_NAME} WHOLE_ARCHIVE TRUE)

# Extension and amend sources, added after idf_component_register because specifying
# SRCS there would suppress the SRC_DIRS scan and drop the generated gen_board_*.c files.
target_sources(${COMPONENT_LIB} PRIVATE
    # apply[1]: lcd_mipi_dsi.c
    "../../managed_components/waveshare__waveshare_boards/boards/esp32_p4_wifi6_touch_lcd_x/lcd_7_dsi_touch_a/lcd_mipi_dsi.c"
)
