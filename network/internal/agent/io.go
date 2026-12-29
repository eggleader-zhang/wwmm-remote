// Package agent 运行在受桌面端管理的辅助进程内，标准流承载控制命令和端到端密文。
// 通信仅使用匿名管道，不监听本地 TCP 端口，设备私钥始终保留在 Qt 进程。
package agent

import (
	"context"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"sync"
	"time"

	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

type Command struct {
	Op, URL, Hub, ID, Code, SID, Kind   string
	Key, Digest, Signature              []byte
	Platform                            int
	Receive, Relay, Open, TransportLost bool
	Peers                               map[string][]byte

	Force  bool   `json:"Force,omitempty"`
	Reason string `json:"Reason,omitempty"`

	// 账号与云端命令字段；沿用既有管道的首字母大写 JSON 命名风格并省略空值。
	ReqID        string `json:"ReqID,omitempty"`
	Email        string `json:"Email,omitempty"`
	Password     string `json:"Password,omitempty"`
	NewPassword  string `json:"NewPassword,omitempty"`
	Nickname     string `json:"Nickname,omitempty"`
	Name         string `json:"Name,omitempty"`
	Purpose      string `json:"Purpose,omitempty"`
	AccessToken  string `json:"AccessToken,omitempty"`
	RefreshToken string `json:"RefreshToken,omitempty"`
	DeviceID     string `json:"DeviceID,omitempty"`
	AccessMode   string `json:"AccessMode,omitempty"`
	Receiving    *bool  `json:"Receiving,omitempty"`

	// 本机固定公网 UDP 端口直连配置；沿用既有首字母大写 JSON 命名风格并省略空值。
	// PublicPort 为对外宣告的公网端口，LocalPort 为 0 时与本机端口一致，PublicHost 留空时自动从 STUN 获取。
	PublicPort int    `json:"PublicPort,omitempty"`
	LocalPort  int    `json:"LocalPort,omitempty"`
	PublicHost string `json:"PublicHost,omitempty"`
}
type Event struct {
	Op, Hub, ID, SID, Kind, Message, Route string
	Key, Digest                            []byte
	Platform                               int
	Host, Online                           bool

	Force  bool   `json:"Force,omitempty"`
	Holder string `json:"Holder,omitempty"`

	// 账号响应字段；旧事件不携带这些字段，避免向旧客户端输出多余噪音。
	ReqID string          `json:"ReqID,omitempty"`
	Code  string          `json:"Code,omitempty"`
	OK    bool            `json:"OK,omitempty"`
	Data  json.RawMessage `json:"Data,omitempty"`
}
type frame struct {
	sid     string
	channel byte
	data    []byte
}

type IO interface {
	Sign([]byte) ([]byte, error)
	Notify(Event)
	Deliver(string, byte, []byte)
}
type Pipe struct {
	In     io.Reader
	Out    io.Writer
	mu     sync.Mutex
	signMu sync.Mutex
	initMu sync.Once
	signed chan Command
	done   chan struct{}
}

// initChannels 保证签名与读循环通道只初始化一次，避免启动竞态。
func (h *Pipe) initChannels() {
	h.initMu.Do(func() {
		h.signed = make(chan Command, 1)
		h.done = make(chan struct{})
	})
}

func (h *Pipe) send(t byte, sid string, b []byte) {
	// 一次写完整帧，媒体、信令与文件可来自不同协程。
	header := make([]byte, 5, 21+len(b))
	header[4] = t
	if t != 0 {
		raw, e := hex.DecodeString(sid)
		if e != nil || len(raw) != 16 {
			return
		}
		header = append(header, raw...)
	}
	binary.BigEndian.PutUint32(header, uint32(len(header)-4+len(b)))
	h.mu.Lock()
	defer h.mu.Unlock()
	h.Out.Write(append(header, b...))
}
func (h *Pipe) Notify(e Event)                                { d, _ := json.Marshal(e); h.send(0, "", d) }
func (h *Pipe) Deliver(sid string, channel byte, data []byte) { h.send(channel, sid, data) }
func (h *Pipe) Sign(digest []byte) ([]byte, error) {
	// 账号 REST 与 WSS 协程可能同时请求签名，必须串行化整个请求和等待响应过程。
	h.initChannels()
	h.signMu.Lock()
	defer h.signMu.Unlock()
	// 清理上一次超时后可能残留的迟到响应，避免与新请求错配。
	select {
	case <-h.signed:
	default:
	}
	h.Notify(Event{Op: "sign", Digest: digest})
	select {
	case <-h.done:
	case <-time.After(6 * time.Second):
	case answer := <-h.signed:
		if string(answer.Digest) == string(digest) && len(answer.Signature) == 64 {
			return answer.Signature, nil
		}
	}
	return nil, errors.New("设备签名失败")
}
func (h *Pipe) Run() error { return h.run(New(h)) }
func (h *Pipe) run(a *Client) error {
	ctx, stop := context.WithCancel(context.Background())
	defer stop()
	h.initChannels()
	defer close(h.done)
	go a.Run(ctx)
	for {
		var n uint32
		if e := binary.Read(h.In, binary.BigEndian, &n); e != nil {
			return e
		}
		if n < 2 || n > 1<<20 {
			return errors.New("内部消息长度错误")
		}
		b := make([]byte, n)
		if _, e := io.ReadFull(h.In, b); e != nil {
			return e
		}
		if b[0] == 0 {
			var m Command
			if e := json.Unmarshal(b[1:], &m); e != nil {
				return e
			}
			if m.Op == "signed" {
				select {
				case h.signed <- m:
				default:
					return errors.New("无效签名响应")
				}
				continue
			}
			if !a.Submit(m) {
				return errors.New("内部命令拥塞")
			}
		} else if b[0] <= p.Media && n > 17 && n <= 16384+17 {
			a.Write(hex.EncodeToString(b[1:17]), b[0], b[17:])
		} else {
			return errors.New("内部通道无效")
		}
	}
}
