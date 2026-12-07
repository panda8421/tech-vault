# ESP32 NimBLE 蓝牙实战：手把手实现 BLE Echo 例程，看懂每一行协议栈代码

## 一、引言

### 1.1 这是什么

这是一个从真实产品工程里抽离出来的**最小 BLE 例程**：剥掉全部业务逻辑，只留蓝牙本体，做成一个 **Echo 回环**——手机发什么，设备原样回什么。学完这 475 行，再去看产品代码就轻车熟路。

### 1.2 最终效果（先看结果再学原理）

手机用 BLE 调试工具（nRF Connect 或"BLE调试宝"均可）扫描，找到一个叫 **Ble_Demo** 的设备，连接后往服务 0xF001 下的写特征 0xF002 写入任意字节：

![截图占位：手机 App 连接 Ble_Demo 并写入数据的界面]()

设备端串口同步打印：

```log
I (110) ble_echo: Demo ready: 用手机 BLE 调试工具（如 nRF Connect）
I (637) ble_echo: BLE connected, handle=0
I (1155) ble_echo: GATT write recv: 6 bytes
I (1155) ble_echo: GATT write data (6 bytes, hex):
I (1155) ble_echo:   [0000] AA BB 01 02 03 55
I (1155) ble_echo: Echo 6 bytes back
```

手机订阅通知特征 0xF003 后，能收到一模一样的 `AA BB 01 02 03 55`——**发什么、回什么**，这条回环就是全文要实现的全部功能。

### 1.3 环境准备

- **ESP32-C61 开发板**（ESP32-C3/S3 同样适用， NimBLE 是全系列通用的）
- **ESP-IDF v5.5**：`idf.py build` 编译，`idf.py flash monitor` 烧录查看日志
- **手机 App**：nRF Connect（Nordic 官方，iOS/Android 均有）或任意 BLE 调试工具
- 完整源码见文末仓库链接，正文只展示关键片段

## 二、从 app_main 出发

这个是例程的起点，我们从这里开始看。

```c
void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(BleEcho_Start());

    ESP_LOGI(TAG, "Demo ready: 用手机 BLE 调试工具（如 nRF Connect）");
    /* ...使用说明日志... */
}
```

`app_main()` 是 ESP-IDF 的程序入口（相当于 PC 程序的 `main()`），整个例程的骨架就三件事：**初始化 NVS → 启动蓝牙 → 打印使用说明**。核心全在 `BleEcho_Start()` 里，后面逐行走读。

### 2.1 NVS 初始化

首先是这一句，这是**NVS 初始化**：

```c
esp_err_t ret = nvs_flash_init();
```

NVS 是 ESP32 内部 Flash 上的一块"掉电不丢"的键值存储分区（相当于设备的 EEPROM），`nvs_flash_init()` 就是把它挂载好，让后面所有代码能往里存取数据。NimBLE 协议栈强制要求 NVS 已就绪——它的 bonding 功能（配对后保存密钥）需要往 NVS 里读写。

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/50d6791152de4f8c91a20cb71bc4a8b6.png)

紧跟的三行是 NVS 挂载失败的**自愈兜底**：

```c
if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
}
ESP_ERROR_CHECK(ret);
```

两种"可救"的错误：`NO_FREE_PAGES`（分区写满了）和 `NEW_VERSION_FOUND`（换了 IDF 版本后数据格式不兼容）——不擦就永远挂载不上，所以擦掉重来，代价是分区里的数据全部清空。正常情况一个字节不动，脏状态自动恢复出厂，真故障就地重启，这就是**防御性编程**。这是 IDF 官方标准写法，所有用到 NVS 的工程开头都是这 9 行。

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/c5a41c88aa5d4e97b2370a01d46d8845.png)

## 三、BleEcho_Start 逐行走读

接下来是这个函数，这个函数是我们本次例程的核心函数，我们一起进去看看。

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/343b7653c48544d18e4e9d8aa4431cdd.png)

### 3.1 幂等守卫

首先开头的这一段是防重复守卫：

```c
if (s_host_started) {
    return ESP_OK;
}
```

**防止蓝牙栈被重复启动**——已经启动过就直接返回，保证 Start 函数反复调用也不出错。对应的 `BleEcho_Stop()` 开头也有同款守卫：没启动就 Stop 直接返回。Start/Stop 成对加守卫，保证反复调用不出错。

### 3.2 初始化协议栈：nimble_port_init()

接下来到这一句，它的作用是**初始化 NimBLE 蓝牙协议栈**，把蓝牙控制器（射频层）和主机（协议逻辑层）接通，是整个蓝牙系统的开机第一步。它在内部依次完成三件事：BT 控制器初始化、使能、HCI 通道注册。

```c
esp_err_t ret = nimble_port_init();
```

这里有个命名彩蛋：**port 不是"端口"，是"移植/适配层"（porting）的缩写**。NimBLE 原本是 Apache Mynewt 操作系统的组件，不认识 ESP32。乐鑫把它移植过来时写了一层适配代码——把 NimBLE 和 ESP32 的底层资源对接起来，这层代码就叫 NimBLE Port。所以函数名都带 port：`nimble_port_init()` 初始化移植层、`nimble_port_run()` 进入主机循环、`nimble_port_deinit()` 拆除移植层。

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/88949ded4a7e45e1ab8bae86f3f2fc66.png)

### 3.3 标准服务注册

接下来看这两句，这两行是在 ATT 表里注册蓝牙规范要求的两个标准服务，每个 BLE 设备都必须有，算是一个标准模板：

```c
ble_svc_gap_init();
ble_svc_gatt_init();
```

- `ble_svc_gap_init()` 注册 **GAP 服务（0x1800）**，里面放着「设备名」属性。App 里连接设备后展开 Generic Access 看到的 Device Name，就是从这里读的
- `ble_svc_gatt_init()` 注册 **GATT 服务（0x1801）**，里面是「Service Changed」属性，用来通知手机"我的服务表变了，请重新发现"。本例程的服务表永远不变，这个属性基本用不到，但规范要求有

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/166f5d5fbc07496db62c7654fdb802f7.png)

### 3.4 先看图纸：GATT 服务表

有些同学可能注意到，上面 `ble_gatts_count_cfg()` 和 `ble_gatts_add_svcs()`（下一节）的参数都是同一个数组 `s_gatt_services`——先别急着看这两个函数，我们把图纸看清楚。

`s_gatt_services` 里定义了一个主服务 0xF001，服务下面挂了两个特征：写特征 0xF002 和通知特征 0xF003：

```c
static const struct ble_gatt_svc_def s_gatt_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,     /* 主服务 */
        .uuid = &s_svc_uuid.u,                 /* 0xF001 */
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &s_write_chr_uuid.u,   /* 0xF002 写特征：手机 → 设备 */
                .access_cb = gatts_chr_access, /* 手机读写该特征时触发 */
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                .uuid = &s_notify_chr_uuid.u,  /* 0xF003 通知特征：设备 → 手机 */
                .access_cb = gatts_chr_access,
                .flags = BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_notify_val_handle,
            },
            { 0, },                            /* 特征列表结束 */
        },
    },
    { 0, },                                    /* 服务表结束 */
};
```

三个关键点：

**① 层级关系：服务表 → 服务 → 特征。** 服务表是总清单（数组，可装多个服务），服务是功能容器，特征才是数据条目。0xF002 能收数据靠 flags 里的 WRITE 权限，0xF003 能发数据靠 NOTIFY 权限——方向不是 UUID 决定的，是 flags 决定的。这些 UUID 数值本身没有魔法，是和 App 方约定好的编号，换成别的值只要双方同步改就行。

**② 全零元素结尾。** 这是 C 结构体数组最经典的终止符写法——全零意味着所有字段都是 0（包括 `.type`），协议栈遍历到全零元素就知道"到头了"。和 C 字符串用 `'\0'` 结尾是同一个思想：用不可能出现的值标记边界，省掉一个长度参数。

**③ 两个特征共用同一个回调 `gatts_chr_access`。** `.access_cb` 是按特征配置的，但可以多个特征共用一个函数——本例程两个特征共用一个，所以回调内部必须靠 `op`（读还是写）和 `uuid`（是哪个特征）分流。特征多、逻辑差异大时也可以各配各的函数。

### 3.5 ATT 属性表是什么

有些同学可能不清楚 ATT 表是啥，我们来看一下。**ATT 属性表是设备对外暴露的所有数据条目的总清单**——手机读写的每个字节，最终都落到表里的某个「句柄（Handle）」上。可以把句柄理解为门牌号：UUID 是"名字"，手机先按名字找到人，之后实际收发全靠门牌号定位。

本次例程上电后，设备里实际生成的 ATT 表长这样：

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/cad30e552f844e8f888e22bdb5f96d67.png)

表分三段：前两段（灰色）是 `ble_svc_gap_init()` 和 `ble_svc_gatt_init()` 注册的标准服务，属于规定动作；绿色段才是 `ble_gatts_add_svcs()` 注册的自定义业务服务。注意每个特征会出现两行——一行是"声明"（告诉手机这里有个特征、有什么权限），一行才是"值"（数据真正的存放处）。

以手机写入数据的完整寻址链为例：**服务 UUID 0xF001 → 特征 UUID 0xF002 → 句柄 13（写特征的值）**。前两步是"按名字找人"，最后落到门牌号；Notify 回传同理，出口是句柄 18。

**那手机都找到 UUID 了，为什么不直接按 UUID 发数据，还要句柄？** 三个原因：

1. **UUID 会重名，句柄不会**——0xF002 在表里出现两次（声明 + 值），光靠 UUID 说不清发给谁；句柄是全表唯一的门牌号
2. **空气包成本**——128 位 UUID 占 16 字节，句柄只占 2 字节。BLE 包本来就小（MTU 默认 23），省字节就是省电
3. **协议分层**——ATT 层（搬运工）只认识句柄，GATT 层（语义层）才懂 UUID。手机连接后做一次"服务发现"，建立 UUID↔句柄的映射表，之后 UUID 的历史使命就完成了，所有通信只带句柄

后面我们看串口日志时会看到 `att_handle=18`——就是通知特征的值在这张表里的位置。

### 3.6 施工两步曲：count_cfg + add_svcs

接下来我们来看这两句，它们合起来把服务表变成 ATT 属性表：

```c
ret = ble_gatts_count_cfg(s_gatt_services);   /* 预统计属性数量，分配 ATT 表 */
```

```c
ret = ble_gatts_add_svcs(s_gatt_services);    /* 把服务表写入 ATT 属性表 */
```

`ble_gatts_count_cfg` 的作用是统计服务表里总共有多少个属性条目，按需为 ATT 属性表开好内存；`ble_gatts_add_svcs` 的作用是把服务表的内容逐条写入刚开好的内存，并给每个属性分配句柄。两个函数传入的是同一个数组——一个负责开内存，一个负责填内容。

为什么拆成两个函数？因为 ATT 表要求句柄从 1 开始连续编号，必须先数清总数、开好一整块内存，才能开始填表。顺带一提：`.val_handle = &s_notify_val_handle` 是个指针——我们只留了个空盒子，`add_svcs` 施工时协议栈才把分到的真句柄（18）写进去，这就是"值句柄由协议栈自动回填"的含义。

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/2190584b7ce44d0882953a1568cf65ff.png)

### 3.7 GAP 服务设备名：两个名字的实验

接下来到这一句，这是设置 GAP 服务里面的"设备名"特征的值：

```c
ble_svc_gap_device_name_set(BLE_ECHO_GAP_NAME);
```

它设置的是**连接之后**，手机展开 Generic Access（GAP）服务读到的 Device Name。注意区分：手机**扫描列表**里显示的名字来自广播包，和这里是两份独立的数据。

本例程故意把两个名字设成了不同的值，用手机实测对比：

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/d2d0da4eb1ae4b6db198cbe1cf5d4d39.png)

这张图里同时出现了两个名字：

- 顶部标题栏的 **Ble_Demo** —— 广播名，来自广播包（`fields.name`），连接前就能看到
- Generic Access 下 Device Name 的 Value **Ble_Demo_GAP** —— 连接后手机读 GAP 服务（0x2A00 特征）得到的，由 `ble_svc_gap_device_name_set()` 设置

两个名字不同值，正说明它们是两份独立的数据。另外 Appearance 特征的 Value 是 `00 00`——那是"外观图标码"，默认值 0 表示未知设备。

### 3.8 ble_hs_cfg：主机全局配置

接下来来看这一段，它在填写 **NimBLE 主机的全局配置**。可以理解为：蓝牙栈启动前，先把"规矩"写好交给它。

```c
ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;   /* IO 能力：无键盘无屏幕 */
ble_hs_cfg.sm_bonding = 0;                    /* 绑定：不保存配对密钥 */
ble_hs_cfg.sm_mitm = 0;                       /* MITM 防护：不要求加密链路 */
ble_hs_cfg.sm_sc = 0;                         /* 不使用 LE Secure Connections */
ble_hs_cfg.sync_cb = nimble_on_sync;          /* 主机与控制器同步成功 → 请调它 */
ble_hs_cfg.reset_cb = nimble_on_reset;        /* 协议栈异常复位 → 请调它 */
```

这份配置主要填了两类东西：

**① 安全策略，全部置 0** —— 不配对、不加密，手机和设备之间的数据是明文传输的。这些 `sm_` 开头的字段，置 0 就是关、置 1 就是开，以后产品要加密，改这里就行。

**② 登记两个回调** —— 告诉协议栈："你初始化成功时请调用 `nimble_on_sync`（那里面会开始广播）；你内部出错复位时请调用 `nimble_on_reset`"。同样的套路：**我们只负责登记，协议栈在合适的时刻自动调用**，全程不需要我们手动触发。

注意填写的时机：必须在下一行 `nimble_port_freertos_init()`（正式启动蓝牙任务）之前填好——栈一跑起来就要用这些配置，晚了赶不上首次同步事件。

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/f3ad519c08104d6e9894f18700289535.png)

### 3.9 创建主机任务

接下来是创建 **NimBLE 主机任务**：

```c
nimble_port_freertos_init(nimble_host_task);
```

这一行内部调用 `xTaskCreatePinnedToCore`，创建了一个独立的 FreeRTOS 任务，任务函数就是 `nimble_host_task`。注意：它**创建完立即返回**，主任务不会被占住；真正的循环在 `nimble_host_task` 内部的 `nimble_port_run()` 里跑，此后所有蓝牙事件（同步、连接、收发、断开）都在那个任务里处理。

`nimble_host_task` 便是主机任务跑起来后真正执行的地方：

```c
static void nimble_host_task(void *param)
{
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();              /* 阻塞，直到协议栈停止 */
    nimble_port_freertos_deinit();
}
```

进入 `nimble_port_run()` 后，**这个任务就一直在里面的事件循环里跑**。注意它是阻塞且永不返回的——正常情况下下一行 `nimble_port_freertos_deinit()` 永远执行不到，只有调用 `BleEcho_Stop()` 让循环退出之后才会走到它，完成清理收尾。这两行体现了**启动与停止的成对设计**。

还有个容易疑惑的点：能不能在 `app_main` 里直接调 `nimble_port_run()`，省掉建任务？技术上能跑，但代价是主任务被永久占死、用错栈和优先级、并且无法从外部停止。`nimble_port_freertos_init()` 的价值就是把这颗"心脏"装进独立任务里——专栈、高优先级、绑核，主任务该干嘛干嘛。

**创建任务只是点火，广播还没开始。** 要等协议栈完成主机与控制器的同步，回调 `sync_cb` 之后才真正开始广播——这就引出了下一节的广播函数。

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/36cd883d850e499b8e0210d4e20438cb.png)

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/efb6a0ffda6945a8a8a0471a0bcc5c18.png)

## 四、广播：让手机发现我

### 4.1 广播函数逐行走读

主机与控制器同步完成后，`sync_cb`（即 `nimble_on_sync`）被调用，里面就一句：`gatts_start_advertising()`。广播是设备每隔一段间隔喊一嗓子"我在这里，叫这个名字，有这些服务"，手机扫描收到后就能发起连接。

```c
static void gatts_start_advertising(void)
{
    struct ble_hs_adv_fields fields = { 0 };

    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    fields.name = (uint8_t *)BLE_ECHO_ADV_NAME;   /* "Ble_Demo" */
    fields.name_len = (uint8_t)strlen(BLE_ECHO_ADV_NAME);
    fields.name_is_complete = 1;

    static const ble_uuid16_t svc_uuid = BLE_UUID16_INIT(BLE_ECHO_SVC_UUID16);
    fields.uuids16 = (ble_uuid16_t *)&svc_uuid;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    /* ...错误处理... */

    struct ble_gap_adv_params adv_params = { 0 };
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND; /* 可连接广播 */
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN; /* 通用可发现 */

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                           &adv_params, gap_event_handler, NULL);
    /* ... */
}
```

逐段看：

- **`fields.flags`**——广播包必备。`DISC_GEN` 表示通用可发现（手机能扫到）；`BREDR_UNSUP` 表示仅支持 BLE 不支持经典蓝牙，手机就不会试图走老协议
- **`fields.name`**——广播名 Ble_Demo，`name_is_complete = 1` 表示名字没被截断（广播包每段只有 31 字节上限，名字太长会被截断，截断时要设 0）
- **`fields.uuids16`**——广播携带的服务 UUID 列表。**这里藏着一个主工程踩过的坑**：手机 App 常按"广播里的服务 UUID 列表"过滤扫描结果，如果广播包里不带目标 UUID，设备在 App 里就搜不到。主工程按 App 方要求广播 0x280F（App 端写死的过滤常量），本例程广播自己的服务 UUID 0xF001，更符合标准做法
- **`ble_gap_adv_start()` 第 5 参**——又见到熟悉的套路：登记 `gap_event_handler`，之后所有连接相关事件（连上、断开、MTU 协商、订阅）都从它进来

广播包 31 字节的预算，本例程用了：3 字节 flags + 名字约 9 字节 + 1 个服务 UUID 4 字节，绰绰有余。

### 4.2 点火与起跑分离

现在把启动链补完整。`BleEcho_Start()` 四步走完只是"点火"，真正的时序是：

```
创建主机任务 → nimble_port_run() 进事件循环
    → 主机与控制器同步完成（异步，几十~几百毫秒）
    → 协议栈调用 sync_cb → gatts_start_advertising()
    → 串口打印 "Advertising started: Ble_Demo"
```

对照你的实测日志：`NimBLE host task started` 和 `Advertising started` 是两条不同的日志，中间隔的就是那个异步同步过程。**创建任务 ≠ 蓝牙可用**，这是异步协议栈的典型启动形态。

![截图占位：完整启动日志（host task started → host synced → Advertising started）]()

## 五、连接：一行"握手"代码都不用写

### 5.1 从机模式下握手全过程

手机扫描到 Ble_Demo、点击连接——这个过程我们的代码里看不到任何"建立连接"的语句，因为**从机模式下握手全部由协议栈包办**：

```
你写的代码                          协议栈里发生的
─────────────                      ─────────────
ble_gap_adv_start(...)             ① 控制器在广播信道上周期性发广播包
   ↑ 只负责"开始广播"

                                   ② 手机决定连接 → 发 CONNECT_IND 报文
                                      （带手机地址、连接参数、时隙约定）

                                   ③ 双方链路层切换到"连接态"，
                                      按连接间隔定时"约会"收发包

BLE_GAP_EVENT_CONNECT              ④ 协议栈把"连上了"翻译成事件，
   ← 你在这里收到通知                  调用 gap_event_handler
```

应用层只做两件事：**开广播**（表示"我愿意被连"）和**收通知书**（CONNECT 事件里记下 `s_conn_handle`，后续所有 Notify 全靠它定位发往哪条连接）。

另外有个细节：连接建立后**广播会自动停止**——BLE 一条连接独占射频，从机被连后就不再广播了。这解释了为什么断开时（第七节）必须手动重新开广播。

> **为什么连接不用输密码，WiFi 却要输？**
>
> 不是蓝牙不要密码，是本例程把密码层主动关了（`ble_hs_cfg.sm_mitm = 0`——不要求加密配对）。BLE 支持完整配对流程：改一个字段，手机连上后就会弹配对码输入框，之后链路加密、重连免密（bonding）全自动。
>
> 两者设计目标不同：WiFi 连接的本质是"加入共享网络"，密码既是准入凭证又是加密密钥的来源，必须先验后进；BLE 连接的本质只是"建立点对点链路"，谁都能连上说话，真正的权限控制在特征级别——敏感特征可以标记"需加密才能读写"，触发按需配对。**WiFi 是先验明正身再进门，BLE 是先进门、摸敏感东西才查权限。**

## 六、数据链路：echo 回环

连接建立后，真正的主角登场了。手机每次对特征发起读/写操作，协议栈都会调用我们注册的 `gatts_chr_access` 回调：

```c
static int gatts_chr_access(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR &&
        ble_uuid_cmp(ctxt->chr->uuid, &s_write_chr_uuid.u) == 0) {
        /* ...手机往 0xF002 写了数据，echo 处理，见下... */
        return 0;
    }

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR &&
        ble_uuid_cmp(ctxt->chr->uuid, &s_notify_chr_uuid.u) == 0) {
        return 0;   /* 兜底：F003 只配了 NOTIFY 没配读权限，防御性返回空 */
    }

    return BLE_ATT_ERR_UNLIKELY;
}
```

函数开头的两个判断就是"分流器"，逐个拆开：

**第一个判断（写操作 + F002）**：`ctxt` 是"上下文"——协议栈把这次访问的完整现场打包传给你。`ctxt->op` 是操作类型，`ctxt->chr->uuid` 是被访问的特征——**这两个值都是协议栈解析手机报文后填好的，我们的代码只读不写**。两个条件合起来："是写操作，且打在 0xF002 上" → 进入 echo 分支。

**第二个判断（读操作 + F003）**：这是个兜底分支。F003 是通知特征，只配了 NOTIFY 权限不支持读，设备上报数据走的是主动 Notify 不经过访问回调；这里处理读请求只是防御性写法——万一有客户端来读，返回空值避免异常。注意：真正把数据推给手机的，是后面 `ble_gatts_notify_custom()` 那一步，不是这个读分支。

### 6.1 echo 分支内部：mbuf 的进与出

```c
uint16_t om_len = OS_MBUF_PKTLEN(ctxt->om);
ESP_LOGI(TAG, "GATT write recv: %u bytes", om_len);

ble_hs_mbuf_to_flat(ctxt->om, s_echo_buf, sizeof(s_echo_buf), NULL);  /* mbuf → 平坦内存 */

ESP_LOGI(TAG, "GATT write data (%u bytes, hex):", om_len);
log_hex_dump(s_echo_buf, om_len);                                     /* hex 打印 */

struct os_mbuf *om = ble_hs_mbuf_from_flat(s_echo_buf, om_len);       /* 平坦内存 → 新 mbuf */
int rc = ble_gatts_notify_custom(s_conn_handle, s_notify_val_handle, om);  /* Notify 发出 */
```

数据走了这么一趟：

```
手机写入的字节 → ctxt->om（协议栈的 mbuf 链）
    → ble_hs_mbuf_to_flat() 拷到 s_echo_buf（平坦数组，好读好打印）
    → log_hex_dump() 逐字节打印，肉眼核对
    → ble_hs_mbuf_from_flat() 从数组新建一块 mbuf
    → ble_gatts_notify_custom() 发给手机（句柄 18）
```

两个关键点：

**① 为什么不直接把 `ctxt->om` 转发回去？** 因为**它的所有权在协议栈手里**——回调返回后协议栈会回收它，我们无权把这块内存交给发送函数。所以必须"拷出来再装回去"绕一圈。同时 `os_mbuf` 是 NimBLE 的网络缓冲结构（可带分片、不保证连续内存），不能直接当数组读，本来也要转成平坦 buffer。

**② mbuf 的所有权铁律**：新建的 `om` 发送**成功**则所有权移交协议栈（不用管）；发送**失败**则必须自己 `os_mbuf_free(om)` 释放，否则内存泄漏。代码里两处失败分支（分配失败、发送失败）都做了对应处理。

`log_hex_dump` 是联调利器：把手机发来的原始字节按十六进制逐个摆出来（每行 32 字节、行首带偏移量）。联调时第一件事就是核对这行日志——**手机发什么、设备收到什么，肉眼比对**，链路通了才谈得上业务。

### 6.2 效果验证

把手机和串口日志放在一起对照：

![截图占位：手机写入 AA BB 01 02 03 55 + 串口日志对照图]()

手机写入 6 字节，串口打印 `GATT write recv: 6 bytes` + hex 内容，随后 `Echo 6 bytes back`，手机的通知特征收到一模一样的数据——**13 进 18 出**，整条链路闭环。

## 七、GAP 事件：连接的建立与断开

### 7.1 gap_event_handler 逐事件走读

连接、断开、MTU 协商、订阅——这些"链路层事件"不走 `gatts_chr_access`，统一进 `gap_event_handler`。它是在 `ble_gap_adv_start()` 第 5 参注册的，还是"登记回调、等协议栈召唤"的老套路：

```c
static int gap_event_handler(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_conn_handle = event->connect.conn_handle;  /* 记下句柄，Notify 全靠它 */
        } else {
            gatts_start_advertising();  /* 连接建立失败必须重开广播，否则设备隐身 */
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        /* 记录原因码 + 重新广播 */
        break;

    case BLE_GAP_EVENT_MTU:
        /* App 请求更大 MTU（如 256），之后单包可装 MTU-3 字节 */
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        /* 手机订阅/退订了通知特征 */
        break;
    }
    return 0;
}
```

四个事件各有看点：

- **CONNECT 成功**：广播自动停止（连接独占射频），记下 `s_conn_handle`
- **CONNECT 失败**（status != 0）：必须重开广播，否则设备从此隐身
- **MTU 协商**：App 连上后一般会主动请求更大 MTU，你日志里会看到 `MTU updated: 256`——这决定了单包最大 253 字节
- **SUBSCRIBE**：手机点"订阅通知"时触发，只是本地记录状态，不产生协议交互

### 7.2 断连原因码速查表

DISCONNECT 事件里最有价值的是**断开原因码**——联调期必看！NimBLE 的 reason = 0x200 + HCI error code，常见值速查（主工程联调总结）：

| 原因码 | 含义 | 常见场景 |
|---|---|---|
| `0x213` | REMOTE terminated | 手机主动断开（App 侧 disconnect） |
| `0x208` | connection timeout | 链路超时：距离拉远、信号丢失、手机休眠射频 |
| `0x216` | LOCAL host terminated | 设备端主动断（我们调 `ble_gap_terminate`） |
| `0x23e` | failed to establish | 连接建立失败，物理层没握手成功，常见于干扰环境 |

代码里把四个常见值翻译成了人话，日志一眼可读：

```log
W (xxx) ble_echo: BLE disconnected reason=0x208 (connection timeout (链路超时/信号丢失))
```

看到 0x213 不用慌（App 断的正常）；看到 0x208 就要查距离和干扰；看到 0x23e 说明握手没成功，多半是射频环境差。**这张表是产品联调时排查"为什么老掉线"的第一工具。**

### 7.3 断连后自动重新广播

DISCONNECT 分支的最后一行是 `gatts_start_advertising()`——断开即重新广播，回到"等待被连接"状态。不调会怎样？设备从此隐身，手机再也扫不到。加上这一句，整个例程形成完整闭环：**广播 → 连接 → 收发 → 断开 → 重新广播 → ……** 永远 ready，不需要重启。

## 八、停止与释放：BleEcho_Stop

### 8.1 永不返回的循环怎么退出

前面说过 `nimble_port_run()` 阻塞且永不返回——那 `BleEcho_Stop()` 是怎么让它停下来的？

```c
esp_err_t BleEcho_Stop(void)
{
    if (!s_host_started) {
        return ESP_OK;                  /* 同款幂等守卫：没启动就不停 */
    }

    (void)ble_gap_adv_stop();           /* 1. 停广播 */

    int rc = nimble_port_stop();        /* 2. 让主机事件循环退出
                                           （阻塞直到 nimble_port_run() 返回） */

    esp_err_t ret = nimble_port_deinit();  /* 3. 反初始化，释放协议栈内存 */

    s_host_started = false;
    return ESP_OK;
}
```

三步曲与 Start 严格成对：`nimble_port_stop()` 通知事件循环"该下班了"，主机任务里的 `nimble_port_run()` 返回，任务继续走到 `nimble_port_freertos_deinit()` 清理收尾；`nimble_port_deinit()` 反初始化控制器和 HCI，归还全部协议栈内存。

### 8.2 为什么要做这个

demo 里永不 Stop，但**产品里这是刚需**：主工程配网流程结束后就靠这套流程释放约 22KB 内存给业务用。嵌入式设备内存寸土寸金，"蓝牙栈不用了要还内存"是资源管理的必修课——而能 Stop 的前提，就是前面 3.9 节说的"事件循环必须在独立任务里"：如果循环泡在主任务里，调用 Stop 的代码根本没机会执行。

## 九、全流程总结

两张图收束全文：

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/69bb71caef174216aac867fdf75986bf.png)

**阶段 ① 启动链（上电执行一次）**：`app_main`（NVS）→ `BleEcho_Start`（栈初始化 + 注册服务表 + 填配置）→ 创建主机任务（`nimble_port_run` 进事件循环）→ 主机与控制器同步 → 广播开始。

![在这里插入图片描述](https://i-blog.csdnimg.cn/direct/4419359312674980a3b3b359c77b9613.png)

**阶段 ② Echo 循环（连接后反复发生）**：绿色箭头是数据通道——手机 Write 打在句柄 13 进来 → `access_cb` 里转平坦内存、打 hex 日志、新建 mbuf → Notify 从句柄 18 出去；断开后 `gap_event_handler` 自动重新广播，回到"等待连接"。

**13 进、18 出**——和第三节的 ATT 属性表、第六节的串口日志 `att_handle=18` 完全对上。全文三个回调也各就各位：`sync_cb`（就绪开始广播）、`gap_event_handler`（连接事件）、`access_cb`（数据访问），全是"注册给协议栈、事件到了被调用"同一个模式。

## 十、踩坑实录：一次"固件假死"排查

写这篇教程的过程中真实经历了一次诡异故障，排查过程比结论更值得分享。

### 10.1 症状

改完设备名重新烧录后，固件看起来"卡死"了：

- 串口日志停在 `sleep_gpio: Enable automatic switching...`，之后再也不动
- `idf.py monitor` 报 `WARNING: Writing to serial is timing out`
- 手机上怎么都扫不到蓝牙名字
- 重新烧录好几遍，每次都死在同一个地方

### 10.2 排查：日志会骗人，内核不会

日志停在 `sleep_gpio`，第一反应是固件崩在那了——但启动日志里 `app_init`、`heap_init` 都打印了，说明应用已经跑起来，崩在"调度器启动之前"又解释不通。

换思路看系统层证据。`dmesg` 里发现 USB 在反复断开重连：

```log
[940982] USB disconnect, device number 15
[940983] usb 3-2: new device number 16
[940992] USB disconnect, device number 16
[940993] usb 3-2: new device number 17
```

USB-Serial-JTAG 是芯片内置外设——**它反复掉线意味着芯片在反复复位**。真相浮出水面：不是"卡死"，是**复位循环**，每次复位都死在同一个地方、来不及打印任何崩溃信息。

### 10.3 根因：sdkconfig 无声漂移

对比能正常跑的旧版本，发现 `sdkconfig` 里有两处错误配置：

**① 控制台走错了出口**：`CONFIG_ESP_CONSOLE_UART_DEFAULT=y`（控制台走 GPIO 10/11 的 UART）——但这两个 GPIO 在 C61 上正是 USB 的 D+/D- 焊盘，板上也没有独立 USB-UART 转换芯片。启动到 `sleep_gpio` 做 GPIO 隔离时控制台被断开，日志写入永久阻塞——这就是"假死"的真相。

**② 蓝牙控制器被关了**：`CONFIG_BT_CONTROLLER_DISABLED=y` + HCI 走外置 UART（GPIO4/5 @ 921600）。修好控制台后日志里出现了另一波报错：

```log
E (20110) NimBLE: HCI wait for ack returned 19
I (20110) NimBLE: ogf=0x03, ocf=0x0003, core_err=0x13 : BLE_HS_ETIMEOUT_HCI
W (20110) ble_echo: NimBLE host reset, reason=19
```

`ogf=0x03, ocf=0x0003` 是 HCI_Reset 命令——主机每次启动发的第一条"喂，控制器在吗？"，等 ACK 超时说明控制器（射频层）根本没启动，主机在跟一个不存在的芯片说话，于是每 20 秒重试、超时、复位循环。

最讽刺的是：`sdkconfig.defaults` 的注释里早就写明了正确答案（"C61 板只引出 USB 口，无 UART 转换芯片"）——但 `sdkconfig` 是不受版本控制的活文件，不知何时漂移了，没人发现。

### 10.4 教训

1. **`sdkconfig` 必须纳入版本管理**——它是会被 menuconfig、拷贝、误改动的活文件，不在 git 里就无法发现漂移。本例程已修复并把 `sdkconfig` 提交进仓库
2. **环境要和工程配置对齐**——终端里激活的 IDF 版本（5.3）和工程配置的版本（5.5）不一致时，会先遇到链接错误、再遇到构建拒绝。每个工程固定用配套的环境脚本（本例程是 `env55.sh`）
3. **串口日志只是表象，内核证据才可信**——"日志停住"可能是控制台死了而不是固件死了；`dmesg` 看 USB 枚举节奏是判断复位循环的利器
4. **遇到诡异构建/启动问题，先 `idf.py fullclean`**——多版本 IDF 共存的机器上，旧产物混入新构建是常见坑

## 十一、动手作业：给你的例程加一个特征

学完不动手等于没学。试着给例程加一个**可读特征 0xF004**（手机能主动读设备状态）：

1. 在 `s_gatt_services` 的特征数组里加一个元素：UUID 0xF004、flags 加 `BLE_GATT_CHR_F_READ`
2. 在 `gatts_chr_access` 里加一个分支：`op == READ` 且 UUID 匹配 0xF004 时，把数据写进 `ctxt->om` 返回（提示：`os_mbuf_append(ctxt->om, data, len)`）
3. 编译烧录，用手机 App 读 0xF004 验证

改动的只有"图纸"和"回调分流"两处——`count_cfg`/`add_svcs` 一行不用动，它们吃的是同一个数组，加几条自动算几条。这正是声明式 API 的好处：服务的形状全在 `s_gatt_services` 一个数组里。

---

**完整源码**：[tech-vault/esp32/ble_gatts_demo](https://github.com/panda8421/tech-vault/tree/main/esp32/ble_gatts_demo)（含逐行中文注释与 `sdkconfig`）

如果这篇文章对你有帮助，欢迎点赞收藏；有问题欢迎评论区讨论。
