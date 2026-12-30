package agent

import (
	"bytes"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"net/url"
	"strings"
	"time"
	"unicode"

	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

// 以下两个变量在发行构建中由 -ldflags -X 注入，源码保持为空，绝不硬编码真实地址或证书。
var builtInEndpoint string
var builtInCAB64 string

// 时钟偏差检测阈值与统一错误文案，供账号绑定与 WSS 建连共用。
const maxClockSkewSeconds = 25
const clockSkewMessage = "设备系统时间与服务器偏差过大，请同步本机系统时间后重试"

// errClockSkew 表示本机系统时间与服务器偏差过大。
var errClockSkew = errors.New("clock_skew")

// effectiveEndpoint 解析实际使用的云端端点；显式传入的端点优先，其次才回退内置端点。
func effectiveEndpoint(override string) string {
	if override = strings.TrimSpace(override); override != "" {
		return override
	}
	return strings.TrimSpace(builtInEndpoint)
}

// effectiveEndpoint 允许测试通过 Client.testEndpoint 注入端点，生产命令无法设置该字段。
func (a *Client) effectiveEndpoint(override string) string {
	if override = strings.TrimSpace(override); override != "" {
		return override
	}
	if a != nil {
		if test := strings.TrimSpace(a.testEndpoint); test != "" {
			return test
		}
	}
	return effectiveEndpoint("")
}

// buildTLSConfig 构造统一的最小 TLS 1.3 配置。只要提供专属根证书，就只信任该证书池，
// 绝不合并系统根证书，从而实现纯 IP + 端口的自签根 CA 固定信任。
func buildTLSConfig(extraCAB64 string) (*tls.Config, error) {
	cfg := &tls.Config{MinVersion: tls.VersionTLS13}
	var inputs []string
	if strings.TrimSpace(extraCAB64) != "" {
		inputs = append(inputs, extraCAB64)
	}
	if strings.TrimSpace(builtInCAB64) != "" {
		inputs = append(inputs, builtInCAB64)
	}
	if len(inputs) == 0 {
		// 没有专属根证书时使用系统默认根证书池。
		return cfg, nil
	}
	pool := x509.NewCertPool()
	for _, input := range inputs {
		raw, err := decodeCABase64(input)
		if err != nil {
			return nil, err
		}
		if pool.AppendCertsFromPEM(raw) {
			continue
		}
		cert, err := x509.ParseCertificate(raw)
		if err != nil {
			return nil, errors.New("根证书解析失败")
		}
		pool.AddCert(cert)
	}
	cfg.RootCAs = pool
	return cfg, nil
}

// buildTLSConfig 为 Client 提供与包级函数同名的便捷封装。
func (a *Client) buildTLSConfig(extraCAB64 string) (*tls.Config, error) {
	return buildTLSConfig(extraCAB64)
}

// decodeCABase64 解码 PEM 或 DER 的 base64 内容，并容错处理换行与空白字符。
func decodeCABase64(input string) ([]byte, error) {
	cleaned := strings.Map(func(r rune) rune {
		if unicode.IsSpace(r) {
			return -1
		}
		return r
	}, input)
	if cleaned == "" {
		return nil, errors.New("根证书为空")
	}
	raw, err := base64.StdEncoding.DecodeString(cleaned)
	if err != nil {
		raw, err = base64.RawStdEncoding.DecodeString(cleaned)
	}
	if err != nil {
		return nil, errors.New("根证书编码无效")
	}
	return raw, nil
}

// httpClient 返回当前可用的 HTTP 客户端。旧测试会直接替换 a.http.Transport，
// 此时保持其自定义根证书不变；否则按 testCAB64 或内置 CA 统一构造 TLS 1.3 传输层。
func (a *Client) httpClient() (*http.Client, error) {
	a.tlsMu.Lock()
	defer a.tlsMu.Unlock()
	if a.http == nil {
		return nil, errors.New("HTTP 客户端未初始化")
	}
	if a.http.Transport != a.baseTransport {
		return a.http, nil
	}
	extra := a.testCAB64
	if strings.TrimSpace(extra) == "" {
		if a.tlsErr != nil {
			return nil, a.tlsErr
		}
		return a.http, nil
	}
	if a.tlsClient != nil && a.tlsApplied == extra && a.tlsErr == nil {
		return a.tlsClient, nil
	}
	cfg, err := buildTLSConfig(extra)
	if err != nil {
		a.tlsErr = err
		a.tlsClient = nil
		a.tlsApplied = extra
		return nil, err
	}
	transport := &http.Transport{
		TLSClientConfig:       cfg,
		TLSHandshakeTimeout:   6 * time.Second,
		ResponseHeaderTimeout: 6 * time.Second,
		IdleConnTimeout:       30 * time.Second,
	}
	a.tlsClient = &http.Client{
		Transport: transport,
		CheckRedirect: func(*http.Request, []*http.Request) error {
			return http.ErrUseLastResponse
		},
	}
	a.tlsApplied = extra
	a.tlsErr = nil
	return a.tlsClient, nil
}

// cloudErrorBody 是账号服务统一的错误响应结构。
type cloudErrorBody struct {
	Code  string `json:"code"`
	Error string `json:"error"`
}

// cloudSendCodeRequest 是发送邮箱验证码请求体。
type cloudSendCodeRequest struct {
	Email   string `json:"email"`
	Purpose string `json:"purpose"`
}

// cloudDeviceRequest 是注册和登录时携带的设备绑定信息。
type cloudDeviceRequest struct {
	Name  string    `json:"name"`
	OS    int       `json:"os"`
	Proof p.Message `json:"proof"`
}

type cloudRegisterRequest struct {
	Email    string             `json:"email"`
	Password string             `json:"password"`
	Code     string             `json:"code"`
	Nickname string             `json:"nickname"`
	Device   cloudDeviceRequest `json:"device"`
}

type cloudLoginRequest struct {
	Email    string             `json:"email"`
	Password string             `json:"password"`
	Device   cloudDeviceRequest `json:"device"`
}

type cloudResetPasswordRequest struct {
	Email       string `json:"email"`
	Code        string `json:"code"`
	NewPassword string `json:"new_password"`
}

type cloudRefreshRequest struct {
	RefreshToken string `json:"refresh_token"`
}

// cloudDeleteAccountRequest 是永久注销账号请求体。
type cloudDeleteAccountRequest struct {
	Password string `json:"password"`
}

type cloudPatchDeviceRequest struct {
	Name       *string `json:"name,omitempty"`
	Receiving  *bool   `json:"receiving,omitempty"`
	AccessMode *string `json:"access_mode,omitempty"`
}

// cloudSafeText 检查服务端返回的错误文案，确保不泄露内置端点、IP、域名或 URL。
func cloudSafeText(text, endpoint, fallback string) string {
	text = strings.TrimSpace(text)
	if text == "" {
		return fallback
	}
	forbidden := []string{endpoint}
	if endpoint != "" {
		forbidden = append(forbidden, endpoint)
		if u, err := url.Parse(endpoint); err == nil {
			forbidden = append(forbidden, u.String(), u.Host, u.Hostname(), u.Scheme+"://")
		}
	}
	for _, token := range forbidden {
		if token != "" && strings.Contains(text, token) {
			return fallback
		}
	}
	if strings.Contains(text, "://") {
		return fallback
	}
	return text
}

// cloudDo 发起一次账号 REST 请求，统一处理未配置、网络/TLS 与后端错误脱敏。
func (a *Client) cloudDo(ctx context.Context, method, path, token string, body any) (json.RawMessage, string, string) {
	endpoint := a.effectiveEndpoint("")
	if endpoint == "" {
		return nil, "not_configured", "未配置账号服务"
	}
	base := strings.TrimRight(endpoint, "/")
	var reader io.Reader
	if body != nil {
		raw, err := json.Marshal(body)
		if err != nil {
			return nil, "invalid_request", "请求参数错误"
		}
		reader = bytes.NewReader(raw)
	}
	req, err := http.NewRequestWithContext(ctx, method, base+path, reader)
	if err != nil {
		return nil, "network_error", "无法连接账号服务，请检查网络"
	}
	req.Header.Set("Content-Type", "application/json")
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}
	client, err := a.httpClient()
	if err != nil {
		return nil, "network_error", "无法连接账号服务，请检查网络"
	}
	resp, err := client.Do(req)
	if err != nil {
		return nil, "network_error", "无法连接账号服务，请检查网络"
	}
	defer resp.Body.Close()
	raw, err := io.ReadAll(io.LimitReader(resp.Body, 4<<20))
	if err != nil {
		return nil, "network_error", "无法连接账号服务，请检查网络"
	}
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		var apiErr cloudErrorBody
		if json.Unmarshal(raw, &apiErr) == nil && (apiErr.Code != "" || apiErr.Error != "") {
			code := strings.TrimSpace(apiErr.Code)
			if code == "" {
				code = "server_error"
			}
			code = cloudSafeText(code, endpoint, "server_error")
			msg := cloudSafeText(apiErr.Error, endpoint, "账号服务请求失败")
			return nil, code, msg
		}
		return nil, "server_error", "账号服务请求失败"
	}
	if len(bytes.TrimSpace(raw)) == 0 {
		return nil, "", ""
	}
	if !json.Valid(raw) {
		return nil, "server_error", "账号服务响应异常"
	}
	return json.RawMessage(raw), "", ""
}

// bindProof 获取一次性 challenge 并构造、签名设备绑定证明。
func (a *Client) bindProof(ctx context.Context, email string, m Command) (p.Message, string, string) {
	data, code, msg := a.cloudDo(ctx, http.MethodGet, "/v1/auth/challenge", "", nil)
	if code != "" {
		return p.Message{}, code, msg
	}
	var ch struct {
		Op      string `json:"op"`
		Hub     string `json:"hub"`
		Nonce   string `json:"nonce"`
		Expires int64  `json:"expires"`
	}
	if err := json.Unmarshal(data, &ch); err != nil || ch.Op != "challenge" || len(ch.Nonce) != 48 || !p.ValidSID(ch.Hub) {
		return p.Message{}, "server_error", "账号服务响应异常"
	}
	if len(m.Key) != 32 {
		return p.Message{}, "sign_error", "设备签名失败"
	}
	localExpires := a.nowTime().Add(30 * time.Second).Unix()
	// 服务器下发有效 challenge 过期时间时，先校验本机时间偏差，避免签名完成后才被判定无效。
	if ch.Expires > 0 {
		if diff := localExpires - ch.Expires; diff < -maxClockSkewSeconds || diff > maxClockSkewSeconds {
			return p.Message{}, "clock_skew", clockSkewMessage
		}
	}
	proof := p.Message{
		Op:       "bind",
		Hub:      ch.Hub,
		Key:      append([]byte(nil), m.Key...),
		Peer:     p.Hash([]byte(email)),
		Platform: m.Platform,
		Nonce:    ch.Nonce,
		Expires:  localExpires,
	}
	sig, err := a.io.Sign(proof.Digest())
	if err != nil || len(sig) != 64 {
		return p.Message{}, "sign_error", "设备签名失败"
	}
	proof.Signature = sig
	return proof, "", ""
}

// runAccount 执行单个账号命令，返回成功数据或已脱敏的错误码与文案。
func (a *Client) runAccount(m Command) (json.RawMessage, string, string) {
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()
	email := strings.ToLower(strings.TrimSpace(m.Email))
	switch m.Op {
	case "account.sendCode":
		return a.cloudDo(ctx, http.MethodPost, "/v1/auth/send-code", "", cloudSendCodeRequest{Email: email, Purpose: m.Purpose})
	case "account.register":
		proof, code, msg := a.bindProof(ctx, email, m)
		if code != "" {
			return nil, code, msg
		}
		body := cloudRegisterRequest{
			Email:    email,
			Password: m.Password,
			Code:     m.Code,
			Nickname: m.Nickname,
			Device:   cloudDeviceRequest{Name: m.Name, OS: m.Platform, Proof: proof},
		}
		return a.cloudDo(ctx, http.MethodPost, "/v1/auth/register", "", body)
	case "account.login":
		proof, code, msg := a.bindProof(ctx, email, m)
		if code != "" {
			return nil, code, msg
		}
		body := cloudLoginRequest{
			Email:    email,
			Password: m.Password,
			Device:   cloudDeviceRequest{Name: m.Name, OS: m.Platform, Proof: proof},
		}
		return a.cloudDo(ctx, http.MethodPost, "/v1/auth/login", "", body)
	case "account.resetPassword":
		body := cloudResetPasswordRequest{Email: email, Code: m.Code, NewPassword: m.NewPassword}
		return a.cloudDo(ctx, http.MethodPost, "/v1/auth/reset-password", "", body)
	case "account.refresh":
		body := cloudRefreshRequest{RefreshToken: m.RefreshToken}
		return a.cloudDo(ctx, http.MethodPost, "/v1/auth/refresh", "", body)
	case "account.logout":
		return a.cloudDo(ctx, http.MethodPost, "/v1/auth/logout", m.AccessToken, nil)
	case "account.deleteAccount":
		return a.cloudDo(ctx, http.MethodDelete, "/v1/auth/account", m.AccessToken, cloudDeleteAccountRequest{Password: m.Password})
	case "account.me":
		return a.cloudDo(ctx, http.MethodGet, "/v1/auth/me", m.AccessToken, nil)
	case "account.devices":
		return a.cloudDo(ctx, http.MethodGet, "/v1/devices", m.AccessToken, nil)
	case "account.patchDevice":
		body := cloudPatchDeviceRequest{}
		if m.Name != "" {
			name := m.Name
			body.Name = &name
		}
		if m.Receiving != nil {
			receiving := *m.Receiving
			body.Receiving = &receiving
		}
		if m.AccessMode != "" {
			mode := m.AccessMode
			body.AccessMode = &mode
		}
		path := "/v1/devices/" + url.PathEscape(m.DeviceID)
		return a.cloudDo(ctx, http.MethodPatch, path, m.AccessToken, body)
	case "account.deleteDevice":
		path := "/v1/devices/" + url.PathEscape(m.DeviceID)
		return a.cloudDo(ctx, http.MethodDelete, path, m.AccessToken, nil)
	}
	return nil, "invalid_request", "不支持的账号命令"
}

// startAccountCommand 在独立协程执行账号命令，避免阻塞主事件循环。
func (a *Client) startAccountCommand(m Command) {
	if len(m.Key) == 0 && len(a.config.Key) == 32 {
		m.Key = append([]byte(nil), a.config.Key...)
	}
	if m.Platform == 0 && a.config.Platform != 0 {
		m.Platform = a.config.Platform
	}
	go func() {
		data, code, msg := a.runAccount(m)
		a.io.Notify(Event{Op: "response", ReqID: m.ReqID, OK: code == "", Code: code, Message: msg, Data: data})
	}()
}
