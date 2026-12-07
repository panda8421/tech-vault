#ifndef _BLE_GATTS_DEMO_H_
#define _BLE_GATTS_DEMO_H_

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

/* ============================================================================
 * BLE GATT Echo 例程对外接口（NimBLE 主机栈）
 * ----------------------------------------------------------------------------
 * 从 RTK 主工程 main/comm_deal/ble/ble_gatts.c/h 抽离精简而来。
 * API 与主工程保持同名风格，方便对照学习：
 *
 *   BleEcho_Start()   ≈ BleGattService_Start()
 *   BleEcho_Stop()    ≈ BleGattService_Stop()
 *   BleEcho_IsConnected() ≈ BleGattService_IsConnected()
 *
 * 例程行为：广播 → 手机连接 → App 往写特征写什么，设备就 Notify 回什么（echo）。
 * ============================================================================ */

/* ---------------------------------------------------------------------------
 * BleEcho_Start
 * 一条龙完成：初始化蓝牙控制器 + NimBLE 主机 + 注册 GATT 服务表，
 * 主机与控制器同步成功后自动开始广播（内部会创建 NimBLE 主机任务）。
 * ------------------------------------------------------------------------- */
esp_err_t BleEcho_Start(void);

/* ---------------------------------------------------------------------------
 * BleEcho_Stop
 * 反向拆除：停广播 → 退出主机事件循环 → 反初始化控制器，释放协议栈内存。
 * ⚠ 不得在 NimBLE 主机任务内调用（本例程在 app_main 上下文调用）。
 * ------------------------------------------------------------------------- */
esp_err_t BleEcho_Stop(void);

/* 当前是否有手机连着 */
bool BleEcho_IsConnected(void);

#endif /* _BLE_GATTS_DEMO_H_ */
