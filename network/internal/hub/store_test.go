package hub

import (
	"bytes"
	"path/filepath"
	"testing"
	"time"
)

func TestRegistration(t *testing.T) {
	path := filepath.Join(t.TempDir(), "state.db")
	db, e := Open(path)
	if e != nil {
		t.Fatal(e)
	}
	code, _ := db.Issue(time.Minute)
	old, _ := db.Issue(-time.Second)
	revoked, _ := db.Issue(time.Minute)
	db.Revoke(revoked)
	k := bytes.Repeat([]byte{1}, 32)
	for _, bad := range []string{old, revoked, ""} {
		if _, e = db.register(bad, k); e == nil {
			t.Fatal("接受了无效接入码")
		}
	}
	id, e := db.register(code, k)
	if e != nil {
		t.Fatal(e)
	}
	if _, e = db.register(code, bytes.Repeat([]byte{2}, 32)); e == nil {
		t.Fatal("不能给另一台设备复用接入码")
	}
	serverID := db.ID
	db.Close()
	db, e = Open(path)
	if e != nil {
		t.Fatal(e)
	}
	defer db.Close()
	retry, e := db.register(code, k)
	if e != nil || retry != id || db.ID != serverID || !db.allowed(id, k) {
		t.Fatal("登记结果未持久化")
	}
	if db.Disable(id) != nil || db.allowed(id, k) {
		t.Fatal("封禁未生效")
	}
}
