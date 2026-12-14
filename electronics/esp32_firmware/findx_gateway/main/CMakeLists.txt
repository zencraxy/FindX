idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "." "../../common"
    REQUIRES bt nvs_flash driver esp_timer esp_wifi esp_netif esp_event esp_http_client json
)
