# HAL 胶水层（策略 A：包装现役已验收音频资产）
# XiaozhiAudioProcessor: 复制自 XiaozhiApp 的独立 AFE 处理器（零 core 依赖）
# glue_audio: 4 接口实现 + hal::Device 插件注册
idf_component_register(
    SRCS "XiaozhiAudioProcessor.cpp" "glue_audio.cpp" "glue_storage.cpp" "glue_network.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp-sr esp_audio_codec board espressif__brookesia_hal_interface
             espressif__brookesia_lib_utils chmorgan__esp-audio-player
             esp_timer heap esp_http_client nvs_flash esp_netif esp_wifi lwip
             spiffs fatfs mbedtls
)
