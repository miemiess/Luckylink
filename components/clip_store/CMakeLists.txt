idf_component_register(SRCS "clip_store.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES board protocol nvs_flash esp_partition)
