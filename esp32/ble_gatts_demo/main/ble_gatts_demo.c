#include "ble_gatts_demo.h"

#include <string.h>
#include "freertos/FreeRTOS.h"   /* 必须在 task.h 之前：IDF 5.5 头文件有包含顺序守卫 */
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

/* ============================================================================
 * BLE GATT Echo 例程（NimBLE 主机栈）
 * ----------------------------------------------------------------------------
 * 从 RTK 主工程 main/comm_deal/ble/ble_gatts.c 抽离精简而来，只保留蓝牙本体
 * 最核心的一条链路，用于学习与记录：
 *
 *   上电 → 初始化 NimBLE → 注册 GATT 服务表 → 主机与控制器同步
 *        → 开始广播 → 手机扫描连接 → App 往写特征 Write 任意字节
 *        → 设备原样 Notify 回去（echo）→ 断开后自动重新广播等下一次连接
 *
 * 三个 BLE 基础概念（先看这个再看代码）：
 *   GAP  —— 「谁能让谁看见/连上」：广播、扫描、连接的建立与断开（本文件
 *           gatts_start_advertising / gap_event_handler 部分）
 *   GATT —— 「连上之后聊什么」：服务/特征的数据组织形式，手机按 UUID 找到
 *           特征后可读/写/订阅（本文件 s_gatt_services / gatts_chr_access 部分）
 *   ATT MTU —— 单个 ATT 包的上限。有效数据 = MTU - 3（3 字节是 ATT 头开销）。
 *           MTU 默认 23（只装得下 20 字节），连接后 App 可协商更大值。
 *
 * 与主工程的差异（学习时务必对照）：
 *   1. 去掉 NVS 读 SN 拼广播名 → 例程用固定名，少一层依赖
 *   2. 去掉「静态缓冲池 + 队列 + 独立消费任务」架构 → echo 直接在 GATT
 *      回调里回包。主工程必须解耦，因为配网业务（protobuf 解码、连 WiFi、
 *      写 NVS）是耗时操作，绝不能堵在 NimBLE 主机任务里
 *   3. 去掉配网窗口/关停生命周期管理 → 例程上电就广播，永不关停
 * ============================================================================ */

#define TAG "ble_echo"

/* ================================ 广播与身份 ================================ */

/* 广播名：手机扫描到的设备名。主工程规则是 "Ertk_" + SN 后 6 位（SN 从 NVS
 * 读），例程简化为固定名，逻辑见 ble_gatts.c 的 BleGattService_Start() */
/* 广播名：手机扫描列表里显示的设备名（来自广播包 fields.name）。
 * 主工程规则是 "Ertk_" + SN 后 6 位（SN 从 NVS 读），例程与 Ertk 无关，
 * 用独立的 Ble_Demo 身份；逻辑对照见 ble_gatts.c 的 BleGattService_Start() */
#define BLE_ECHO_ADV_NAME   "Ble_Demo"

/* GAP 服务设备名：连接后手机在 Generic Access 服务里读到的 Device Name。
 * 注意与上面的广播名是两份独立数据（广播名来自广播包 fields.name），
 * 故意设成不同值，方便在手机端对比验证两者的区别 */
#define BLE_ECHO_GAP_NAME   "Ble_Demo_GAP"

/* GATT 三件套 UUID（16 位短 UUID，与主工程完全一致，2026-08-31 已与 App 方对齐）：
 *   0xF001 服务   —— 一个「功能的容器」，下面挂特征
 *   0xF002 写特征 —— 手机往这里写数据（下行：手机 → 设备）
 *   0xF003 通知特征 —— 设备从这里主动上报数据（上行：设备 → 手机）
 * 16 位 UUID 是 SIG 预留/自定义的短编号，完整 128 位 UUID 由蓝牙基 UUID
 * （0000xxxx-0000-1000-8000-00805F9B34FB）拼接而来，NimBLE 自动处理 */
#define BLE_ECHO_SVC_UUID16         0xF001U
#define BLE_ECHO_WRITE_CHR_UUID16   0xF002U
#define BLE_ECHO_NOTIFY_CHR_UUID16  0xF003U

/* ================================ 模块级数据 ================================ */

/* 当前连接句柄：BLE_HS_CONN_HANDLE_NONE = 未连接。
 * NimBLE 用 16 位句柄标识一条连接，之后所有收发（Notify、MTU 查询等）
 * 都要带上它来定位「发给哪条连接」 */
static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;

/* Notify 特征的「值句柄」：ATT 层里每个属性（服务/特征/描述符）都有唯一的
 * 句柄，类似数组下标。发 Notify 必须指定往哪个属性发。
 * 它由协议栈在服务注册时自动回填到服务表的 .val_handle 指针——主机启动前
 * 查不到值（不能用 ble_gatts_find_chr 提前查，会返回 ENOENT），但发送只
 * 发生在连接建立之后，时序上天然安全 */
static uint16_t s_notify_val_handle = 0;

static bool s_host_started = false;

/* echo 暂存缓冲：单次 Write 的有效数据上限 = MTU - 3。
 * 例程首选 MTU 256 → 单包最多 253 字节，512 留足余量 */
static uint8_t s_echo_buf[512];

/* ================================ GATT 服务表 ================================ */

static const ble_uuid16_t s_svc_uuid        = BLE_UUID16_INIT(BLE_ECHO_SVC_UUID16);
static const ble_uuid16_t s_write_chr_uuid  = BLE_UUID16_INIT(BLE_ECHO_WRITE_CHR_UUID16);
static const ble_uuid16_t s_notify_chr_uuid = BLE_UUID16_INIT(BLE_ECHO_NOTIFY_CHR_UUID16);

/* 前向声明 */
static int gatts_chr_access(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *ctxt, void *arg);
static int gap_event_handler(struct ble_gap_event *event, void *arg);
static void gatts_start_advertising(void);

/* GATT 服务表：NimBLE 用一组嵌套静态结构描述「我有哪些服务/特征」。
 * 数组以全零元素结尾（C 结构体数组经典写法），协议栈注册时逐个展开成
 * ATT 属性表。主工程同款结构，多了订阅描述符也没有——Notify 不需要
 * 客户端描述符（CCCD）也能发，CCCD 只是让手机端能「订阅/退订」事件通知 */
static const struct ble_gatt_svc_def s_gatt_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,        /* 主服务（区别于次级服务） */
        .uuid = &s_svc_uuid.u,                    /* 0xF001 */
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                /* 写特征 0xF002：手机 → 设备。
                 * flags 决定手机端能对它做什么：
                 *   WRITE       —— Write With Response（写完等设备 ACK，可靠）
                 *   WRITE_NO_RSP —— Write Without Response（不等 ACK，快）
                 * App 实际用 Write-Without-Response 下发配网报文 */
                .uuid = &s_write_chr_uuid.u,
                .access_cb = gatts_chr_access,    /* 手机读写该特征时触发 */
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                /* 通知特征 0xF003：设备 → 手机。设备可随时 Notify，
                 * 手机端「订阅」只是本地记录状态，不产生协议交互 */
                .uuid = &s_notify_chr_uuid.u,
                .access_cb = gatts_chr_access,
                .flags = BLE_GATT_CHR_F_NOTIFY,
                /* 值句柄由协议栈在服务注册时自动回填（见 s_notify_val_handle 注释） */
                .val_handle = &s_notify_val_handle,
            },
            {
                0, /* 本服务特征列表结束 */
            },
        },
    },
    {
        0, /* 服务表结束 */
    },
};

/* ================================ GATT 特征访问回调 ================================ */

/* hex 视图打印：肉眼核对手机发来的原始字节。每行最多 32 字节，
 * 超长数据（单包最大 253 字节）分段输出，行首带偏移量方便定位 */
static void log_hex_dump(const uint8_t *data, uint16_t len)
{
    char line[3 * 32 + 1];
    uint16_t off = 0;
    while (off < len) {
        uint16_t n = (len - off > 32) ? 32 : (uint16_t)(len - off);
        uint16_t pos = 0;
        for (uint16_t i = 0; i < n; i++) {
            pos += (uint16_t)sprintf(line + pos, "%02X ", data[off + i]);
        }
        line[pos - 1] = '\0';   /* 去掉行尾多余空格 */
        ESP_LOGI(TAG, "  [%04u] %s", off, line);
        off += n;
    }
}

/* 手机的每次读/写都会进这个回调（在 NimBLE 主机任务上下文执行！）。
 * ⚠ 学习重点：这个回调运行在协议栈主机任务里，只适合做「立刻能完成」的
 * 轻量事。主工程在这里只做「把字节拷进缓冲池+丢队列」就返回，业务处理
 * 交给独立任务——因为配网流程里的 protobuf 解码、WiFi 连接、NVS 写入都
 * 可能阻塞几百毫秒甚至秒级，堵在这里会拖死整个蓝牙协议栈。echo 不耗时，
 * 所以本例程直接在回调里处理，是最简形态 */
static int gatts_chr_access(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    /* ---- 手机往写特征（0xF002）写了数据 ---- */
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR &&
        ble_uuid_cmp(ctxt->chr->uuid, &s_write_chr_uuid.u) == 0) {

        /* ctxt->om 是 os_mbuf 链：NimBLE 的网络缓冲结构（可带分片、不保证
         * 连续内存），不能直接当数组读，要转成平坦 buffer */
        uint16_t om_len = OS_MBUF_PKTLEN(ctxt->om);
        ESP_LOGI(TAG, "GATT write recv: %u bytes", om_len);

        if (om_len > sizeof(s_echo_buf)) {
            ESP_LOGW(TAG, "Write %u B exceeds echo buffer, drop", om_len);
            return BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        /* mbuf → 平坦内存 */
        ble_hs_mbuf_to_flat(ctxt->om, s_echo_buf, sizeof(s_echo_buf), NULL);

        /* hex 打印手机发来的原始字节，方便联调核对 */
        ESP_LOGI(TAG, "GATT write data (%u bytes, hex):", om_len);
        log_hex_dump(s_echo_buf, om_len);

        /* 原样回给手机（echo）：平坦内存 → 新 mbuf → Notify 发出。
         * 注意不能直接把 ctxt->om 还回去发——它的所有权在协议栈手里，
         * 回调返回后会被协议栈回收，必须自己新建一块 */
        struct os_mbuf *om = ble_hs_mbuf_from_flat(s_echo_buf, om_len);
        if (om == NULL) {
            ESP_LOGE(TAG, "notify mbuf alloc failed");
            return BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        int rc = ble_gatts_notify_custom(s_conn_handle, s_notify_val_handle, om);
        if (rc != 0) {
            os_mbuf_free(om);   /* 发送失败需自行释放，成功则所有权移交协议栈 */
            ESP_LOGE(TAG, "notify failed rc=%d", rc);
            return BLE_ATT_ERR_UNLIKELY;
        }
        ESP_LOGI(TAG, "Echo %u bytes back", om_len);
        return 0;   /* 返回 0 = 写成功（Write With Response 时此值作为 ACK） */
    }

    /* ---- 手机读通知特征（订阅流程中可能出现）：无数据可给，返回空即可 ---- */
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR &&
        ble_uuid_cmp(ctxt->chr->uuid, &s_notify_chr_uuid.u) == 0) {
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

/* ================================ 广播（GAP） ================================ */

/* 广播 = 设备每隔一段间隔喊一嗓子「我在这里，叫这个名字，有这些服务」。
 * 手机端扫描收到广播包后即可发起连接。
 * 广播包只有 31 字节，装不下太多内容；本例程装了：3 字节 flags +
 * 名字（约 9 字节）+ 1 个服务 UUID（4 字节），绰绰有余。
 * 主工程曾踩坑：App 端按「广播里的服务 UUID 列表」过滤扫描结果，
 * 广播包里不带目标 UUID，设备在 App 里就搜不到（2026-08-29 确认） */
static void gatts_start_advertising(void)
{
    struct ble_hs_adv_fields fields = { 0 };

    /* flags 是广播包必备：
     *   DISC_GEN    —— 通用可发现（手机能扫到）
     *   BREDR_UNSUP —— 仅支持 BLE，不支持经典蓝牙（手机不会试图走 BR/EDR） */
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    /* 完整设备名（name_is_complete=1 表示名字没被截断） */
    fields.name = (uint8_t *)BLE_ECHO_ADV_NAME;
    fields.name_len = (uint8_t)strlen(BLE_ECHO_ADV_NAME);
    fields.name_is_complete = 1;

    /* 广播携带的服务 UUID 列表：手机 App 常用它过滤扫描结果。
     * 主工程按 App 方要求广播的是 0x280F（App 端写死的过滤常量）；
     * 本例程广播自己的服务 UUID 0xF001，更符合标准做法 */
    static const ble_uuid16_t svc_uuid = BLE_UUID16_INIT(BLE_ECHO_SVC_UUID16);
    fields.uuids16 = (ble_uuid16_t *)&svc_uuid;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv set fields failed rc=%d", rc);
        return;
    }

    struct ble_gap_adv_params adv_params = { 0 };
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;   /* UND = 可连接广播（Undirected） */
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;   /* 通用可发现 */

    /* BLE_HS_FOREVER = 一直广播直到被连接；第 5 参是本设备的 GAP 事件回调 */
    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                           &adv_params, gap_event_handler, NULL);
    if ((rc != 0) && (rc != BLE_HS_EALREADY)) {
        ESP_LOGE(TAG, "adv start failed rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "Advertising started: \"%s\"", BLE_ECHO_ADV_NAME);
    }
}

/* ================================ GAP 事件回调 ================================ */

/* 连接的建立/断开/参数更新等事件都从这里进来（广播回调在 adv_start 第 5 参注册） */
static int gap_event_handler(struct ble_gap_event *event, void *arg)
{
    (void)arg;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            /* 连接建立：广播自动停止（BLE 一条连接独占射频，从机被连后不再广播）。
             * 记下句柄，后续 Notify 全靠它 */
            s_conn_handle = event->connect.conn_handle;
            ESP_LOGI(TAG, "BLE connected, handle=%d", s_conn_handle);
        } else {
            /* status != 0 = 连接建立失败，必须重新开广播，否则设备从此隐身 */
            ESP_LOGW(TAG, "BLE connect failed status=%d, restart adv",
                     event->connect.status);
            gatts_start_advertising();
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT: {
        /* 断开原因码：联调期必看！NimBLE reason = 0x200 + HCI error code，
         * 常见值速查（主工程联调总结）：
         *   0x213  手机主动断开（App 侧 disconnect）
         *   0x208  链路超时（距离拉远/信号丢失/手机休眠射频）
         *   0x216  设备端主动断开（我们调 ble_gap_terminate 时的场景）
         *   0x23e  连接建立失败（物理层没握手成功，常见于干扰环境） */
        int disc_reason = event->disconnect.reason;
        const char *why = "other (查 HCI error 表)";
        if (disc_reason == 0x213) {
            why = "REMOTE terminated (App 主动断开)";
        } else if (disc_reason == 0x208) {
            why = "connection timeout (链路超时/信号丢失)";
        } else if (disc_reason == 0x216) {
            why = "LOCAL host terminated (设备端主动断)";
        } else if (disc_reason == 0x23e) {
            why = "failed to establish (连接建立失败)";
        }
        ESP_LOGW(TAG, "BLE disconnected reason=0x%x (%s)", disc_reason, why);
        s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        /* 断开即重新广播，回到「等待被连接」状态，形成完整闭环 */
        gatts_start_advertising();
        break;
    }

    case BLE_GAP_EVENT_MTU:
        /* MTU 协商完成：App 连上后一般会主动请求更大的 MTU（如 256），
         * 之后单包 Notify 就能装 MTU-3 字节有效数据 */
        ESP_LOGI(TAG, "MTU updated: %d", event->mtu.value);
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI(TAG, "Subscribe event, notify %s",
                 event->subscribe.cur_notify ? "enabled" : "disabled");
        break;

    default:
        break;
    }
    return 0;
}

/* ================================ NimBLE 主机回调 ================================ */

/* 主机（host）与控制器（controller）完成同步后回调——此时设备地址等底层
 * 已就绪，可以开始广播了。NimBLE 分两层：控制器管射频收发包，主机管
 * GAP/GATT 协议逻辑，两层之间走 HCI。同步完成 = 两层都活了 */
static void nimble_on_sync(void)
{
    ESP_LOGI(TAG, "NimBLE host synced");
    gatts_start_advertising();
}

static void nimble_on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE host reset, reason=%d", reason);
}

/* NimBLE 主机任务：协议栈的心脏，所有 GAP/GATT 事件、回调都在它的上下文跑。
 * nimble_port_run() 阻塞运行事件循环，直到 BleEcho_Stop() 里调
 * nimble_port_stop() 才返回 */
static void nimble_host_task(void *param)
{
    (void)param;
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();              /* 阻塞，直到协议栈停止 */
    nimble_port_freertos_deinit();
}

/* ================================ 生命周期 ================================ */

esp_err_t BleEcho_Start(void)
{
    if (s_host_started) {
        return ESP_OK;
    }

    /* 步骤 1：初始化控制器 + HCI + 主机基础层。
     * IDF 5.3 起统一入口就是它，内部依次完成「BT 控制器初始化 → 使能 →
     * HCI 通道注册」，不能单独先调 esp_nimble_hci_init()（控制器没启动
     * 会返回 ESP_FAIL） */
    esp_err_t ret = nimble_port_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nimble port init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 步骤 2：初始化 GAP/GATT 标准服务（0x1800 设备名服务等）并注册自定义服务表 */
    ble_svc_gap_init();
    ble_svc_gatt_init();

    ret = ble_gatts_count_cfg(s_gatt_services);   /* 预统计属性数量，分配 ATT 表 */
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gatts count cfg failed");
        return ret;
    }
    ret = ble_gatts_add_svcs(s_gatt_services);    /* 把服务表写入 ATT 属性表 */
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gatts add svcs failed");
        return ret;
    }
    ble_svc_gap_device_name_set(BLE_ECHO_GAP_NAME);

    /* 步骤 3：主机配置（ble_hs_cfg 是 NimBLE 的全局配置结构体，填给协议栈看，
     * 协议栈内部在配对/同步等时机查阅，应用层赋值后不再直接使用）。
     * ⚠ 必须在 nimble_port_init() 之后、nimble_port_freertos_init() 之前填好——
     * 主机任务一跑起来就会读这些配置，晚了赶不上首次同步事件。
     * sm_* 是安全管理器（Security Manager）参数：本例程全 0 = 不配对不加密，
     * 明文传输——主工程现状也是明文，「是否需要 ATT 加密 / bonding」是与
     * 协议方的遗留待确认项。若需要安全链路：打开 sm_bonding/sm_mitm/sm_sc
     * 并实现 NVS 密钥存储 */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;   /* IO 能力：无键盘无屏幕（不弹配对框） */
    ble_hs_cfg.sm_bonding = 0;                    /* 绑定：不保存配对密钥到 NVS */
    ble_hs_cfg.sm_mitm = 0;                       /* MITM 防护：不要求加密链路 */
    ble_hs_cfg.sm_sc = 0;                         /* 不使用 LE Secure Connections 配对算法 */
    ble_hs_cfg.sync_cb = nimble_on_sync;          /* 主机与控制器同步成功 → 请调它（开始广播） */
    ble_hs_cfg.reset_cb = nimble_on_reset;        /* 协议栈异常复位 → 请调它 */

    /* 步骤 4：创建主机任务，事件循环跑起来。之后 sync_cb 被调 → 广播开始 */
    nimble_port_freertos_init(nimble_host_task);
    s_host_started = true;

    ESP_LOGI(TAG, "BLE echo GATT service ready (svc=0x%04X wr=0x%04X nt=0x%04X)",
             BLE_ECHO_SVC_UUID16, BLE_ECHO_WRITE_CHR_UUID16, BLE_ECHO_NOTIFY_CHR_UUID16);
    return ESP_OK;
}

/* 拆除三步曲：与 Start 严格成对。演示了「蓝牙栈不用了要还内存」的正确姿势
 * （主工程配网结束后就是靠这套流程释放 ~22KB 内存） */
esp_err_t BleEcho_Stop(void)
{
    if (!s_host_started) {
        return ESP_OK;
    }

    /* 1. 停广播（不在广播态时返回非 0，忽略即可） */
    (void)ble_gap_adv_stop();

    /* 2. 退出主机事件循环：阻塞直到主机任务的 nimble_port_run() 返回 */
    int rc = nimble_port_stop();
    if (rc != 0) {
        ESP_LOGE(TAG, "nimble_port_stop failed rc=%d", rc);
        return ESP_FAIL;
    }

    /* 3. 反初始化控制器 + HCI，释放协议栈内存（与 nimble_port_init 成对） */
    esp_err_t ret = nimble_port_deinit();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_deinit failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
    s_host_started = false;
    ESP_LOGI(TAG, "BLE stack stopped and deinited (RAM released)");
    return ESP_OK;
}

bool BleEcho_IsConnected(void)
{
    return (s_conn_handle != BLE_HS_CONN_HANDLE_NONE);
}

/* ================================ 入口 ================================ */

void app_main(void)
{
    /* NVS 初始化：NimBLE 的 bonding（配对密钥存储）依赖 NVS。
     * 本例程虽没开加密，但保留标准初始化流程，与官方例程一致；
     * 主工程里 NVS 还承担凭证/产线 SN 存储等职责 */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(BleEcho_Start());

    ESP_LOGI(TAG, "Demo ready: 用手机 BLE 调试工具（如 nRF Connect）");
    ESP_LOGI(TAG, "  1. 扫描并连接 \"%s\"", BLE_ECHO_ADV_NAME);
    ESP_LOGI(TAG, "  2. 找到写特征 0xF002，往里写任意字节");
    ESP_LOGI(TAG, "  3. 订阅通知特征 0xF003，可看到写入内容被原样回传");

    /* app_main 返回后，BLE 的所有事件都在 NimBLE 主机任务 + 回调里处理，
     * 无需主循环。主工程因为要做配网消息分发，才有独立的 ble_ctl 消费任务 */
}
