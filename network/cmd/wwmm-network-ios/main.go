//go:build cgo && (ios || darwin)

package main

/*
#include "wwmm_network_bridge.h"
#include <stdlib.h>

extern void wwmm_call_event_cb(
    wwmm_net_event_cb cb,
    void *user_data,
    const uint8_t *json_bytes,
    int32_t len);

extern void wwmm_call_deliver_cb(
    wwmm_net_deliver_cb cb,
    void *user_data,
    const char *sid_hex,
    uint8_t channel,
    const uint8_t *data,
    int32_t len);
*/
import "C"

import (
	"sync"
	"unsafe"

	"github.com/eggleader-zhang/wwmm-remote/network/internal/iosbridge"
)

type bridgeEntry struct {
	inst      *iosbridge.Instance
	userData  unsafe.Pointer
	onEvent   C.wwmm_net_event_cb
	onDeliver C.wwmm_net_deliver_cb
	cbMu      sync.RWMutex
	destroyed bool
}

var (
	entriesMu  sync.Mutex
	entries    = map[int64]*bridgeEntry{}
	nextHandle int64 = 1
)

func getEntry(handle int64) *bridgeEntry {
	if handle <= 0 {
		return nil
	}
	entriesMu.Lock()
	defer entriesMu.Unlock()
	return entries[handle]
}

//export wwmm_go_net_create
func wwmm_go_net_create(
	userData unsafe.Pointer,
	onEvent C.wwmm_net_event_cb,
	onDeliver C.wwmm_net_deliver_cb,
) C.int64_t {
	entry := &bridgeEntry{
		userData:  userData,
		onEvent:   onEvent,
		onDeliver: onDeliver,
	}
	entry.inst = iosbridge.New(iosbridge.Callbacks{
		OnEvent: func(jsonBytes []byte) {
			if len(jsonBytes) == 0 {
				return
			}
			entry.cbMu.RLock()
			defer entry.cbMu.RUnlock()
			if entry.destroyed || entry.onEvent == nil {
				return
			}
			C.wwmm_call_event_cb(
				entry.onEvent,
				entry.userData,
				(*C.uint8_t)(unsafe.Pointer(&jsonBytes[0])),
				C.int32_t(len(jsonBytes)),
			)
		},
		OnDeliver: func(sid string, channel byte, data []byte) {
			if len(data) == 0 {
				return
			}
			entry.cbMu.RLock()
			defer entry.cbMu.RUnlock()
			if entry.destroyed || entry.onDeliver == nil {
				return
			}
			cSid := C.CString(sid)
			defer C.free(unsafe.Pointer(cSid))
			C.wwmm_call_deliver_cb(
				entry.onDeliver,
				entry.userData,
				cSid,
				C.uint8_t(channel),
				(*C.uint8_t)(unsafe.Pointer(&data[0])),
				C.int32_t(len(data)),
			)
		},
	})

	entriesMu.Lock()
	handle := nextHandle
	nextHandle++
	if nextHandle <= 0 {
		nextHandle = 1
	}
	entries[handle] = entry
	entriesMu.Unlock()
	return C.int64_t(handle)
}

//export wwmm_go_net_submit_json
func wwmm_go_net_submit_json(handle C.int64_t, jsonBytes *C.uint8_t, len C.int32_t) C.int32_t {
	entry := getEntry(int64(handle))
	if entry == nil {
		return -1
	}
	if jsonBytes == nil || len <= 0 {
		return -2
	}
	buf := C.GoBytes(unsafe.Pointer(jsonBytes), len)
	if err := entry.inst.SubmitJSON(buf); err != nil {
		return -3
	}
	return 0
}

//export wwmm_go_net_write_channel
func wwmm_go_net_write_channel(
	handle C.int64_t,
	sidHex *C.char,
	channel C.uint8_t,
	data *C.uint8_t,
	len C.int32_t,
) C.int32_t {
	entry := getEntry(int64(handle))
	if entry == nil {
		return -1
	}
	if sidHex == nil || data == nil || len <= 0 {
		return -2
	}
	sid := C.GoString(sidHex)
	payload := C.GoBytes(unsafe.Pointer(data), len)
	if err := entry.inst.WriteChannel(sid, byte(channel), payload); err != nil {
		return -3
	}
	return 0
}

//export wwmm_go_net_destroy
func wwmm_go_net_destroy(handle C.int64_t) {
	entriesMu.Lock()
	entry := entries[int64(handle)]
	if entry != nil {
		delete(entries, int64(handle))
	}
	entriesMu.Unlock()
	if entry == nil {
		return
	}
	// 先加写锁标记销毁并等待所有在途外部回调退出，避免 Swift 对象释放后发生悬空回调。
	entry.cbMu.Lock()
	entry.destroyed = true
	entry.onEvent = nil
	entry.onDeliver = nil
	entry.userData = nil
	entry.cbMu.Unlock()
	entry.inst.Close()
}

// c-archive 模式要求存在 main 函数。
func main() {}
