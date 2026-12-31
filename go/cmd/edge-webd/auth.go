package main

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"

	"golang.org/x/crypto/argon2"
	"golang.org/x/crypto/bcrypt"
)

var (
	errUnknownUser       = errors.New("unknown user")
	errBadPassword       = errors.New("bad password")
	errBadSession        = errors.New("bad session")
	errSessionRevoked    = errors.New("session revoked")
	errSessionExpired    = errors.New("session expired")
	errPlaintextPassword = errors.New("plaintext password in auth store")
)

type userRecord struct {
	Username     string `json:"username"`
	Role         string `json:"role"`
	DisplayName  string `json:"display_name,omitempty"`
	PasswordHash string `json:"password_hash"`
}

type authStore struct {
	Users []userRecord `json:"users"`
}

func loadAuthStore(path string) (*authStore, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var store authStore
	if err := json.Unmarshal(raw, &store); err != nil {
		return nil, err
	}
	if len(store.Users) == 0 {
		return nil, errors.New("auth store has no users")
	}
	seen := make(map[string]bool)
	for i := range store.Users {
		u := &store.Users[i]
		if !validUsername(u.Username) || !validRole(u.Role) {
			return nil, fmt.Errorf("user %d has invalid username or role", i)
		}
		if seen[u.Username] {
			return nil, fmt.Errorf("duplicate user %q", u.Username)
		}
		seen[u.Username] = true
		if !isArgon2idHash(u.PasswordHash) && !isBcryptHash(u.PasswordHash) {
			return nil, fmt.Errorf("%w for %q", errPlaintextPassword, u.Username)
		}
	}
	return &store, nil
}

func validUsername(name string) bool {
	if len(name) == 0 || len(name) > 64 {
		return false
	}
	for _, c := range name {
		if (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
			c == '.' || c == '_' || c == '-' {
			continue
		}
		return false
	}
	return true
}

func validRole(role string) bool {
	return role == "viewer" || role == "operator" || role == "engineer" || role == "admin"
}

func (s *authStore) user(username string) (userRecord, bool) {
	for _, u := range s.Users {
		if u.Username == username {
			return u, true
		}
	}
	return userRecord{}, false
}

func isArgon2idHash(hash string) bool {
	return strings.HasPrefix(hash, "$argon2id$")
}

func isBcryptHash(hash string) bool {
	return strings.HasPrefix(hash, "$2a$") || strings.HasPrefix(hash, "$2b$") ||
		strings.HasPrefix(hash, "$2y$")
}

func verifyPassword(hash, password string) error {
	if isBcryptHash(hash) {
		if bcrypt.CompareHashAndPassword([]byte(hash), []byte(password)) != nil {
			return errBadPassword
		}
		return nil
	}
	parts := strings.Split(hash, "$")
	// "", "argon2id", "v=19", "m=...,t=...,p=...", salt, hash
	if len(parts) != 6 || parts[1] != "argon2id" {
		return errBadPassword
	}
	var version int
	if _, err := fmt.Sscanf(parts[2], "v=%d", &version); err != nil || version != argon2.Version {
		return errBadPassword
	}
	var memory, iterations uint32
	var parallelism uint8
	if _, err := fmt.Sscanf(parts[3], "m=%d,t=%d,p=%d", &memory, &iterations, &parallelism); err != nil {
		return errBadPassword
	}
	if memory == 0 || memory > 1<<20 || iterations == 0 || iterations > 16 || parallelism == 0 ||
		parallelism > 32 {
		return errBadPassword
	}
	salt, err := base64.RawStdEncoding.DecodeString(parts[4])
	if err != nil {
		return errBadPassword
	}
	want, err := base64.RawStdEncoding.DecodeString(parts[5])
	if err != nil {
		return errBadPassword
	}
	got := argon2.IDKey([]byte(password), salt, iterations, memory, parallelism, uint32(len(want)))
	if subtle.ConstantTimeCompare(got, want) != 1 {
		return errBadPassword
	}
	return nil
}

func hashPasswordArgon2id(password string) (string, error) {
	salt := make([]byte, 16)
	if _, err := rand.Read(salt); err != nil {
		return "", err
	}
	const memory, iterations uint32 = 64 * 1024, 3
	hash := argon2.IDKey([]byte(password), salt, iterations, memory, 2, 32)
	return fmt.Sprintf("$argon2id$v=%d$m=%d,t=%d,p=2$%s$%s", argon2.Version, memory, iterations,
		base64.RawStdEncoding.EncodeToString(salt),
		base64.RawStdEncoding.EncodeToString(hash)), nil
}

type session struct {
	Username  string
	Role      string
	CSRFToken string
	Nonce     string
	Expires   time.Time
}

type sessionManager struct {
	secret    []byte
	ttl       time.Duration
	mu        sync.Mutex
	revoked   map[string]int64
	lastSweep int64
}

func newSessionManager() (*sessionManager, error) {
	secret := make([]byte, 32)
	if _, err := rand.Read(secret); err != nil {
		return nil, err
	}
	return &sessionManager{secret: secret, ttl: 8 * time.Hour, revoked: make(map[string]int64)}, nil
}

func (m *sessionManager) issue(username, role string) (*session, string, error) {
	nonceBytes := make([]byte, 16)
	if _, err := rand.Read(nonceBytes); err != nil {
		return nil, "", err
	}
	csrfBytes := make([]byte, 32)
	if _, err := rand.Read(csrfBytes); err != nil {
		return nil, "", err
	}
	s := &session{
		Username:  username,
		Role:      role,
		CSRFToken: hex.EncodeToString(csrfBytes),
		Nonce:     hex.EncodeToString(nonceBytes),
		Expires:   time.Now().Add(m.ttl),
	}
	token, err := m.sign(s)
	return s, token, err
}

func (m *sessionManager) sign(s *session) (string, error) {
	payload := strings.Join([]string{
		s.Username, s.Role, strconv.FormatInt(s.Expires.Unix(), 10), s.Nonce, s.CSRFToken,
	}, "|")
	mac := hmac.New(sha256.New, m.secret)
	_, _ = mac.Write([]byte(payload))
	sig := mac.Sum(nil)
	return base64.RawURLEncoding.EncodeToString([]byte(payload)) + "." + hex.EncodeToString(sig), nil
}

func (m *sessionManager) verify(token string) (*session, error) {
	if token == "" {
		return nil, errBadSession
	}
	parts := strings.Split(token, ".")
	if len(parts) != 2 {
		return nil, errBadSession
	}
	payload, err := base64.RawURLEncoding.DecodeString(parts[0])
	if err != nil {
		return nil, errBadSession
	}
	sig, err := hex.DecodeString(parts[1])
	if err != nil {
		return nil, errBadSession
	}
	mac := hmac.New(sha256.New, m.secret)
	_, _ = mac.Write(payload)
	want := mac.Sum(nil)
	if subtle.ConstantTimeCompare(sig, want) != 1 {
		return nil, errBadSession
	}
	fields := strings.Split(string(payload), "|")
	if len(fields) != 5 {
		return nil, errBadSession
	}
	expiry, err := strconv.ParseInt(fields[2], 10, 64)
	if err != nil {
		return nil, errBadSession
	}
	s := &session{
		Username:  fields[0],
		Role:      fields[1],
		Nonce:     fields[3],
		CSRFToken: fields[4],
		Expires:   time.Unix(expiry, 0),
	}
	if time.Now().After(s.Expires) {
		return nil, errSessionExpired
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, revoked := m.revoked[s.Nonce]; revoked {
		return nil, errSessionRevoked
	}
	now := time.Now().Unix()
	if now-m.lastSweep > 60 {
		m.sweepLocked()
	}
	return s, nil
}

func (m *sessionManager) revoke(s *session) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.revoked[s.Nonce] = s.Expires.Unix()
	m.sweepLocked()
}

func (m *sessionManager) sweepLocked() {
	now := time.Now().Unix()
	for nonce, until := range m.revoked {
		if until < now {
			delete(m.revoked, nonce)
		}
	}
	m.lastSweep = now
}

// check re-validates an already-verified session without re-parsing its token.
// WebSocket streams call it on every tick so expiry and revocation end them.
func (m *sessionManager) check(s *session) error {
	if s == nil || time.Now().After(s.Expires) {
		return errSessionExpired
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, revoked := m.revoked[s.Nonce]; revoked {
		return errSessionRevoked
	}
	return nil
}
