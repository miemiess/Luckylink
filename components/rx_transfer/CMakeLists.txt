idf_component_register(SRCS "rx_transfer.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES inbox_store protocol esp_timer)
