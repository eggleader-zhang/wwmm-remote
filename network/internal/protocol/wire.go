// Package protocol 定义客户端和自建服务共用的固定字段，版本独立于局域网协议。
package protocol

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"time"
)

const Domain = "WWMM/wan/1/"
const MaxSignal = 96 << 10
const (
	Control byte = iota + 1
	Data
	Media
)

// 设备访问模式常量：直连、固定密码与一次性密码。
const (
	AccessDirect          = "direct"
	AccessFixedPassword   = "fixed_password"
	AccessOneTimePassword = "one_time_password"
)

// 只签名确定顺序的结构。服务器附加的短期票据不参与两台设备之间的身份协商。
type Message struct {
	Op        string
	Hub       string
	From      string
	To        string
	Key       []byte
	Peer      []byte
	SID       string
	Kind      string
	Platform  int
	Body      string
	Nonce     string
	Direct    bool
	Gen       uint32
	Expires   int64
	Signature []byte
}

type Envelope struct {
	Message
	Tickets []string `json:",omitempty"`
}

func Random(n int) string {
	b := make([]byte, n)
	rand.Read(b)
	return hex.EncodeToString(b)
}
func Hash(b []byte) []byte { d := sha256.Sum256(b); return d[:] }
func (m Message) Digest() []byte {
	m.Signature = nil
	b, _ := json.Marshal(m)
	return Hash(b)
}
func (m Message) Hash() string { return hex.EncodeToString(m.Digest()) }
// ValidWindow 校验消息过期时间是否落在以 now 为基准的 60 秒有效窗口内。
func (m Message) ValidWindow(now int64) bool {
	return m.Expires >= now && m.Expires <= now+60
}
// ValidSignature 校验消息所属 Hub 与 ed25519 签名是否合法。
func (m Message) ValidSignature(hub string) bool {
	return m.Hub == hub && len(m.Key) == ed25519.PublicKeySize &&
		ed25519.Verify(m.Key, append([]byte(Domain), m.Digest()...), m.Signature)
}
// Valid 校验消息在服务端当前时间窗口内的签名与有效期。
func (m Message) Valid(hub string) bool {
	return m.ValidWindow(time.Now().Unix()) && m.ValidSignature(hub)
}
func ValidID(s string) bool {
	if len(s) != 12 {
		return false
	}
	for _, c := range s {
		if c < '0' || c > '9' {
			return false
		}
	}
	return true
}
func ValidSID(s string) bool {
	_, e := hex.DecodeString(s)
	return len(s) == 32 && e == nil
}
func ValidKind(k string) bool { return k == "pair" || k == "view" || k == "control" }

type Enroll struct {
	Proof Message
	Code  string
}
type Identity struct{ Hub, ID string }
type Bind struct {
	SID, Ticket string
	Channel     byte
}

// UserSummary 是面向账号接口与运维命令展示的用户摘要，不包含密码哈希等敏感字段。
type UserSummary struct {
	ID        string `json:"id"`
	Email     string `json:"email"`
	Nickname  string `json:"nickname"`
	Disabled  bool   `json:"disabled"`
	CreatedAt int64  `json:"created_at"`
}

// DeviceSummary 是账号设备目录与 WSS devices 广播共用的设备摘要。
// Pub 使用 Go 默认的 JSON 编码（base64），与 Message.Key 的线格式保持一致。
type DeviceSummary struct {
	ID              string `json:"id"`
	Pub             []byte `json:"pub"`
	Name            string `json:"name"`
	OS              int    `json:"os"`
	Online          bool   `json:"online"`
	Receiving       bool   `json:"receiving"`
	RequirePassword bool   `json:"require_password"`
	AccessMode      string `json:"access_mode"` // 访问模式，取值见 Access 常量。
	LastSeen        int64  `json:"last_seen"`
	Self            bool   `json:"self"`
}

// AuthResponse 是注册、登录与刷新令牌接口共用的响应结构。
// 访问令牌与刷新令牌只在响应中出现，服务端数据库仅保存其 SHA-256 摘要。
type AuthResponse struct {
	Hub            string        `json:"hub"`
	User           UserSummary   `json:"user"`
	Device         DeviceSummary `json:"device"`
	AccessToken    string        `json:"access_token"`
	AccessExpires  int64         `json:"access_expires"`
	RefreshToken   string        `json:"refresh_token"`
	RefreshExpires int64         `json:"refresh_expires"`
}

// AccountInfo 是 GET /v1/auth/me 的响应结构。
type AccountInfo struct {
	Hub    string        `json:"hub"`
	User   UserSummary   `json:"user"`
	Device DeviceSummary `json:"device"`
}
