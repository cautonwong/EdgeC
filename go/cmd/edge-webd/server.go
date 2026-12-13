package main

import (
	"context"
	"crypto/rand"
	"crypto/sha1"
	"crypto/subtle"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"time"
)

type webd struct {
	cfg      config
	store    *authStore
	sessions *sessionManager
	uds      *udsClient
	static   http.Handler

	loginGate  chan struct{}
	loginMu    sync.Mutex
	loginFails map[string][]time.Time

	wsMu     sync.Mutex
	wsActive int

	dummyHashOnce sync.Once
	dummyHash     string
}

const (
	loginConcurrency = 2
	loginWindow      = time.Minute
	loginAttempts    = 5
	maxWSConnections = 64
)

var handlesPattern = regexp.MustCompile(`^[0-9,]+$`)

type ctxKey int

const requestIDKey ctxKey = 1

func newWebd(cfg config, store *authStore) (*webd, error) {
	sessions, err := newSessionManager()
	if err != nil {
		return nil, err
	}
	w := &webd{cfg: cfg, store: store, sessions: sessions, uds: newUDSClient(cfg.uds),
		loginGate: make(chan struct{}, loginConcurrency), loginFails: make(map[string][]time.Time)}
	if cfg.www != "" {
		files := http.FileServer(http.Dir(cfg.www))
		w.static = http.HandlerFunc(func(rw http.ResponseWriter, r *http.Request) {
			full := filepath.Join(cfg.www, filepath.Clean("/"+r.URL.Path))
			if info, err := os.Stat(full); err == nil && info.IsDir() {
				if _, err := os.Stat(filepath.Join(full, "index.html")); err != nil {
					writeError(rw, r, http.StatusNotFound, "NOT_FOUND", "route not found")
					return
				}
			}
			files.ServeHTTP(rw, r)
		})
	}
	return w, nil
}

func requestID(r *http.Request) string {
	if id, ok := r.Context().Value(requestIDKey).(string); ok {
		return id
	}
	return ""
}

func newRequestID() string {
	buf := make([]byte, 16)
	if _, err := rand.Read(buf); err != nil {
		return fmt.Sprintf("req-%d", time.Now().UnixNano())
	}
	return hex.EncodeToString(buf)
}

func sanitizeRequestID(id string) bool {
	if id == "" || len(id) > 64 {
		return false
	}
	for _, c := range id {
		if c < 0x20 || c > 0x7e {
			return false
		}
	}
	return true
}

func writeJSON(w http.ResponseWriter, status int, payload interface{}) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(payload)
}

func writeOK(w http.ResponseWriter, r *http.Request, data interface{}) {
	writeJSON(w, http.StatusOK, map[string]interface{}{
		"data":       data,
		"request_id": requestID(r),
	})
}

func writeError(w http.ResponseWriter, r *http.Request, status int, code, message string) {
	writeJSON(w, status, map[string]interface{}{
		"code":       code,
		"message":    message,
		"details":    nil,
		"request_id": requestID(r),
	})
}

func (w *webd) ServeHTTP(rw http.ResponseWriter, r *http.Request) {
	id := r.Header.Get("X-Request-Id")
	if !sanitizeRequestID(id) {
		id = newRequestID()
	}
	r = r.WithContext(context.WithValue(r.Context(), requestIDKey, id))
	rw.Header().Set("X-Request-Id", id)
	rw.Header().Set("X-Content-Type-Options", "nosniff")
	rw.Header().Set("Cache-Control", "no-store")

	path := r.URL.Path

	// Anonymous surface is exactly login plus the two read-only product
	// identity endpoints the login page needs.
	switch {
	case r.Method == http.MethodPost && path == "/api/v1/auth/login":
		w.handleLogin(rw, r)
		return
	case r.Method == http.MethodGet && path == "/api/v1/system/info":
		w.handleSystemInfo(rw, r)
		return
	case r.Method == http.MethodGet && path == "/api/v1/health":
		w.proxyHealth(rw, r)
		return
	}

	if strings.HasPrefix(path, "/api/") {
		session, err := w.sessionFrom(r)
		if err != nil {
			writeError(rw, r, http.StatusUnauthorized, "UNAUTHENTICATED", "login required")
			return
		}
		if isMutation(r.Method) {
			if denied := checkOrigin(r); denied != "" {
				writeError(rw, r, http.StatusForbidden, denied, "request origin is not allowed")
				return
			}
			token := r.Header.Get("X-CSRF-Token")
			if subtle.ConstantTimeCompare([]byte(token), []byte(session.CSRFToken)) != 1 {
				writeError(rw, r, http.StatusForbidden, "CSRF_FAILED", "csrf token required")
				return
			}
		}
		if !w.authorized(session, r) {
			writeError(rw, r, http.StatusForbidden, "PERMISSION_DENIED",
				"role "+session.Role+" is not allowed to perform this action")
			return
		}
		w.dispatchAuthenticated(rw, r, session)
		return
	}

	if r.Method == http.MethodGet && w.static != nil {
		w.static.ServeHTTP(rw, r)
		return
	}
	writeError(rw, r, http.StatusNotFound, "NOT_FOUND", "route not found")
}

func isMutation(method string) bool {
	switch method {
	case http.MethodPost, http.MethodPut, http.MethodPatch, http.MethodDelete:
		return true
	}
	return false
}

func checkOrigin(r *http.Request) string {
	origin := r.Header.Get("Origin")
	if origin == "" {
		return ""
	}
	allowedHTTP := "http://" + r.Host
	allowedHTTPS := "https://" + r.Host
	if origin == allowedHTTP || origin == allowedHTTPS {
		return ""
	}
	return "ORIGIN_NOT_ALLOWED"
}

func (w *webd) authorized(s *session, r *http.Request) bool {
	if r.Method == http.MethodGet {
		return true
	}
	path := r.URL.Path
	if path == "/api/v1/auth/logout" {
		return true
	}
	if s.Role == "admin" {
		return true
	}
	if s.Role != "operator" {
		return false
	}
	if path == "/api/v1/control" || path == "/api/v1/apps" {
		return true
	}
	if strings.HasPrefix(path, "/api/v1/alarms/") {
		return canonicalAlarmAction(path)
	}
	if strings.HasPrefix(path, "/api/v1/apps/") {
		parts := strings.Split(strings.TrimPrefix(path, "/api/v1/apps/"), "/")
		if len(parts) == 2 && (parts[1] == "start" || parts[1] == "stop" ||
			parts[1] == "uninstall") {
			return true
		}
	}
	return false
}

func (w *webd) sessionCookie(r *http.Request) (string, bool) {
	c, err := r.Cookie("edgeos_session")
	if err != nil || c.Value == "" {
		return "", false
	}
	return c.Value, true
}

func (w *webd) sessionFrom(r *http.Request) (*session, error) {
	token, ok := w.sessionCookie(r)
	if !ok {
		return nil, errBadSession
	}
	return w.sessions.verify(token)
}

func (w *webd) setSessionCookie(rw http.ResponseWriter, token string) {
	http.SetCookie(rw, &http.Cookie{
		Name:     "edgeos_session",
		Value:    token,
		Path:     "/",
		HttpOnly: true,
		SameSite: http.SameSiteStrictMode,
		Secure:   !w.cfg.insecureLoopback,
		MaxAge:   int((8 * time.Hour).Seconds()),
	})
}

type loginRequest struct {
	Username string `json:"username"`
	Password string `json:"password"`
}

func (w *webd) handleLogin(rw http.ResponseWriter, r *http.Request) {
	if denied := checkOrigin(r); denied != "" {
		writeError(rw, r, http.StatusForbidden, denied, "request origin is not allowed")
		return
	}
	ip := r.RemoteAddr
	if host, _, err := net.SplitHostPort(ip); err == nil {
		ip = host
	}
	if w.loginRateLimited(ip) {
		writeError(rw, r, http.StatusTooManyRequests, "LOGIN_RATE_LIMITED",
			"too many failed login attempts")
		return
	}
	select {
	case w.loginGate <- struct{}{}:
		defer func() { <-w.loginGate }()
	default:
		writeError(rw, r, http.StatusTooManyRequests, "LOGIN_BUSY", "login capacity exhausted")
		return
	}
	var req loginRequest
	if err := json.NewDecoder(io.LimitReader(r.Body, 64<<10)).Decode(&req); err != nil ||
		req.Username == "" || req.Password == "" {
		writeError(rw, r, http.StatusBadRequest, "INVALID_REQUEST", "username and password required")
		return
	}
	user, ok := w.store.user(req.Username)
	if !ok {
		w.verifyDummy(req.Password)
		w.recordLoginFailure(ip)
		writeError(rw, r, http.StatusUnauthorized, "INVALID_CREDENTIALS", "invalid credentials")
		return
	}
	if err := verifyPassword(user.PasswordHash, req.Password); err != nil {
		w.recordLoginFailure(ip)
		writeError(rw, r, http.StatusUnauthorized, "INVALID_CREDENTIALS", "invalid credentials")
		return
	}
	w.clearLoginFailures(ip)
	s, token, err := w.sessions.issue(user.Username, user.Role)
	if err != nil {
		writeError(rw, r, http.StatusInternalServerError, "SESSION_ERROR", "could not create session")
		return
	}
	w.setSessionCookie(rw, token)
	writeOK(rw, r, map[string]interface{}{"user": authMe(user, s)})
}

func (w *webd) loginRateLimited(ip string) bool {
	now := time.Now()
	w.loginMu.Lock()
	defer w.loginMu.Unlock()
	kept := w.loginFails[ip][:0]
	for _, at := range w.loginFails[ip] {
		if now.Sub(at) < loginWindow {
			kept = append(kept, at)
		}
	}
	if len(kept) == 0 {
		delete(w.loginFails, ip)
	} else {
		w.loginFails[ip] = kept
	}
	return len(kept) >= loginAttempts
}

func (w *webd) recordLoginFailure(ip string) {
	now := time.Now()
	w.loginMu.Lock()
	defer w.loginMu.Unlock()
	if len(w.loginFails) > 4096 {
		w.loginFails = make(map[string][]time.Time)
	}
	w.loginFails[ip] = append(w.loginFails[ip], now)
}

func (w *webd) clearLoginFailures(ip string) {
	w.loginMu.Lock()
	defer w.loginMu.Unlock()
	delete(w.loginFails, ip)
}

// verifyDummy spends the same Argon2id cost for an unknown user so the login
// response time does not reveal whether the account exists.
func (w *webd) verifyDummy(password string) {
	w.dummyHashOnce.Do(func() {
		w.dummyHash, _ = hashPasswordArgon2id("edgeos-dummy-password")
	})
	if w.dummyHash != "" {
		_ = verifyPassword(w.dummyHash, password)
	}
}

func authMe(user userRecord, s *session) map[string]interface{} {
	display := user.DisplayName
	if display == "" {
		display = user.Username
	}
	permissions := []string{}
	if user.Role == "admin" || user.Role == "operator" {
		permissions = []string{"core.alarm:write"}
	}
	return map[string]interface{}{
		"username":           user.Username,
		"displayName":        display,
		"roles":              []map[string]string{{"roleId": user.Role}},
		"permissions":        permissions,
		"csrfToken":          s.CSRFToken,
		"mustChangePassword": false,
	}
}

func (w *webd) handleMe(rw http.ResponseWriter, r *http.Request, s *session) {
	user, ok := w.store.user(s.Username)
	if !ok {
		writeError(rw, r, http.StatusUnauthorized, "UNAUTHENTICATED", "login required")
		return
	}
	writeOK(rw, r, authMe(user, s))
}

func (w *webd) handleLogout(rw http.ResponseWriter, r *http.Request, s *session) {
	w.sessions.revoke(s)
	http.SetCookie(rw, &http.Cookie{
		Name:     "edgeos_session",
		Value:    "",
		Path:     "/",
		HttpOnly: true,
		SameSite: http.SameSiteStrictMode,
		Secure:   !w.cfg.insecureLoopback,
		MaxAge:   -1,
	})
	writeOK(rw, r, map[string]interface{}{"loggedOut": true})
}

func (w *webd) handleSystemInfo(rw http.ResponseWriter, r *http.Request) {
	status, env, err := w.uds.do(r.Context(), http.MethodGet, "/api/v1/system/info", nil,
		requestID(r), "")
	if err != nil || env == nil || status >= 400 {
		message := "management plane unavailable"
		if err != nil {
			message = err.Error()
		}
		writeError(rw, r, http.StatusServiceUnavailable, "PRODUCT_UNAVAILABLE", message)
		return
	}
	var info map[string]interface{}
	if err := json.Unmarshal(env.Data, &info); err != nil {
		writeError(rw, r, http.StatusBadGateway, "PRODUCT_BAD_RESPONSE", "invalid system info")
		return
	}
	productID := stringField(info, "product_id")
	display := stringField(info, "display_name")
	writeOK(rw, r, map[string]interface{}{
		"productId":    productID,
		"displayName":  display,
		"version":      stringField(info, "version"),
		"uptime":       info["uptime"],
		"language":     "zh_CN",
		"themeVersion": "1.0",
	})
}

func stringField(m map[string]interface{}, key string) string {
	if v, ok := m[key].(string); ok {
		return v
	}
	return ""
}

func (w *webd) dispatchAuthenticated(rw http.ResponseWriter, r *http.Request, s *session) {
	path := r.URL.Path
	switch {
	case r.Method == http.MethodGet && path == "/api/v1/auth/me":
		w.handleMe(rw, r, s)
	case r.Method == http.MethodPost && path == "/api/v1/auth/logout":
		w.handleLogout(rw, r, s)
	case r.Method == http.MethodGet && path == "/api/v1/points/latest":
		w.proxyPoints(rw, r)
	case r.Method == http.MethodGet && path == "/api/v1/devices":
		w.proxyDevices(rw, r)
	case r.Method == http.MethodGet && path == "/api/v1/alarms":
		w.proxyAlarms(rw, r, s.Username)
	case r.Method == http.MethodGet && path == "/api/v1/alarms/archive":
		w.proxyAlarms(rw, r, s.Username)
	case r.Method == http.MethodPost && strings.HasPrefix(path, "/api/v1/alarms/"):
		if !canonicalAlarmAction(path) {
			writeError(rw, r, http.StatusNotFound, "NOT_FOUND", "route not found")
			return
		}
		w.proxyAlarms(rw, r, s.Username)
	case (r.Method == http.MethodGet || r.Method == http.MethodPost) && path == "/api/v1/apps":
		w.proxyApps(rw, r)
	case r.Method == http.MethodPost && path == "/api/v1/control":
		w.proxyControl(rw, r)
	case strings.HasPrefix(path, "/api/v1/apps/"):
		if !canonicalAppPath(r.Method, path) {
			writeError(rw, r, http.StatusNotFound, "NOT_FOUND", "route not found")
			return
		}
		w.proxyAppAction(rw, r)
	case r.Method == http.MethodGet && path == "/api/v1/ws":
		w.handleWebSocket(rw, r, s)
	default:
		writeError(rw, r, http.StatusNotFound, "NOT_FOUND", "route not found")
	}
}

// handleWebSocket implements the server side of RFC 6455 for one read-only
// telemetry stream. It polls the product's batch query on a fixed interval.
// canonicalAppPath keeps edge-webd on the W1-03 route surface. The C product
// still answers legacy appctl aliases (for the local CLI); the network plane
// must not forward them.
func canonicalAppPath(method, path string) bool {
	rest := strings.TrimPrefix(path, "/api/v1/apps/")
	if rest == path || rest == "" {
		return false
	}
	segments := strings.Split(rest, "/")
	switch method {
	case http.MethodPost:
		return len(segments) == 2 &&
			(segments[1] == "start" || segments[1] == "stop" || segments[1] == "uninstall")
	case http.MethodPut:
		if len(segments) == 2 && segments[1] == "grants" {
			return true
		}
		return len(segments) == 3 && segments[1] == "secrets" && segments[2] != ""
	case http.MethodDelete:
		return len(segments) == 2 && segments[1] == "grants"
	}
	return false
}

// canonicalAlarmAction admits only POST /api/v1/alarms/{numeric-id}/{verb}
// from the proposed alarm-management contract.
func canonicalAlarmAction(path string) bool {
	rest := strings.TrimPrefix(path, "/api/v1/alarms/")
	if rest == path || rest == "" {
		return false
	}
	segments := strings.Split(rest, "/")
	if len(segments) != 2 || segments[0] == "" {
		return false
	}
	for _, c := range segments[0] {
		if c < '0' || c > '9' {
			return false
		}
	}
	switch segments[1] {
	case "ack", "silence", "unsilence":
		return true
	}
	return false
}

func (w *webd) handleWebSocket(rw http.ResponseWriter, r *http.Request, s *session) {
	if !strings.EqualFold(r.Header.Get("Upgrade"), "websocket") ||
		!strings.Contains(strings.ToLower(r.Header.Get("Connection")), "upgrade") ||
		r.Header.Get("Sec-WebSocket-Key") == "" {
		writeError(rw, r, http.StatusBadRequest, "WEBSOCKET_UPGRADE_REQUIRED", "websocket upgrade required")
		return
	}
	if denied := checkOrigin(r); denied != "" {
		writeError(rw, r, http.StatusForbidden, denied, "request origin is not allowed")
		return
	}
	handles := r.URL.Query().Get("handles")
	if handles != "" && !handlesPattern.MatchString(handles) {
		writeError(rw, r, http.StatusBadRequest, "INVALID_HANDLES", "handles must be comma-separated ids")
		return
	}
	w.wsMu.Lock()
	if w.wsActive >= maxWSConnections {
		w.wsMu.Unlock()
		writeError(rw, r, http.StatusServiceUnavailable, "WS_CAPACITY", "too many telemetry streams")
		return
	}
	w.wsActive++
	w.wsMu.Unlock()
	defer func() {
		w.wsMu.Lock()
		w.wsActive--
		w.wsMu.Unlock()
	}()
	hijacker, ok := rw.(http.Hijacker)
	if !ok {
		writeError(rw, r, http.StatusInternalServerError, "WEBSOCKET_UNSUPPORTED", "hijack unsupported")
		return
	}
	conn, buf, err := hijacker.Hijack()
	if err != nil {
		return
	}
	key := r.Header.Get("Sec-WebSocket-Key")
	sum := sha1.Sum([]byte(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
	accept := base64.StdEncoding.EncodeToString(sum[:])
	_, _ = buf.WriteString("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n" +
		"Connection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n")
	if err := buf.Flush(); err != nil {
		_ = conn.Close()
		return
	}

	done := make(chan struct{})
	go func() {
		defer close(done)
		buffer := make([]byte, 512)
		for {
			if _, err := conn.Read(buffer); err != nil {
				return
			}
		}
	}()

	interval := 500 * time.Millisecond
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	var seq uint64
	for {
		select {
		case <-done:
			_ = conn.Close()
			return
		case <-r.Context().Done():
			_ = conn.Close()
			return
		case <-ticker.C:
			if err := w.sessions.check(s); err != nil {
				_ = conn.Close()
				return
			}
			seq++
			payload := map[string]interface{}{
				"type": "telemetry",
				"seq":  seq,
				"ts":   time.Now().UTC().Format(time.RFC3339Nano),
			}
			if handles != "" {
				status, env, err := w.uds.do(r.Context(), http.MethodGet,
					"/api/v1/points/latest?handles="+handles, nil, requestID(r), "")
				if err == nil && env != nil && status < 400 {
					var data interface{}
					_ = json.Unmarshal(env.Data, &data)
					payload["payload"] = data
				} else {
					payload["payload"] = map[string]interface{}{"error": "product_unavailable"}
				}
			} else {
				payload["payload"] = map[string]interface{}{}
			}
			raw, _ := json.Marshal(payload)
			if err := writeWSFrame(conn, raw); err != nil {
				_ = conn.Close()
				return
			}
		}
	}
}

func writeWSFrame(conn net.Conn, payload []byte) error {
	header := []byte{0x81}
	switch {
	case len(payload) < 126:
		header = append(header, byte(len(payload)))
	case len(payload) <= 65535:
		header = append(header, 126, byte(len(payload)>>8), byte(len(payload)))
	default:
		header = append(header, 127, 0, 0, 0, 0,
			byte(len(payload)>>24), byte(len(payload)>>16), byte(len(payload)>>8), byte(len(payload)))
	}
	if _, err := conn.Write(header); err != nil {
		return err
	}
	_, err := conn.Write(payload)
	return err
}
