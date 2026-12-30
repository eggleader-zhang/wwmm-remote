// WWMM Remote Go 网络层 iOS 进程内桥接公开 C ABI 头文件。
// 该头文件不含任何 Go c-archive 生成宏，可直接通过 module.modulemap 暴露给 Swift。

#ifndef WWMM_NETWORK_BRIDGE_H
#define WWMM_NETWORK_BRIDGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 事件回调：json_bytes 为 UTF-8 编码的 agent.Event JSON，仅在回调期间有效。
typedef void (*wwmm_net_event_cb)(void *user_data, const uint8_t *json_bytes, int32_t len);

// 通道数据回调：sid_hex 为 32 位小写十六进制字符串，仅在回调期间有效。
typedef void (*wwmm_net_deliver_cb)(
    void *user_data,
    const char *sid_hex,
    uint8_t channel,
    const uint8_t *data,
    int32_t len);

// 创建并启动网络层实例；成功返回 >0 句柄，失败返回 0。
int64_t wwmm_net_create(
    void *user_data,
    wwmm_net_event_cb on_event,
    wwmm_net_deliver_cb on_deliver);

// 提交一条 JSON 格式控制命令；成功返回 0，失败返回负错误码。
int32_t wwmm_net_submit_json(int64_t handle, const uint8_t *json_bytes, int32_t len);

// 向指定会话通道写入密文载荷；成功返回 0，失败返回负错误码。
int32_t wwmm_net_write_channel(
    int64_t handle,
    const char *sid_hex,
    uint8_t channel,
    const uint8_t *data,
    int32_t len);

// 幂等销毁网络层实例；返回后保证不再触发任何外部回调。
void wwmm_net_destroy(int64_t handle);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // WWMM_NETWORK_BRIDGE_H
