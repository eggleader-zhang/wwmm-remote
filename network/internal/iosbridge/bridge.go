// Package iosbridge 为禁止子进程的 iOS 平台提供 Go 网络层的进程内桥接封装，
// 直接复用 internal/agent 的完整信令、账号 REST、WSS、WebRTC 与直连 UDP 能力。
package iosbridge

import (
	"context"
	"encoding/hex"
	"encoding/json"
	"errors"
	"sync"
	"time"

	"github.com/eggleader-zhang/wwmm-remote/network/internal/agent"
	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

// MaxChannelPayloadBytes 与桌面端/管道传输上限严格一致。
const MaxChannelPayloadBytes = 16384

// Callbacks 定义由上层宿主（iOS Swift / C 桥接层）提供的回调。
type Callbacks struct {
	OnEvent   func(jsonBytes []byte)
	OnDeliver func(sid string, channel byte, data []byte)
}

// Instance 表示一个进程内运行的 agent.Client 生命周期实例。
type Instance struct {
	cb      Callbacks
	client  *agent.Client
	cancel  context.CancelFunc
	done    chan struct{}
	exited  chan struct{}
	signed  chan agent.Command
	signMu  sync.Mutex
	closeMu sync.Once
	cbMu    sync.RWMutex
	closed  bool
}

// New 创建并启动进程内网络层实例。
func New(cb Callbacks) *Instance {
	ctx, cancel := context.WithCancel(context.Background())
	inst := &Instance{
		cb:     cb,
		cancel: cancel,
		done:   make(chan struct{}),
		exited: make(chan struct{}),
		signed: make(chan agent.Command, 1),
	}
	inst.client = agent.New(inst)
	go func() {
		defer close(inst.exited)
		inst.client.Run(ctx)
	}()
	return inst
}

// Notify 实现 agent.IO：把事件序列化为 JSON 后投递给宿主回调。
func (inst *Instance) Notify(e agent.Event) {
	data, err := json.Marshal(e)
	if err != nil {
		return
	}
	inst.cbMu.RLock()
	defer inst.cbMu.RUnlock()
	if inst.closed || inst.cb.OnEvent == nil {
		return
	}
	inst.cb.OnEvent(data)
}

// Deliver 实现 agent.IO：把通道密文帧转发给宿主回调。
func (inst *Instance) Deliver(sid string, channel byte, data []byte) {
	inst.cbMu.RLock()
	defer inst.cbMu.RUnlock()
	if inst.closed || inst.cb.OnDeliver == nil {
		return
	}
	inst.cb.OnDeliver(sid, channel, data)
}

// Sign 实现 agent.IO：与 agent.Pipe.Sign 一致，串行向宿主请求设备 Ed25519 签名。
func (inst *Instance) Sign(digest []byte) ([]byte, error) {
	inst.signMu.Lock()
	defer inst.signMu.Unlock()
	// 丢弃上一次超时后可能残留的迟到响应，避免与本次签名摘要错配。
	select {
	case <-inst.signed:
	default:
	}
	inst.Notify(agent.Event{Op: "sign", Digest: digest})
	select {
	case <-inst.done:
	case <-time.After(6 * time.Second):
	case answer := <-inst.signed:
		if string(answer.Digest) == string(digest) && len(answer.Signature) == 64 {
			return answer.Signature, nil
		}
	}
	return nil, errors.New("设备签名失败")
}

// SubmitJSON 解析并提交一条 JSON 格式的 agent.Command；signed 响应直接唤醒 Sign 等待。
func (inst *Instance) SubmitJSON(raw []byte) error {
	if len(raw) == 0 || len(raw) > 1<<20 {
		return errors.New("内部消息长度错误")
	}
	var cmd agent.Command
	if err := json.Unmarshal(raw, &cmd); err != nil {
		return err
	}
	inst.cbMu.RLock()
	closed := inst.closed
	inst.cbMu.RUnlock()
	if closed {
		return errors.New("网络实例已关闭")
	}
	if cmd.Op == "signed" {
		select {
		case inst.signed <- cmd:
			return nil
		default:
			return errors.New("无效签名响应")
		}
	}
	if !inst.client.Submit(cmd) {
		return errors.New("内部命令拥塞")
	}
	return nil
}

// WriteChannel 校验参数并拷贝载荷后写入指定会话通道。
func (inst *Instance) WriteChannel(sid string, channel byte, data []byte) error {
	if channel < 1 || channel > p.Media {
		return errors.New("内部通道无效")
	}
	rawSID, err := hex.DecodeString(sid)
	if err != nil || len(rawSID) != 16 {
		return errors.New("会话标识无效")
	}
	if len(data) == 0 || len(data) > MaxChannelPayloadBytes {
		return errors.New("通道载荷长度错误")
	}
	inst.cbMu.RLock()
	closed := inst.closed
	inst.cbMu.RUnlock()
	if closed {
		return errors.New("网络实例已关闭")
	}
	payload := make([]byte, len(data))
	copy(payload, data)
	inst.client.Write(hex.EncodeToString(rawSID), channel, payload)
	return nil
}

// Close 幂等停止网络实例并等待后台循环与在途回调彻底退出。
func (inst *Instance) Close() {
	inst.closeMu.Do(func() {
		inst.cbMu.Lock()
		inst.closed = true
		inst.cbMu.Unlock()
		close(inst.done)
		inst.cancel()
		<-inst.exited
	})
}
