idf_component_register(SRCS "inbox_store.c"
                       INCLUDE_DIRS "include"
                       REQUIRES protocol
                       PRIV_REQUIRES board nvs_flash esp_partition)
