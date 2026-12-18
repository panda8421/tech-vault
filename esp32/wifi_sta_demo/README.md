# WiFi STA 最小例程（ESP32-C61 + ESP-IDF 5.5）

演示 ESP32 WiFi 的最核心链路：**初始化 → STA 连接路由器 → 拿到 IP → HTTP GET 证明能上网**。
事件驱动写法，断线自动重连。主流程见 [main/wifi_sta_demo.c](main/wifi_sta_demo.c)，四个步骤都有注释标注。

## 使用

```bash
source ./env55.sh            # 激活 IDF 5.5 环境（与 ble_gatts_demo 同款脚本）
idf.py set-target esp32c61   # 首次：生成 sdkconfig
idf.py menuconfig            # 「WiFi STA Demo 配置」里填 SSID / 密码
idf.py build flash monitor
```

预期日志：

```
I (xxxx) wifi_sta_demo: STA 已就绪，开始连接 "xxx" ...
I (xxxx) wifi_sta_demo: 拿到 IP: 192.168.x.x
I (xxxx) wifi_sta_demo: HTTP GET 成功: status=200, content_length=1256
I (xxxx) wifi_sta_demo: WiFi 最小例程完成 ✓
```

## 配置项（menuconfig → 「WiFi STA Demo 配置」）

| 选项 | 说明 |
|------|------|
| `DEMO_WIFI_SSID` | 要连接的 WiFi 名称 |
| `DEMO_WIFI_PASSWORD` | WiFi 密码（WPA2） |
| `DEMO_HTTP_URL` | 联网验证目标，默认 `http://example.com/` |

## 凭据安全

SSID / 密码只通过 menuconfig 写进本地 `sdkconfig`，而本工程 `.gitignore` 已排除
`sdkconfig` 与 `build/`，真实密码不会进入公开仓库。代码内只有默认占位值。

## 关键点备忘

- **NVS 必须先初始化**：WiFi 驱动要往 NVS 存 RF 校准数据。
- **拿 IP 是 `IP_EVENT_STA_GOT_IP`**，事件归属从 `WIFI_EVENT` 换到了 `IP_EVENT`。
- **`threshold.authmode = WIFI_AUTH_WPA2_PSK`**：路由器若低于此加密等级直接拒绝，避免假连接。
- 断开后无限重试（2 秒间隔），是学习用最简策略；产品化应加重试上限与退避。
- **日志突然消失 ≠ 程序挂了**：启动日志停在 `sleep_gpio` 之后没下文时，先查 `sdkconfig` 里 `CONFIG_ESP_CONSOLE_*` 是否与板子串口硬件匹配。实测踩坑：未 `source ./env55.sh` 就用系统自带 IDF 5.3 编译，sdkconfig 被旧版 Kconfig 污染，控制台漂移成 UART0（GPIO10/11），应用日志全部打进无人接听的串口。解法：`rm sdkconfig` → `source ./env55.sh` → `idf.py set-target esp32c61` 重新生成。
