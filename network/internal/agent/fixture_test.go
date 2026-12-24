package agent

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"io"
	"net"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// 仅编入测试二进制。Qt 集成用例的两个进程复用真实的标准流协议和信令流程。
func TestMain(m *testing.M) {
	if !strings.HasPrefix(filepath.Base(os.Args[0]), "wwmm-network-test") {
		os.Exit(m.Run())
	}
	if len(os.Args) == 2 && os.Args[1] == "--hub" {
		s := newMockHub()
		ctx, end := context.WithCancel(context.Background())
		go s.Run(ctx)
		server := httptest.NewTLSServer(s)
		defer server.Close()
		defer end()
		a, _ := s.Issue(time.Minute)
		b, _ := s.Issue(time.Minute)
		json.NewEncoder(os.Stdout).Encode(map[string]string{"url": server.URL, "a": a, "b": b, "root": base64.StdEncoding.EncodeToString(server.Certificate().Raw)})
		io.Copy(io.Discard, os.Stdin)
		return
	}
	if len(os.Args) == 2 && os.Args[1] == "--account-hub" {
		s := newMockHub()
		ctx, end := context.WithCancel(context.Background())
		go s.Run(ctx)
		cfg, root, err := newMockTLSConfig()
		if err != nil {
			panic(err)
		}
		server := httptest.NewUnstartedServer(s)
		server.TLS = cfg
		server.StartTLS()
		defer server.Close()
		defer end()
		json.NewEncoder(os.Stdout).Encode(map[string]string{"url": server.URL, "root": root})
		io.Copy(io.Discard, os.Stdin)
		return
	}
	h := &Pipe{In: os.Stdin, Out: os.Stdout}
	a := New(h)
	// 仅测试夹具通过环境变量注入测试端点与测试根证书，生产二进制不读取这些变量。
	if endpoint := os.Getenv("WWMM_TEST_ENDPOINT"); endpoint != "" {
		a.testEndpoint = endpoint
	}
	caB64 := os.Getenv("WWMM_TEST_CA_B64")
	if caB64 == "" {
		// 兼容既有 Qt 集成测试设置的 WWMM_TEST_CA（DER base64）。
		caB64 = os.Getenv("WWMM_TEST_CA")
	}
	if caB64 != "" {
		a.testCAB64 = caB64
	}
	a.allowLocal = true
	a.localFilter = func(ip net.IP) bool { return ip.IsLoopback() }
	h.run(a)
}
