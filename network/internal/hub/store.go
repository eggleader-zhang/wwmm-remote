package hub

import (
	"bytes"
	"crypto/rand"
	"database/sql"
	"errors"
	"fmt"
	"math/big"
	"time"

	"github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
	_ "modernc.org/sqlite"
)

var errDenied = errors.New("接入被拒绝")

type Store struct {
	db *sql.DB
	ID string
}

func Open(file string) (*Store, error) {
	db, err := sql.Open("sqlite", file)
	if err != nil {
		return nil, err
	}
	db.SetMaxOpenConns(1)
	_, err = db.Exec(`PRAGMA busy_timeout=5000;
 CREATE TABLE IF NOT EXISTS instance(k INTEGER PRIMARY KEY, id TEXT UNIQUE NOT NULL);
 CREATE TABLE IF NOT EXISTS codes(digest BLOB PRIMARY KEY, expires INTEGER NOT NULL, used BLOB);
 CREATE TABLE IF NOT EXISTS devices(id TEXT PRIMARY KEY, pub BLOB NOT NULL UNIQUE, disabled INTEGER NOT NULL DEFAULT 0);
 `)
	if err == nil {
		_, err = db.Exec("INSERT OR IGNORE INTO instance VALUES(1,?)", protocol.Random(16))
	}
	s := &Store{db: db}
	if err == nil {
		err = db.QueryRow("SELECT id FROM instance WHERE k=1").Scan(&s.ID)
	}
	if err != nil {
		db.Close()
		return nil, err
	}
	return s, nil
}
func (s *Store) Close() error { return s.db.Close() }
func (s *Store) Issue(ttl time.Duration) (string, error) {
	code := protocol.Random(16)
	_, err := s.db.Exec("INSERT INTO codes VALUES(?,?,NULL)", protocol.Hash([]byte(code)), time.Now().Add(ttl).Unix())
	return code, err
}
func (s *Store) Revoke(code string) error {
	_, e := s.db.Exec("DELETE FROM codes WHERE digest=?", protocol.Hash([]byte(code)))
	return e
}
func (s *Store) Disable(id string) error {
	res, e := s.db.Exec("UPDATE devices SET disabled=1 WHERE id=?", id)
	if e != nil {
		return e
	}
	if n, _ := res.RowsAffected(); n != 1 {
		return errDenied
	}
	return nil
}
func (s *Store) Devices() ([]string, error) {
	r, err := s.db.Query("SELECT id,disabled FROM devices ORDER BY id")
	if err != nil {
		return nil, err
	}
	defer r.Close()
	var result []string
	for r.Next() {
		var id string
		var off bool
		if err := r.Scan(&id, &off); err != nil {
			return nil, err
		}
		if off {
			id += " (已封禁)"
		}
		result = append(result, id)
	}
	return result, r.Err()
}
func (s *Store) allowed(id string, key []byte) bool {
	var found int
	return s.db.QueryRow("SELECT 1 FROM devices WHERE id=? AND pub=? AND disabled=0", id, key).Scan(&found) == nil
}
func (s *Store) register(code string, key []byte) (string, error) {
	if len(code) != 32 || len(key) != 32 {
		return "", errDenied
	}
	tx, err := s.db.Begin()
	if err != nil {
		return "", err
	}
	defer tx.Rollback()
	// 首次写入取得事务锁，同一设备在响应丢失后可取回相同的 ID。
	d := protocol.Hash([]byte(code))
	now := time.Now().Unix()
	_, err = tx.Exec("UPDATE codes SET used=? WHERE digest=? AND used IS NULL AND expires>?", key, d, now)
	if err != nil {
		return "", err
	}
	var prior []byte
	if tx.QueryRow("SELECT used FROM codes WHERE digest=? AND expires>?", d, now).Scan(&prior) != nil || !bytes.Equal(prior, key) {
		return "", errDenied
	}
	var id string
	var disabled bool
	for i := 0; i < 10; i++ {
		err = tx.QueryRow("SELECT id,disabled FROM devices WHERE pub=?", key).Scan(&id, &disabled)
		if err == nil {
			if disabled {
				return "", errDenied
			}
			return id, tx.Commit()
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return "", err
		}
		n, err := rand.Int(rand.Reader, big.NewInt(1000000000000))
		if err != nil {
			return "", err
		}
		if _, err = tx.Exec("INSERT OR IGNORE INTO devices(id,pub) VALUES(?,?)", fmt.Sprintf("%012d", n.Int64()), key); err != nil {
			return "", err
		}
	}
	return "", errDenied
}
