package iosbridge

import (
	"bytes"
	"encoding/json"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/eggleader-zhang/wwmm-remote/network/internal/agent"
	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

func TestBridgeSignAndClose(t *testing.T) {
	wantDigest := []byte("0123456789abcdef0123456789abcdef")
	wantSig := bytes.Repeat([]byte{0x42}, 64)

	var (
		mu       sync.Mutex
		signDone = make(chan struct{})
	)
	var inst *Instance
	inst = New(Callbacks{
		OnEvent: func(raw []byte) {
			var ev agent.Event
			if err := json.Unmarshal(raw, &ev); err != nil {
				return
			}
			if ev.Op == "sign" {
				go func() {
					reply, _ := json.Marshal(agent.Command{
						Op:        "signed",
						Digest:    ev.Digest,
						Signature: wantSig,
					})
					if err := inst.SubmitJSON(reply); err != nil {
						t.Errorf("回填 signed 失败: %v", err)
					}
					mu.Lock()
					select {
					case <-signDone:
					default:
						close(signDone)
					}
					mu.Unlock()
				}()
			}
		},
	})
	defer inst.Close()

	gotSig, err := inst.Sign(wantDigest)
	if err != nil {
		t.Fatalf("Sign 返回错误: %v", err)
	}
	if !bytes.Equal(gotSig, wantSig) {
		t.Fatalf("签名不一致")
	}
	select {
	case <-signDone:
	case <-time.After(time.Second):
		t.Fatal("等待签名回调超时")
	}

	// 重复 Close 必须安全幂等。
	inst.Close()
	inst.Close()

	// 关闭后签名与命令提交必须立即失败。
	if _, err := inst.Sign(wantDigest); err == nil {
		t.Fatal("关闭后 Sign 应返回错误")
	}
	if err := inst.SubmitJSON([]byte(`{"Op":"stop"}`)); err == nil {
		t.Fatal("关闭后 SubmitJSON 应返回错误")
	}
}

func TestBridgeWriteChannelValidation(t *testing.T) {
	inst := New(Callbacks{})
	defer inst.Close()

	validSID := strings.Repeat("ab", 16)
	if err := inst.WriteChannel("bad-sid", p.Control, []byte{1}); err == nil {
		t.Fatal("非法 SID 应被拒绝")
	}
	if err := inst.WriteChannel(validSID, 0, []byte{1}); err == nil {
		t.Fatal("通道 0 应被拒绝")
	}
	if err := inst.WriteChannel(validSID, p.Media+1, []byte{1}); err == nil {
		t.Fatal("越界通道应被拒绝")
	}
	if err := inst.WriteChannel(validSID, p.Control, nil); err == nil {
		t.Fatal("空载荷应被拒绝")
	}
	if err := inst.WriteChannel(validSID, p.Control, make([]byte, MaxChannelPayloadBytes+1)); err == nil {
		t.Fatal("超长载荷应被拒绝")
	}
	// 无活跃会话时合法参数应安全返回 nil（内部直接忽略）。
	if err := inst.WriteChannel(validSID, p.Control, []byte{1, 2, 3}); err != nil {
		t.Fatalf("合法参数不应返回错误: %v", err)
	}
}

func TestBridgeSubmitJSONValidation(t *testing.T) {
	inst := New(Callbacks{})
	defer inst.Close()

	if err := inst.SubmitJSON(nil); err == nil {
		t.Fatal("空 JSON 应返回错误")
	}
	if err := inst.SubmitJSON([]byte("{invalid")); err == nil {
		t.Fatal("非法 JSON 应返回错误")
	}
	if err := inst.SubmitJSON([]byte(`{"Op":"stop"}`)); err != nil {
		t.Fatalf("合法 stop 命令应提交成功: %v", err)
	}
}
