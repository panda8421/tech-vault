# BLE GATT Echo 例程（学习用）

从 RTK 主工程（`rtk_esp32c3_board`，实际芯片 ESP32-C61）的 BLE 配网模块 `main/comm_deal/ble/` 抽离出来的最小工程，只保留蓝牙本体最核心的链路，供学习与记录。

## 例程行为

```
上电 → 初始化 NimBLE → 注册 GATT 服务表 → 主机与控制器同步 → 开始广播
     → 手机扫描连接 → App 往写特征(0xF002) Write 任意字节
     → 设备原样 Notify(0xF003) 回去 → 断开后自动重新广播
```

## 工程结构

```
ble_gatts_demo/
├── CMakeLists.txt          # 顶层工程定义（ESP-IDF 标准）
├── env55.sh                # 环境激活（与主工程同款：Python3.11 + CMake3.28 + IDF 5.5.5）
├── sdkconfig.defaults      # 只写刻意改过的配置项（NimBLE 裁剪/MTU/控制台）
├── README.md               # 本文件
└── main/
    ├── CMakeLists.txt      # 组件注册
    ├── ble_gatts_demo.h    # 对外 API
    └── ble_gatts_demo.c    # 全部实现：广播/连接/GATT/echo，重点看中文注释
```

## 快速上手

```bash
# 1. 准备环境：本工程自带 env55.sh（挂便携版 Python 3.11 + CMake 3.28，
#    激活 IDF v5.5.5；系统自带 Python 3.8/CMake 3.16 不满足要求）
source ./env55.sh

# 2. 编译烧录（首次 set-target 会按 sdkconfig.defaults 生成 sdkconfig；
#    esp32c61 在 IDF 5.5 仍为 preview 状态，必须带 --preview）
idf.py --preview set-target esp32c61
idf.py build flash monitor
```

手机端测试（以 nRF Connect 为例）：

1. Scan 搜索并连接 `Ertk_Demo`
2. 展开服务 `0xF001`，看到写特征 `0xF002`（带 Write/Write-No-Rsp 图标）和通知特征 `0xF003`
3. 点 `0xF003` 的订阅箭头（下箭头图标）
4. 点 `0xF002` 上箭头发送任意字节 → 立即能在 `0xF003` 收到一模一样的内容

## 核心流程讲解（对应 ble_gatts_demo.c）

### 1. 初始化链路（BleEcho_Start）

| 步骤 | API | 作用 |
|---|---|---|
| 1 | `nimble_port_init()` | 控制器初始化→使能→HCI 通道注册（IDF 5.3 起统一入口） |
| 2 | `ble_svc_gap_init()` / `ble_svc_gatt_init()` | 初始化标准 GAP/GATT 服务 |
| 3 | `ble_gatts_count_cfg()` + `ble_gatts_add_svcs()` | 注册自定义服务表到 ATT 属性表，此时回填 Notify 值句柄 |
| 4 | `nimble_port_freertos_init()` | 创建 NimBLE 主机任务，事件循环开跑 |
| 5 | `nimble_on_sync()`（回调） | 主机与控制器同步完成 → 自动开始广播 |

### 2. 广播参数（gatts_start_advertising）

- **flags**：`通用可发现 + 不支持经典蓝牙`，广播包必备
- **完整设备名**：`Ertk_Demo`（主工程规则是 `"Ertk_" + SN 后 6 位`，SN 从 NVS 读）
- **服务 UUID 列表**：手机 App 常按这个列表过滤扫描结果——**广播包里不带目标 UUID，App 里就搜不到**（主工程按 App 要求广播 `0x280F`，2026-08-29 确认；本例程广播自己的 0xF001）
- **可连接广播（UND）+ 永久广播**：被连接后广播自动停；断开后 `BLE_GAP_EVENT_DISCONNECT` 里重新开广播

### 3. 数据交换（gatts_chr_access，echo）

```
手机 --Write(0xF002)--> ctxt->om(mbuf链) --ble_hs_mbuf_to_flat--> 平坦缓冲
     --ble_hs_mbuf_from_flat--> 新 mbuf --ble_gatts_notify_custom--> 手机
```

学习要点：

- **mbuf 不是数组**：NimBLE 网络缓冲是不保证连续的链式结构，收发都要经 flat 转换
- **不能复用回调里的 om 去发**：它的所有权在协议栈手里，回调返回就被回收，必须新建
- **回调跑在 NimBLE 主机任务里**：echo 不耗时可以直接处理；主工程在这里只做「拷字节+丢队列」，业务（protobuf 解码/WiFi 连接/NVS 写入）交给独立任务，避免堵死协议栈

### 4. 与主工程的差异对照

| 项目 | 本例程 | 主工程 (main/comm_deal/ble/) |
|---|---|---|
| 广播名 | 固定 `Ertk_Demo` | `Ertk_` + SN 后 6 位（NVS 读取） |
| 收发架构 | GATT 回调里直接 echo | 静态缓冲池 + 队列 + ble_ctl 独立任务 |
| 传输封装 | 裸字节 | Base64(PbInput/PbOutput protobuf) + 大报文累积重组 |
| 业务 | echo | 配网 msg_id 分发（WiFi 配网/绑定） |
| 生命周期 | 上电广播，永不关停 | 拿到 IP 后 5 分钟窗口关停（释放 ~22KB） |

## 调试小抄

### 断开原因码（NimBLE reason = 0x200 + HCI error）

| 值 | 含义 |
|---|---|
| 0x213 | 手机主动断开 |
| 0x208 | 链路超时（距离/信号/手机休眠射频） |
| 0x216 | 设备端主动断 |
| 0x23e | 连接建立失败（常见于干扰环境） |

### 常见坑（主工程实测）

1. **`HCI request timed out; controller unresponsive` 反复打印**：IDF 5.5 未显式选中 `CONFIG_BT_CONTROLLER_ENABLED=y`，控制器没启动（sdkconfig.defaults 已配好）
2. **App 里搜不到设备**：广播包没带 App 过滤用的服务 UUID，或名字被截断
3. **大数据只有 20 字节/包**：MTU 还是默认 23，确认 App 连接后请求了 MTU 协商（本工程首选 MTU=256）
4. **协议栈内存不释放**：必须走完整 `Stop` 三步曲（停广播→`nimble_port_stop`→`nimble_port_deinit`），缺一步都漏内存
