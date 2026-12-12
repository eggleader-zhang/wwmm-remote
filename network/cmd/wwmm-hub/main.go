// wwmm-hub 的管理操作仅能通过本机命令行访问，不开设网络管理端点。
package main

import (
	"context"
	"crypto/tls"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"

	"github.com/eggleader-zhang/wwmm-remote/network/internal/hub"
)

func main() {
	db := flag.String("db", "wwmm.db", "SQLite 文件")
	addr := flag.String("listen", ":443", "HTTPS 监听地址")
	stun := flag.String("stun", "", "可选的 STUN UDP 地址，例如 :3478")
	cert := flag.String("cert", "", "证书链")
	key := flag.String("key", "", "服务端私钥")
	sessions := flag.Int("sessions", 64, "最大并发协商及中继数")
	bps := flag.Int("rate", 16<<20, "每个中继会话的每秒字节上限")
	total := flag.Int64("quota", 32<<30, "每个中继会话的总字节上限")
	flag.Parse()
	store, err := hub.Open(*db)
	if err != nil {
		log.Fatal(err)
	}
	defer store.Close()
	switch flag.Arg(0) {
	case "issue":
		code, e := store.Issue(10 * time.Minute)
		if e != nil {
			log.Fatal(e)
		}
		fmt.Println(code)
	case "list":
		devices, e := store.Devices()
		if e != nil {
			log.Fatal(e)
		}
		for _, d := range devices {
			fmt.Println(d)
		}
	case "disable":
		if e := store.Disable(flag.Arg(1)); e != nil {
			log.Fatal(e)
		}
	case "revoke":
		var code string
		if _, e := fmt.Fscan(os.Stdin, &code); e != nil {
			log.Fatal("请从标准输入读取接入码")
		}
		if e := store.Revoke(code); e != nil {
			log.Fatal(e)
		}
	case "serve":
		h := hub.New(store, hub.Config{MaxSessions: *sessions, BytesPerSecond: *bps, MaxBytes: *total})
		ctx, end := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
		defer end()
		if *stun != "" {
			addr, e := net.ResolveUDPAddr("udp", *stun)
			if e != nil {
				log.Fatal(e)
			}
			socket, e := net.ListenUDP("udp", addr)
			if e != nil {
				log.Fatal(e)
			}
			defer socket.Close()
			go func() {
				if hub.ServeSTUN(socket) != nil && ctx.Err() == nil {
					log.Print("STUN 已停止，客户端仍可使用中继")
				}
			}()
		}
		go h.Run(ctx)
		server := &http.Server{Addr: *addr, Handler: h, ReadHeaderTimeout: 5 * time.Second, ReadTimeout: 10 * time.Second, IdleTimeout: 65 * time.Second, MaxHeaderBytes: 8192, TLSConfig: &tls.Config{MinVersion: tls.VersionTLS13}}
		go func() { <-ctx.Done(); server.Close() }()
		if e := server.ListenAndServeTLS(*cert, *key); e != nil && e != http.ErrServerClosed {
			log.Fatal(e)
		}
	default:
		fmt.Fprintln(os.Stderr, "用法：wwmm-hub [参数] serve | issue | revoke | list | disable 设备ID")
		os.Exit(2)
	}
}
