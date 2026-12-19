file(GLOB APP_SRCS "apps/*.cpp")

# 保留源文件，精简版固件不编入这三个应用
list(FILTER APP_SRCS EXCLUDE REGEX "/(dice|eat|muyu)[.]cpp$")

idf_component_register(
    SRCS "main.cpp" "hal.cpp" "ui.cpp" "debug.cpp" "bookfont.cpp" "net.cpp" ${APP_SRCS}
    INCLUDE_DIRS "." "apps"
    REQUIRES M5Unified M5GFX fatfs sdmmc esp_driver_sdspi esp_driver_spi esp_driver_usb_serial_jtag nvs_flash esp_timer esp_partition
             esp_wifi esp_netif esp_event esp_http_client esp_http_server lwip json
)

# 读书的分页、EPUB 转换要逐字过一遍整本书，单独开 -O2（全工程默认 -Og，排 1MB 的书慢一倍以上）
set_source_files_properties(apps/reader.cpp apps/epub.cpp PROPERTIES COMPILE_OPTIONS "-O2")
