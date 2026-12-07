# ============================================================================
# BLE GATT Echo 例程 —— 顶层工程文件
# ----------------------------------------------------------------------------
# 从 RTK 主工程（rtk_esp32c3_board）的 BLE 配网模块抽离出来的学习用最小工程，
# 只演示 NimBLE 主机栈的最核心链路：初始化 → 广播 → 连接 → Write/Notify。
#
# 编译（需先 source ESP-IDF 的 export.sh）：
#   idf.py set-target esp32c61     # 首次：生成 sdkconfig（sdkconfig.defaults 自动生效）
#   idf.py build flash monitor
# ============================================================================
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ble_gatts_demo)
