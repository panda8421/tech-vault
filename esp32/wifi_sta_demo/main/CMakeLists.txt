# main 组件注册：一个源文件，并声明依赖的组件
# esp_wifi: WiFi 驱动  esp_netif/esp_event: 网络接口与事件循环
# nvs_flash: WiFi 驱动要用的键值存储  esp_http_client: HTTP GET 验证联网
idf_component_register(SRCS "wifi_sta_demo.c"
                       PRIV_REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_client
                       INCLUDE_DIRS ".")
