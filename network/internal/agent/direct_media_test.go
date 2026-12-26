package agent

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"sync/atomic"
	"testing"
	"testing/synctest"
	"time"

	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

// 只在测试的虚拟时钟中推进确认进度，不依赖本机网速或操作系统调度。
type mediaWindowStub struct {
	buffered atomic.Uint64
	low      uint64
	notify   func()
	sent     [][]byte
}

func (s *mediaWindowStub) BufferedAmount() uint64                 { return s.buffered.Load() }
func (s *mediaWindowStub) SetBufferedAmountLowThreshold(n uint64) { s.low = n }
func (s *mediaWindowStub) OnBufferedAmountLow(f func())           { s.notify = f }
func (s *mediaWindowStub) Send(data []byte) error {
	s.buffered.Add(uint64(len(data)))
	s.sent = append(s.sent, data)
	return nil
}

func TestDirectMediaBackpressure(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		dc := &mediaWindowStub{}
		send := directMediaSender(t.Context(), dc)
		if dc.low == 0 || dc.low >= directMediaWindow {
			t.Fatal("低水位必须小于媒体发送上限")
		}
		// 模拟关键帧连续到达，直到实际积压超过上限。此前的过期通知不能放行下一片。
		packet := make([]byte, 1180)
		for dc.buffered.Load() <= directMediaWindow {
			if err := send(packet); err != nil {
				t.Fatal(err)
			}
		}
		before := len(dc.sent)
		dc.notify()
		last := []byte("关键帧最后一片")
		done := make(chan error, 1)
		go func() { done <- send(last) }()
		synctest.Wait()
		if len(done) != 0 || len(dc.sent) != before {
			t.Fatal("高水位时发送协程未等待")
		}
		dc.buffered.Store(dc.low)
		dc.notify()
		synctest.Wait()
		if len(done) == 0 || <-done != nil || len(dc.sent) != before+1 || !bytes.Equal(dc.sent[before], last) {
			t.Fatal("排空后没有立即发送等待中的原分片")
		}

		// 即使没有低水位回调，积压一旦消退也应在下一次复查时恢复。
		dc.buffered.Store(directMediaWindow + 1)
		go func() { done <- send(last) }()
		synctest.Wait()
		dc.buffered.Store(0)
		time.Sleep(30 * time.Millisecond)
		synctest.Wait()
		if len(done) == 0 || <-done != nil || len(dc.sent) != before+2 {
			t.Fatal("低水位通知遗漏导致假超时")
		}
	})
}

func TestDirectMediaCancelAndTimeout(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		dc := &mediaWindowStub{}
		dc.buffered.Store(directMediaWindow + 1)
		ctx, cancel := context.WithCancel(t.Context())
		send := directMediaSender(ctx, dc)
		done := make(chan error, 1)
		go func() { done <- send([]byte{1}) }()
		synctest.Wait()
		cancel()
		if err := <-done; !errors.Is(err, context.Canceled) {
			t.Fatalf("取消时仍在等待或发送：%v", err)
		}
		start := time.Now()
		err := directMediaSender(t.Context(), dc)([]byte{2})
		if elapsed := time.Since(start); err == nil || elapsed < 5*time.Second || elapsed > 6*time.Second || len(dc.sent) != 0 {
			t.Fatal("持续拥塞未按时退出，或把未发送的分片标记为成功")
		}
	})
}

// 固定端口反向突发发送约 553 KiB，超过直连窗口。媒体无序，按序号判定完整性。
func TestDirectPortMediaBurst(t *testing.T) {
	viewer, host, _ := setup(t, true)
	linkPeers(t, viewer, host, 0, 0, "", freeUDPPort(t), 0, "")
	sid := p.Random(16)
	viewer.Submit(Command{Op: "dial", SID: sid, Kind: "control", ID: host.id})
	host.wait(t, "invite")
	host.Submit(Command{Op: "allow", SID: sid})
	waitRoute(t, viewer, "direct_port")
	waitRoute(t, host, "direct_port")

	const count = 480
	for i := range count {
		packet := make([]byte, 1180)
		binary.BigEndian.PutUint16(packet, uint16(i))
		host.Write(sid, p.Media, packet)
	}
	host.Write(sid, p.Control, []byte("control"))
	received := make(map[uint16]bool)
	control := false
	timeout := time.After(3 * time.Second)
	for len(received) < count || !control {
		select {
		case f := <-viewer.packets:
			if f.channel == p.Control && string(f.data) == "control" {
				control = true
				continue
			}
			if f.channel != p.Media || len(f.data) != 1180 {
				t.Fatal("收到意外报文")
			}
			seq := binary.BigEndian.Uint16(f.data)
			if seq >= count || received[seq] {
				t.Fatalf("序号异常：%d", seq)
			}
			received[seq] = true
		case <-timeout:
			t.Fatalf("反向传输不完整：媒体 %d/%d，控制 %v", len(received), count, control)
		}
	}
	viewer.Submit(Command{Op: "stop", SID: sid})
	viewer.wait(t, "ended")
	host.wait(t, "ended")
}
