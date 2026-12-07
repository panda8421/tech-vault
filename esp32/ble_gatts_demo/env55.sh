#!/bin/bash
# BLE GATT Echo 例程环境激活脚本（与主工程 rtk_esp32c3_board/env55.sh 同款）
# 用法: source ./env55.sh
# 说明: 系统自带 Python 3.8 / CMake 3.16 不满足 IDF 5.5 要求（需 3.9+ / 3.17+），
#       这里把便携版 Python 3.11 和 CMake 3.28 挂到 PATH 最前。
#       便携工具: /home/panda/esp32/python311, /home/panda/esp32/cmake328

export PATH=/home/panda/esp32/cmake328/bin:/home/panda/esp32/python311/bin:$PATH

# 清除可能残留的旧版 IDF 环境变量，强制使用 5.5 的 Python 虚拟环境
unset IDF_PATH IDF_TOOLS_PATH VIRTUAL_ENV
unset IDF_PYTHON_ENV_PATH
export IDF_PYTHON_ENV_PATH=/home/panda/.espressif/python_env/idf5.5_py3.11_env

source /home/panda/esp32/esp-idf-v5.5/export.sh

echo "当前 IDF: $(idf.py --version 2>/dev/null)"
