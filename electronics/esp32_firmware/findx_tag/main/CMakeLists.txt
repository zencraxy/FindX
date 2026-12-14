idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "." "../../common"
    REQUIRES bt nvs_flash driver esp_timer esp_adc esp_pm
)
