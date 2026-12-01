idf_component_register(
  SRCS "main.c" "oregon_v3.c"
  PRIV_REQUIRES esp_driver_spi esp_driver_rmt
  INCLUDE_DIRS ""
)
