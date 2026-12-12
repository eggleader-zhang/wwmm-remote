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
func (m Message) Valid(hub string) bool {
	now := time.Now().Unix()
	return m.Hub == hub && m.Expires >= now && m.Expires <= now+60 && len(m.Key) == ed25519.PublicKeySize &&
		ed25519.Verify(m.Key, append([]byte(Domain), m.Digest()...), m.Signature)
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
