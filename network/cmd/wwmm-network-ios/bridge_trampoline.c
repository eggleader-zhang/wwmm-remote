// C 公开 API 封装与回调函数指针转发器：
// 1) 为 wwmm_network_bridge.h 中的带 const 公开函数提供实现，并转发给 Go 导出的无 const 内部符号；
// 2) 供 Go 通过 cgo 安全触发 Swift/C 注册的函数指针回调。

#if defined(__APPLE__)

#include "wwmm_network_bridge.h"

// 由 Go //export 生成的内部符号（cgo 不保留 const 限定符）。
extern int64_t wwmm_go_net_create(
    void *user_data,
    wwmm_net_event_cb on_event,
    wwmm_net_deliver_cb on_deliver);
extern int32_t wwmm_go_net_submit_json(int64_t handle, uint8_t *json_bytes, int32_t len);
extern int32_t wwmm_go_net_write_channel(
    int64_t handle,
    char *sid_hex,
    uint8_t channel,
    uint8_t *data,
    int32_t len);
extern void wwmm_go_net_destroy(int64_t handle);

int64_t wwmm_net_create(
    void *user_data,
    wwmm_net_event_cb on_event,
    wwmm_net_deliver_cb on_deliver)
{
    return wwmm_go_net_create(user_data, on_event, on_deliver);
}

int32_t wwmm_net_submit_json(int64_t handle, const uint8_t *json_bytes, int32_t len)
{
    return wwmm_go_net_submit_json(handle, (uint8_t *)json_bytes, len);
}

int32_t wwmm_net_write_channel(
    int64_t handle,
    const char *sid_hex,
    uint8_t channel,
    const uint8_t *data,
    int32_t len)
{
    return wwmm_go_net_write_channel(handle, (char *)sid_hex, channel, (uint8_t *)data, len);
}

void wwmm_net_destroy(int64_t handle)
{
    wwmm_go_net_destroy(handle);
}

void wwmm_call_event_cb(
    wwmm_net_event_cb cb,
    void *user_data,
    const uint8_t *json_bytes,
    int32_t len)
{
    if (cb != 0)
    {
        cb(user_data, json_bytes, len);
    }
}

void wwmm_call_deliver_cb(
    wwmm_net_deliver_cb cb,
    void *user_data,
    const char *sid_hex,
    uint8_t channel,
    const uint8_t *data,
    int32_t len)
{
    if (cb != 0)
    {
        cb(user_data, sid_hex, channel, data, len);
    }
}

#endif // defined(__APPLE__)
