# 存储工具：NVS 初始化与读写封装、数据分区查找与按扇区擦除
idf_component_register(SRCS "bsp_nvs.c" "bsp_partition.c"
                       INCLUDE_DIRS "include"
                       REQUIRES nvs_flash esp_partition)
