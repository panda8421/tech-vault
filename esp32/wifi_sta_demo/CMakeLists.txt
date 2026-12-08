# ============================================================================
# WiFi STA 最小例程 —— 顶层工程文件
# ----------------------------------------------------------------------------
# 学习用最小工程，只演示 ESP32 WiFi 的最核心链路：
# 初始化 → STA 连接路由器 → 拿到 IP → 发一个 HTTP GET 证明"真能上网"。
#
# 编译（需先 source ESP-IDF 的 export.sh，或用本工程 env55.sh）：
#   idf.py set-target esp32c61     # 首次：生成 sdkconfig（sdkconfig.defaults 自动生效）
#   idf.py menuconfig              # 填 WiFi SSID / 密码（WiFi STA Demo 配置 菜单）
#   idf.py build flash monitor
# ============================================================================
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(wifi_sta_demo)
