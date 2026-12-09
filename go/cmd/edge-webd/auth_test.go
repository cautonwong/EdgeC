package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestArgon2idRoundTrip(t *testing.T) {
	hash, err := hashPasswordArgon2id("Bench-EdgeOS-2026!")
	if err != nil {
		t.Fatal(err)
	}
	if !strings.HasPrefix(hash, "$argon2id$") {
		t.Fatalf("hash is not argon2id PHC: %q", hash)
	}
	if err := verifyPassword(hash, "Bench-EdgeOS-2026!"); err != nil {
		t.Fatalf("correct password rejected: %v", err)
	}
	if err := verifyPassword(hash, "wrong"); err != errBadPassword {
		t.Fatalf("wrong password err = %v, want errBadPassword", err)
	}
	if err := verifyPassword("$argon2id$v=19$m=1,t=1,p=1$bad$bad", "x"); err != errBadPassword {
		t.Fatalf("malformed hash err = %v, want errBadPassword", err)
	}
}

func TestAuthStoreRejectsPlaintextAndBadRoles(t *testing.T) {
	dir := t.TempDir()
	plain := filepath.Join(dir, "plain.json")
	if err := os.WriteFile(plain, []byte(`{"users":[{"username":"admin","role":"admin","password_hash":"secret"}]}`), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := loadAuthStore(plain); err == nil {
		t.Fatal("plaintext password store was accepted")
	}
	badRole := filepath.Join(dir, "role.json")
	hash, _ := hashPasswordArgon2id("x")
	if err := os.WriteFile(badRole, []byte(`{"users":[{"username":"a","role":"root","password_hash":"`+hash+`"}]}`), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := loadAuthStore(badRole); err == nil {
		t.Fatal("unknown role was accepted")
	}
	pipe := filepath.Join(dir, "pipe.json")
	if err := os.WriteFile(pipe, []byte(`{"users":[{"username":"a|b","role":"viewer","password_hash":"`+hash+`"}]}`), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := loadAuthStore(pipe); err == nil {
		t.Fatal("username containing the session delimiter was accepted")
	}
	empty := filepath.Join(dir, "empty.json")
	_ = os.WriteFile(empty, []byte(`{"users":[]}`), 0o600)
	if _, err := loadAuthStore(empty); err == nil {
		t.Fatal("empty auth store was accepted")
	}
}

func TestSessionSignVerifyTamperAndRevoke(t *testing.T) {
	m, err := newSessionManager()
	if err != nil {
		t.Fatal(err)
	}
	s, token, err := m.issue("viewer", "viewer")
	if err != nil {
		t.Fatal(err)
	}
	got, err := m.verify(token)
	if err != nil {
		t.Fatalf("valid token rejected: %v", err)
	}
	if got.Username != "viewer" || got.CSRFToken != s.CSRFToken {
		t.Fatal("session payload changed")
	}
	tampered := token[:len(token)-2] + "00"
	if _, err := m.verify(tampered); err == nil {
		t.Fatal("tampered token accepted")
	}
	m.revoke(got)
	if _, err := m.verify(token); err != errSessionRevoked {
		t.Fatalf("revoked token err = %v, want errSessionRevoked", err)
	}
	expired := &session{Username: "v", Role: "viewer", Nonce: "n", CSRFToken: "c",
		Expires: time.Now().Add(-time.Minute)}
	expiredToken, _ := m.sign(expired)
	if _, err := m.verify(expiredToken); err != errSessionExpired {
		t.Fatalf("expired token err = %v, want errSessionExpired", err)
	}
}

func TestSessionCheckAndRevokeSweep(t *testing.T) {
	m, err := newSessionManager()
	if err != nil {
		t.Fatal(err)
	}
	s, _, err := m.issue("viewer", "viewer")
	if err != nil {
		t.Fatal(err)
	}
	if err := m.check(s); err != nil {
		t.Fatalf("fresh session rejected: %v", err)
	}
	m.mu.Lock()
	m.revoked["stale"] = time.Now().Add(-time.Minute).Unix()
	m.mu.Unlock()
	m.revoke(s)
	if err := m.check(s); err != errSessionRevoked {
		t.Fatalf("revoked session err = %v, want errSessionRevoked", err)
	}
	m.mu.Lock()
	_, stale := m.revoked["stale"]
	m.mu.Unlock()
	if stale {
		t.Fatal("revoke did not sweep the expired entry")
	}
}
