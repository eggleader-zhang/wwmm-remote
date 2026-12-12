package agent

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/eggleader-zhang/wwmm-remote/network/internal/hub"
)

// 仅编入测试二进制。Qt 集成用例的两个进程复用真实的标准流协议和信令流程。
func TestMain(m *testing.M) {
	if !strings.HasPrefix(filepath.Base(os.Args[0]), "wwmm-network-test") {
		os.Exit(m.Run())
	}
	if len(os.Args) == 2 && os.Args[1] == "--hub" {
		db, e := hub.Open(":memory:")
		if e != nil {
			panic(e)
		}
		defer db.Close()
		s := hub.New(db, hub.Config{})
		ctx, end := context.WithCancel(context.Background())
		go s.Run(ctx)
		server := httptest.NewTLSServer(s)
		defer server.Close()
		defer end()
		a, _ := db.Issue(time.Minute)
		b, _ := db.Issue(time.Minute)
		json.NewEncoder(os.Stdout).Encode(map[string]string{"url": server.URL, "a": a, "b": b, "root": base64.StdEncoding.EncodeToString(server.Certificate().Raw)})
		io.Copy(io.Discard, os.Stdin)
		return
	}
	h := &Pipe{In: os.Stdin, Out: os.Stdout}
	a := New(h)
	cert, e := base64.StdEncoding.DecodeString(os.Getenv("WWMM_TEST_CA"))
	if e != nil {
		panic(e)
	}
	root, e := x509.ParseCertificate(cert)
	if e != nil {
		panic(e)
	}
	pool := x509.NewCertPool()
	pool.AddCert(root)
	a.http.Transport = &http.Transport{TLSClientConfig: &tls.Config{RootCAs: pool, MinVersion: tls.VersionTLS13}}
	a.allowLocal = true
	a.localFilter = func(ip net.IP) bool { return ip.IsLoopback() }
	h.run(a)
}
