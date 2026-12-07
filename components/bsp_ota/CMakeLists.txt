# OTA 板级支持组件：
#   1. 分区表完整性审计、越界/重叠防护、运行槽隔离与 Bootloader 回滚自检；
#   2. 集成官方 espressif/ble_ota^0.1.18，提供带连接鉴权的 0x8018 BLE OTA GATT 服务与后台异步刷写任务。
idf_component_register(
    SRCS "bsp_ota.c"
    INCLUDE_DIRS "include"
    REQUIRES app_update esp_partition spi_flash bt bsp_common
    PRIV_REQUIRES bootloader_support esp_app_format espressif__ble_ota)
