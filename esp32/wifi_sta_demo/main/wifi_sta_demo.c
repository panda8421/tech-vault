/*
 * WiFi STA 最小例程（ESP32-C61 + ESP-IDF 5.5）
 * ----------------------------------------------------------------------------
 * 最核心链路，一共四步：
 *   1. nvs_flash_init   —— WiFi 驱动要用 NVS 存校准数据，所以第一步先初始化它
 *   2. esp_wifi 初始化  —— netif → event loop → wifi driver，STA 模式三件套
 *   3. 事件驱动连接     —— STA_START 时发起连接，断开自动重试，拿到 IP 后开干
 *   4. HTTP GET 验证    —— 对 example.com 发一个 GET，status=200 即"真能上网"
 *
 * SSID / 密码不写死在代码里，来自 Kconfig（idf.py menuconfig → "WiFi STA Demo 配置"）
 */

#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_client.h"
#include "nvs_flash.h"

static const char *TAG = "wifi_sta_demo";

/* ------------------------------------------------------------------ */
/* 第 4 步：HTTP GET 验证联网                                          */
/* ------------------------------------------------------------------ */
static void http_get_task(void *pvParameters)
{
    esp_http_client_config_t config = {
        .url = CONFIG_DEMO_HTTP_URL,   /* Kconfig 里配置的目标 URL */
        .method = HTTP_METHOD_GET,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_err_t err = esp_http_client_perform(client);  /* 完整走完：连接 → 发请求 → 收响应 */

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "HTTP GET 成功: status=%d, content_length=%lld",
                 esp_http_client_get_status_code(client),
                 esp_http_client_get_content_length(client));
        ESP_LOGI(TAG, "WiFi 最小例程完成 ✓");
    } else {
        ESP_LOGE(TAG, "HTTP GET 失败: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    vTaskDelete(NULL);  /* 一次性任务，自删除 */
}

/* ------------------------------------------------------------------ */
/* 第 3 步：WiFi/IP 事件回调 —— 事件驱动是 esp_wifi 的核心玩法          */
/* ------------------------------------------------------------------ */
static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        /* wifi_start() 完成、STA 就绪，此刻才允许发起连接 */
        ESP_LOGI(TAG, "STA 已就绪，开始连接 \"%s\" ...", CONFIG_DEMO_WIFI_SSID);
        esp_wifi_connect();

    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        /* 断开（没连上/路由器重启/信号差都会走到这）：简单起见无限重试 */
        ESP_LOGI(TAG, "连接断开，2 秒后重试 ...");
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_wifi_connect();

    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        /* 注意事件归属变了：拿 IP 是 IP_EVENT，不是 WIFI_EVENT */
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "拿到 IP: " IPSTR, IP2STR(&event->ip_info.ip));

        /* 事件回调运行在 esp_event 任务里，别在这里做耗时网络操作，
         * 扔一个独立任务去发 HTTP */
        xTaskCreate(http_get_task, "http_get", 4096, NULL, 5, NULL);
    }
}

/* ------------------------------------------------------------------ */
/* 第 1+2 步：初始化链路                                               */
/* ------------------------------------------------------------------ */
static void wifi_init_sta(void)
{
    /* 2-1. 网络接口层：在默认事件循环上挂一个 STA 网卡实例 */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    /* 2-2. WiFi 驱动初始化（WIFI_INIT_CONFIG_DEFAULT 宏给一套默认参数） */
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    /* 3-0. 订阅我们关心的事件：WIFI 全部事件 + 拿到 IP */
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               &wifi_event_handler, NULL));

    /* 2-3. 填 STA 配置：SSID/密码来自 Kconfig；authmode 设 WPA2 下限，
     *     路由器若只开 WEP/开放网络会直接拒绝，避免"假连接" */
    wifi_config_t wifi_config = {
        .sta = {
            .ssid = CONFIG_DEMO_WIFI_SSID,
            .password = CONFIG_DEMO_WIFI_PASSWORD,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());  /* 之后的事交给事件回调（第 3 步） */
}

void app_main(void)
{
    /* 1. NVS 先行：WiFi 驱动往 NVS 存 RF 校准数据，没它 esp_wifi_start 会报错 */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* NVS 版本不兼容或写满：擦掉重来（首次烧录/换 IDF 版本时常见） */
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    wifi_init_sta();
}
