package main

import (
	"bufio"
	"bytes"
	"crypto/ed25519"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

type testEnvelope struct {
	Data      json.RawMessage `json:"data"`
	Code      string          `json:"code"`
	Message   string          `json:"message"`
	RequestID string          `json:"request_id"`
}

func testAuthStore(t *testing.T) *authStore {
	t.Helper()
	hashViewer, err := hashPasswordArgon2id("Viewer-Pass-2026")
	if err != nil {
		t.Fatal(err)
	}
	hashOperator, err := hashPasswordArgon2id("Operator-Pass-2026")
	if err != nil {
		t.Fatal(err)
	}
	hashAdmin, err := hashPasswordArgon2id("Admin-Pass-2026")
	if err != nil {
		t.Fatal(err)
	}
	hashEngineer, err := hashPasswordArgon2id("Engineer-Pass-2026")
	if err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(t.TempDir(), "auth.json")
	payload := fmt.Sprintf(`{"users":[
		{"username":"viewer","role":"viewer","password_hash":%q},
		{"username":"operator","role":"operator","password_hash":%q},
		{"username":"engineer","role":"engineer","password_hash":%q},
		{"username":"admin","role":"admin","password_hash":%q}]}`,
		hashViewer, hashOperator, hashEngineer, hashAdmin)
	if err := os.WriteFile(path, []byte(payload), 0o600); err != nil {
		t.Fatal(err)
	}
	store, err := loadAuthStore(path)
	if err != nil {
		t.Fatal(err)
	}
	return store
}

type fakeProduct struct {
	mu              sync.Mutex
	lastPath        string
	lastQuery       string
	lastBody        string
	lastReqID       string
	lastActor       string
	lastIdempotency string
	latestCalls     int
	latestDelay     time.Duration
}

func newFakeUDS(t *testing.T, product *fakeProduct) string {
	t.Helper()
	sock := filepath.Join(t.TempDir(), "product.sock")
	ln, err := net.Listen("unix", sock)
	if err != nil {
		t.Fatal(err)
	}
	mux := http.NewServeMux()
	mux.HandleFunc("/api/v1/system/info", func(w http.ResponseWriter, r *http.Request) {
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.lastReqID = r.Header.Get("X-Request-Id")
		product.mu.Unlock()
		_, _ = io.WriteString(w, `{"data":{"product_id":"iems","display_name":"iEMS","version":"9.1","uptime":1.5},"request_id":"p1"}`)
	})
	mux.HandleFunc("/api/v1/health", func(w http.ResponseWriter, r *http.Request) {
		_, _ = io.WriteString(w, `{"data":{"status":"ok"},"request_id":"p2"}`)
	})
	mux.HandleFunc("/api/v1/devices", func(w http.ResponseWriter, r *http.Request) {
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.lastReqID = r.Header.Get("X-Request-Id")
		product.mu.Unlock()
		_, _ = io.WriteString(w, `{"data":[{"id":"meter_1","protocol":"DLT645"}],"request_id":"p3"}`)
	})
	mux.HandleFunc("/api/v1/control", func(w http.ResponseWriter, r *http.Request) {
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.lastReqID = r.Header.Get("X-Request-Id")
		product.mu.Unlock()
		_, _ = io.WriteString(w, `{"data":{"status":"ok"},"request_id":"p4"}`)
	})
	mux.HandleFunc("/api/v1/system/stats", func(w http.ResponseWriter, r *http.Request) {
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.mu.Unlock()
		_, _ = io.WriteString(w, `{"data":{"watermark":0.048},"request_id":"p11"}`)
	})
	mux.HandleFunc("/api/v1/actor/set", func(w http.ResponseWriter, r *http.Request) {
		raw, _ := io.ReadAll(r.Body)
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.lastBody = string(raw)
		product.mu.Unlock()
		_, _ = io.WriteString(w, `{"data":{"status":"ok"},"request_id":"p12"}`)
	})
	mux.HandleFunc("/api/v1/alarms", func(w http.ResponseWriter, r *http.Request) {
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.lastQuery = r.URL.RawQuery
		product.lastReqID = r.Header.Get("X-Request-Id")
		product.lastActor = r.Header.Get("X-Edge-Actor")
		product.mu.Unlock()
		_, _ = io.WriteString(w, `{"data":{"items":[{"id":"7","state":"active"}]},"request_id":"p5"}`)
	})
	mux.HandleFunc("/api/v1/alarms/", func(w http.ResponseWriter, r *http.Request) {
		raw, _ := io.ReadAll(r.Body)
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.lastQuery = r.URL.RawQuery
		product.lastBody = string(raw)
		product.lastReqID = r.Header.Get("X-Request-Id")
		product.lastActor = r.Header.Get("X-Edge-Actor")
		product.mu.Unlock()
		if r.URL.Path == "/api/v1/alarms/archive" {
			_, _ = io.WriteString(w, `{"data":{"items":[]},"request_id":"p6"}`)
			return
		}
		_, _ = io.WriteString(w, `{"data":{"id":"7","state":"silenced"},"request_id":"p7"}`)
	})
	mux.HandleFunc("/api/v1/points/latest", func(w http.ResponseWriter, r *http.Request) {
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.lastQuery = r.URL.RawQuery
		product.latestCalls++
		delay := product.latestDelay
		product.mu.Unlock()
		if delay > 0 {
			time.Sleep(delay)
		}
		_, _ = io.WriteString(w, `{"data":{"items":[]},"request_id":"p8"}`)
	})
	mux.HandleFunc("/api/v1/apps", func(w http.ResponseWriter, r *http.Request) {
		raw, _ := io.ReadAll(r.Body)
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.lastBody = string(raw)
		product.lastReqID = r.Header.Get("X-Request-Id")
		product.lastIdempotency = r.Header.Get("Idempotency-Key")
		product.mu.Unlock()
		_, _ = io.WriteString(w, `{"data":{"status":"ok"},"request_id":"p9"}`)
	})
	mux.HandleFunc("/api/v1/apps/", func(w http.ResponseWriter, r *http.Request) {
		raw, _ := io.ReadAll(r.Body)
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.lastBody = string(raw)
		product.lastReqID = r.Header.Get("X-Request-Id")
		product.lastIdempotency = r.Header.Get("Idempotency-Key")
		product.mu.Unlock()
		if strings.HasSuffix(r.URL.Path, "/upgrade") || strings.HasSuffix(r.URL.Path, "/rollback") {
			_, _ = io.WriteString(w, `{"data":{"status":"ok"},"request_id":"p10"}`)
			return
		}
		w.WriteHeader(http.StatusNotFound)
		_, _ = io.WriteString(w, `{"code":"NOT_FOUND","message":"not found","details":null,"request_id":"p404"}`)
	})
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		product.mu.Lock()
		product.lastPath = r.URL.Path
		product.mu.Unlock()
		w.WriteHeader(http.StatusNotFound)
		_, _ = io.WriteString(w, `{"code":"NOT_FOUND","message":"not found","details":null,"request_id":"p404"}`)
	})
	server := &http.Server{Handler: mux}
	go func() { _ = server.Serve(ln) }()
	t.Cleanup(func() { _ = server.Close() })
	return sock
}

func newTestWebd(t *testing.T, product *fakeProduct) (*webd, *httptest.Server) {
	t.Helper()
	sock := newFakeUDS(t, product)
	cfg := config{uds: sock, listen: "127.0.0.1:0", insecureLoopback: true}
	wd, err := newWebd(cfg, testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	server := httptest.NewServer(wd)
	t.Cleanup(server.Close)
	return wd, server
}

func doJSON(t *testing.T, req *http.Request) (*http.Response, testEnvelope) {
	t.Helper()
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	raw, _ := io.ReadAll(resp.Body)
	var env testEnvelope
	if len(raw) > 0 {
		if err := json.Unmarshal(raw, &env); err != nil {
			t.Fatalf("response is not JSON: %q (%v)", raw, err)
		}
	}
	return resp, env
}

type loggedIn struct {
	cookie *http.Cookie
	csrf   string
}

func login(t *testing.T, base, username, password string) loggedIn {
	t.Helper()
	body := fmt.Sprintf(`{"username":%q,"password":%q}`, username, password)
	req, _ := http.NewRequest(http.MethodPost, base+"/api/v1/auth/login", strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("login %s status %d code %s", username, resp.StatusCode, env.Code)
	}
	var data struct {
		User struct {
			CSRFToken string `json:"csrfToken"`
		} `json:"user"`
	}
	if err := json.Unmarshal(env.Data, &data); err != nil {
		t.Fatal(err)
	}
	var cookie *http.Cookie
	for _, c := range resp.Cookies() {
		if c.Name == "edgeos_session" {
			cookie = c
		}
	}
	if cookie == nil || cookie.Value == "" {
		t.Fatal("login did not set a session cookie")
	}
	if !cookie.HttpOnly || cookie.SameSite != http.SameSiteStrictMode {
		t.Fatalf("cookie flags wrong: %+v", cookie)
	}
	return loggedIn{cookie: cookie, csrf: data.User.CSRFToken}
}

func mutation(t *testing.T, base, path, csrf, origin string, cookie *http.Cookie) (*http.Response, testEnvelope) {
	t.Helper()
	req, _ := http.NewRequest(http.MethodPost, base+path, strings.NewReader(`{}`))
	req.Header.Set("Content-Type", "application/json")
	if cookie != nil {
		req.AddCookie(cookie)
	}
	if csrf != "" {
		req.Header.Set("X-CSRF-Token", csrf)
	}
	if origin != "" {
		req.Header.Set("Origin", origin)
	}
	return doJSON(t, req)
}

func mutationWithBody(t *testing.T, base, path, csrf, origin string, cookie *http.Cookie,
	body string) (*http.Response, testEnvelope) {
	t.Helper()
	req, _ := http.NewRequest(http.MethodPost, base+path, strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	if cookie != nil {
		req.AddCookie(cookie)
	}
	if csrf != "" {
		req.Header.Set("X-CSRF-Token", csrf)
	}
	if origin != "" {
		req.Header.Set("Origin", origin)
	}
	return doJSON(t, req)
}

func TestValidateListen(t *testing.T) {
	cases := []struct {
		addr     string
		insecure bool
		cert     string
		key      string
		ok       bool
	}{
		{":8443", false, "c", "k", true},
		{":8080", false, "", "", false},
		{":8080", true, "", "", false},
		{"0.0.0.0:8080", true, "", "", false},
		{"127.0.0.1:8080", true, "", "", true},
		{"[::1]:8080", true, "", "", true},
		{"127.0.0.2:8080", true, "", "", false},
		{"localhost:8080", true, "", "", false},
		{"not-an-address", true, "", "", false},
	}
	for _, c := range cases {
		err := validateListen(c.addr, c.insecure, c.cert, c.key)
		if (err == nil) != c.ok {
			t.Errorf("validateListen(%q, %v) err=%v, want ok=%v", c.addr, c.insecure, err, c.ok)
		}
	}
}

func TestAnonymousAllowlistAndCanonicalErrors(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)

	resp, err := http.Get(server.URL + "/api/v1/system/info")
	if err != nil {
		t.Fatal(err)
	}
	var env testEnvelope
	raw, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	_ = json.Unmarshal(raw, &env)
	if resp.StatusCode != 200 || !strings.Contains(string(env.Data), `"productId":"iems"`) {
		t.Fatalf("system info = %d %s", resp.StatusCode, raw)
	}
	if env.RequestID == "" {
		t.Fatal("anonymous system info has no request_id")
	}

	resp, env = doJSON(t, mustReq(t, http.MethodGet, server.URL+"/api/v1/devices", ""))
	if resp.StatusCode != http.StatusUnauthorized || env.Code != "UNAUTHENTICATED" {
		t.Fatalf("anonymous devices = %d/%s", resp.StatusCode, env.Code)
	}
	if env.RequestID == "" {
		t.Fatal("error envelope has no request_id")
	}
}

func mustReq(t *testing.T, method, url, body string) *http.Request {
	t.Helper()
	req, err := http.NewRequest(method, url, strings.NewReader(body))
	if err != nil {
		t.Fatal(err)
	}
	return req
}

func TestRBACAndCSRF(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	origin := server.URL

	viewer := login(t, server.URL, "viewer", "Viewer-Pass-2026")
	resp, env := mutation(t, server.URL, "/api/v1/control", "", origin, viewer.cookie)
	if resp.StatusCode != http.StatusForbidden || env.Code != "CSRF_FAILED" {
		t.Fatalf("missing csrf = %d/%s", resp.StatusCode, env.Code)
	}
	resp, env = mutation(t, server.URL, "/api/v1/control", viewer.csrf, origin, viewer.cookie)
	if resp.StatusCode != http.StatusForbidden || env.Code != "PERMISSION_DENIED" {
		t.Fatalf("viewer control = %d/%s", resp.StatusCode, env.Code)
	}
	resp, env = mutation(t, server.URL, "/api/v1/control", viewer.csrf, "http://evil.example", viewer.cookie)
	if resp.StatusCode != http.StatusForbidden || env.Code != "ORIGIN_NOT_ALLOWED" {
		t.Fatalf("bad origin = %d/%s", resp.StatusCode, env.Code)
	}

	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	req, _ := http.NewRequest(http.MethodPost, server.URL+"/api/v1/control", strings.NewReader(`{}`))
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("X-CSRF-Token", operator.csrf)
	req.Header.Set("Origin", origin)
	req.Header.Set("X-Request-Id", "client-request-42")
	req.AddCookie(operator.cookie)
	resp, env = doJSON(t, req)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(env.Data), `"status":"ok"`) {
		t.Fatalf("operator control = %d %s", resp.StatusCode, env.Data)
	}
	if env.RequestID != "client-request-42" {
		t.Fatalf("request id = %q, want client-request-42", env.RequestID)
	}
	product.mu.Lock()
	path, seen := product.lastPath, product.lastReqID
	product.mu.Unlock()
	if path != "/api/v1/control" || seen != "client-request-42" {
		t.Fatalf("product saw path=%q request_id=%q", path, seen)
	}

	resp, env = doJSON(t, mustReqWithCookie(t, http.MethodGet, server.URL+"/api/v1/devices", operator.cookie))
	if resp.StatusCode != 200 || !strings.Contains(string(env.Data), "meter_1") {
		t.Fatalf("devices proxy = %d %s", resp.StatusCode, env.Data)
	}

	admin := login(t, server.URL, "admin", "Admin-Pass-2026")
	req, _ = http.NewRequest(http.MethodPut, server.URL+"/api/v1/apps/demo/grants",
		strings.NewReader(`{"capability":"tags.read"}`))
	req.Header.Set("X-CSRF-Token", admin.csrf)
	req.Header.Set("Origin", origin)
	req.AddCookie(admin.cookie)
	resp, env = doJSON(t, req)
	// The fake product has no grants route, so the proxy reports UDS 404;
	// the point is that admin passed RBAC and CSRF.
	if resp.StatusCode != http.StatusNotFound || env.Code != "NOT_FOUND" {
		t.Fatalf("admin grants = %d/%s", resp.StatusCode, env.Code)
	}

	// Legacy appctl aliases (/api/v1/apps/grant, /secret, ...) are not part
	// of the network route surface even for admin.
	req, _ = http.NewRequest(http.MethodPost, server.URL+"/api/v1/apps/grant", strings.NewReader(`{}`))
	req.Header.Set("X-CSRF-Token", admin.csrf)
	req.Header.Set("Origin", origin)
	req.AddCookie(admin.cookie)
	resp, env = doJSON(t, req)
	if resp.StatusCode != http.StatusNotFound || env.Code != "NOT_FOUND" {
		t.Fatalf("legacy alias = %d/%s", resp.StatusCode, env.Code)
	}
}

func mustReqWithCookie(t *testing.T, method, url string, cookie *http.Cookie) *http.Request {
	t.Helper()
	req := mustReq(t, method, url, "")
	if cookie != nil {
		req.AddCookie(cookie)
	}
	return req
}

func TestAlarmProxy(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")

	req := mustReqWithCookie(t, http.MethodGet, server.URL+"/api/v1/alarms?limit=5", operator.cookie)
	resp, env := doJSON(t, req)
	if resp.StatusCode != 200 || !strings.Contains(string(env.Data), `"items"`) {
		t.Fatalf("alarms proxy = %d %s", resp.StatusCode, env.Data)
	}
	product.mu.Lock()
	gotPath, gotQuery, gotActor := product.lastPath, product.lastQuery, product.lastActor
	product.mu.Unlock()
	if gotPath != "/api/v1/alarms" || gotQuery != "limit=5" {
		t.Fatalf("alarms proxy path/query = %q %q", gotPath, gotQuery)
	}
	if gotActor != "operator" {
		t.Fatalf("alarms proxy actor = %q, want operator", gotActor)
	}

	req = mustReqWithCookie(t, http.MethodGet, server.URL+"/api/v1/alarms/archive?limit=2",
		operator.cookie)
	resp, env = doJSON(t, req)
	if resp.StatusCode != 200 || !strings.Contains(string(env.Data), `"items"`) {
		t.Fatalf("alarm archive proxy = %d %s", resp.StatusCode, env.Data)
	}

	// The silence body and numeric id reach the product unchanged.
	resp, env = mutationWithBody(t, server.URL, "/api/v1/alarms/7/silence", operator.csrf,
		server.URL, operator.cookie, `{"durationMinutes":30}`)
	if resp.StatusCode != 200 || !strings.Contains(string(env.Data), `"silenced"`) {
		t.Fatalf("alarm silence proxy = %d %s", resp.StatusCode, env.Data)
	}
	product.mu.Lock()
	gotPath, gotBody, gotActor := product.lastPath, product.lastBody, product.lastActor
	product.mu.Unlock()
	if gotPath != "/api/v1/alarms/7/silence" || gotBody != `{"durationMinutes":30}` {
		t.Fatalf("alarm silence forwarded path/body = %q %q", gotPath, gotBody)
	}
	if gotActor != "operator" {
		t.Fatalf("alarm silence actor = %q, want operator", gotActor)
	}

	// A client-supplied X-Edge-Actor is never trusted: the session username
	// overwrites it on the UDS request.
	req, _ = http.NewRequest(http.MethodPost, server.URL+"/api/v1/alarms/7/ack",
		strings.NewReader(`{}`))
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("X-CSRF-Token", operator.csrf)
	req.Header.Set("Origin", server.URL)
	req.Header.Set("X-Edge-Actor", "spoofed-admin")
	req.AddCookie(operator.cookie)
	resp, env = doJSON(t, req)
	if resp.StatusCode != 200 {
		t.Fatalf("spoofed alarm ack = %d/%s", resp.StatusCode, env.Code)
	}
	product.mu.Lock()
	gotActor = product.lastActor
	product.mu.Unlock()
	if gotActor != "operator" {
		t.Fatalf("spoofed actor reached product as %q, want operator", gotActor)
	}

	// The viewer role has no alarm management permission; the existing RBAC
	// gate answers 403 before the product socket.
	viewer := login(t, server.URL, "viewer", "Viewer-Pass-2026")
	resp, env = mutationWithBody(t, server.URL, "/api/v1/alarms/7/ack", viewer.csrf,
		server.URL, viewer.cookie, `{}`)
	if resp.StatusCode != http.StatusForbidden || env.Code != "PERMISSION_DENIED" {
		t.Fatalf("viewer alarm action = %d/%s", resp.StatusCode, env.Code)
	}

	// A non-canonical action is rejected by the role gate before the product
	// socket (the same pattern as non-canonical app actions).
	resp, env = mutation(t, server.URL, "/api/v1/alarms/seven/ack", operator.csrf, server.URL,
		operator.cookie)
	if resp.StatusCode != http.StatusForbidden || env.Code != "PERMISSION_DENIED" {
		t.Fatalf("bad alarm action = %d/%s", resp.StatusCode, env.Code)
	}
}

func sameStrings(got, want []string) bool {
	if len(got) != len(want) {
		return false
	}
	for i := range want {
		if got[i] != want[i] {
			return false
		}
	}
	return true
}

func TestSessionPermissions(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	cases := []struct {
		user string
		pass string
		want []string
	}{
		{"operator", "Operator-Pass-2026", []string{"core.alarm:write", "core.app:execute"}},
		{"engineer", "Engineer-Pass-2026", []string{"core.alarm:write", "core.app:execute"}},
		{"admin", "Admin-Pass-2026", []string{"core.alarm:write", "core.app:execute"}},
		{"viewer", "Viewer-Pass-2026", []string{}},
	}
	for _, c := range cases {
		body := fmt.Sprintf(`{"username":%q,"password":%q}`, c.user, c.pass)
		req, _ := http.NewRequest(http.MethodPost, server.URL+"/api/v1/auth/login",
			strings.NewReader(body))
		resp, env := doJSON(t, req)
		if resp.StatusCode != http.StatusOK {
			t.Fatalf("%s login = %d/%s", c.user, resp.StatusCode, env.Code)
		}
		var loginPayload struct {
			User struct {
				Permissions []string `json:"permissions"`
			} `json:"user"`
		}
		if err := json.Unmarshal(env.Data, &loginPayload); err != nil {
			t.Fatal(err)
		}
		if !sameStrings(loginPayload.User.Permissions, c.want) {
			t.Fatalf("%s login permissions = %v, want %v", c.user,
				loginPayload.User.Permissions, c.want)
		}

		session := login(t, server.URL, c.user, c.pass)
		req, _ = http.NewRequest(http.MethodGet, server.URL+"/api/v1/auth/me", nil)
		req.AddCookie(session.cookie)
		resp, env = doJSON(t, req)
		if resp.StatusCode != http.StatusOK {
			t.Fatalf("%s me = %d/%s", c.user, resp.StatusCode, env.Code)
		}
		var me struct {
			Permissions []string `json:"permissions"`
		}
		if err := json.Unmarshal(env.Data, &me); err != nil {
			t.Fatal(err)
		}
		if !sameStrings(me.Permissions, c.want) {
			t.Fatalf("%s me permissions = %v, want %v", c.user, me.Permissions, c.want)
		}
	}
}

func TestCatalogVerifyEd25519(t *testing.T) {
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	keyPath := filepath.Join(t.TempDir(), "app.pub")
	if err := os.WriteFile(keyPath, []byte(hex.EncodeToString(pub)), 0o600); err != nil {
		t.Fatal(err)
	}
	product := &fakeProduct{}
	sock := newFakeUDS(t, product)
	wd, err := newWebd(config{uds: sock, listen: "127.0.0.1:0", insecureLoopback: true,
		appPubkeyPath: keyPath}, testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	server := httptest.NewServer(wd)
	t.Cleanup(server.Close)

	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	payload := `{"apps":[{"id":"demo-app","name":"Demo","version":"1.0.0"}]}`
	sig := ed25519.Sign(priv, []byte(payload))
	envelope := fmt.Sprintf(`{"payload":%q,"signature":%q}`, payload, hex.EncodeToString(sig))
	resp, env := mutationWithBody(t, server.URL, "/api/v1/apps/catalog/verify", operator.csrf,
		server.URL, operator.cookie, envelope)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(env.Data), `"verified":true`) ||
		!strings.Contains(string(env.Data), `"demo-app"`) {
		t.Fatalf("valid catalog = %d %s", resp.StatusCode, env.Data)
	}
	product.mu.Lock()
	proxied := product.lastPath
	product.mu.Unlock()
	if proxied != "" {
		t.Fatalf("catalog verify reached product socket path %q", proxied)
	}

	// Bodies above maxCatalogBytes are capped and rejected without full buffering.
	oversized := strings.Repeat("x", maxCatalogBytes+2)
	resp, env = mutationWithBody(t, server.URL, "/api/v1/apps/catalog/verify", operator.csrf,
		server.URL, operator.cookie, oversized)
	if resp.StatusCode != http.StatusRequestEntityTooLarge || env.Code != "CATALOG_TOO_LARGE" {
		t.Fatalf("oversized catalog = %d/%s", resp.StatusCode, env.Code)
	}

	// Fake signature and tampered payload are both rejected.
	fake := fmt.Sprintf(`{"payload":%q,"signature":"fake"}`, payload)
	resp, env = mutationWithBody(t, server.URL, "/api/v1/apps/catalog/verify", operator.csrf,
		server.URL, operator.cookie, fake)
	if resp.StatusCode != http.StatusForbidden || env.Code != "CATALOG_SIGNATURE_INVALID" {
		t.Fatalf("fake signature = %d/%s", resp.StatusCode, env.Code)
	}
	tampered := `{"apps":[{"id":"evil-app","name":"Evil","version":"1.0.0"}]}`
	resp, env = mutationWithBody(t, server.URL, "/api/v1/apps/catalog/verify", operator.csrf,
		server.URL, operator.cookie,
		fmt.Sprintf(`{"payload":%q,"signature":%q}`, tampered, hex.EncodeToString(sig)))
	if resp.StatusCode != http.StatusForbidden || env.Code != "CATALOG_SIGNATURE_INVALID" {
		t.Fatalf("tampered payload = %d/%s", resp.StatusCode, env.Code)
	}
	badPayload := `{"apps":[{"id":"../bad"}]}`
	resp, env = mutationWithBody(t, server.URL, "/api/v1/apps/catalog/verify", operator.csrf,
		server.URL, operator.cookie,
		fmt.Sprintf(`{"payload":%q,"signature":%q}`, badPayload,
			hex.EncodeToString(ed25519.Sign(priv, []byte(badPayload)))))
	if resp.StatusCode != http.StatusBadRequest || env.Code != "CATALOG_INVALID" {
		t.Fatalf("bad payload = %d/%s", resp.StatusCode, env.Code)
	}

	// Viewer cannot call verify; missing trusted key fails closed.
	viewer := login(t, server.URL, "viewer", "Viewer-Pass-2026")
	resp, env = mutationWithBody(t, server.URL, "/api/v1/apps/catalog/verify", viewer.csrf,
		server.URL, viewer.cookie, envelope)
	if resp.StatusCode != http.StatusForbidden || env.Code != "PERMISSION_DENIED" {
		t.Fatalf("viewer catalog verify = %d/%s", resp.StatusCode, env.Code)
	}
	t.Setenv("EDGEC_APP_PUBKEY_PATH", "")
	noKey, err := newWebd(config{uds: sock, listen: "127.0.0.1:0", insecureLoopback: true},
		testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	noKeyServer := httptest.NewServer(noKey)
	t.Cleanup(noKeyServer.Close)
	noKeyOp := login(t, noKeyServer.URL, "operator", "Operator-Pass-2026")
	resp, env = mutationWithBody(t, noKeyServer.URL, "/api/v1/apps/catalog/verify", noKeyOp.csrf,
		noKeyServer.URL, noKeyOp.cookie, envelope)
	if resp.StatusCode != http.StatusServiceUnavailable || env.Code != "CATALOG_PUBKEY_UNAVAILABLE" {
		t.Fatalf("missing pubkey = %d/%s", resp.StatusCode, env.Code)
	}
}

func TestLogoutRevokesAndMeRequiresSession(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")

	req := mustReqWithCookie(t, http.MethodGet, server.URL+"/api/v1/auth/me", operator.cookie)
	resp, env := doJSON(t, req)
	if resp.StatusCode != 200 || !strings.Contains(string(env.Data), `"csrfToken"`) {
		t.Fatalf("me = %d %s", resp.StatusCode, env.Data)
	}

	req, _ = http.NewRequest(http.MethodPost, server.URL+"/api/v1/auth/logout", strings.NewReader("{}"))
	req.Header.Set("X-CSRF-Token", operator.csrf)
	req.Header.Set("Origin", server.URL)
	req.AddCookie(operator.cookie)
	resp, _ = doJSON(t, req)
	if resp.StatusCode != 200 {
		t.Fatalf("logout = %d", resp.StatusCode)
	}

	req = mustReqWithCookie(t, http.MethodGet, server.URL+"/api/v1/auth/me", operator.cookie)
	resp, env = doJSON(t, req)
	if resp.StatusCode != http.StatusUnauthorized || env.Code != "UNAUTHENTICATED" {
		t.Fatalf("me after logout = %d/%s", resp.StatusCode, env.Code)
	}
}

func TestWebSocketRequiresSessionAndStreams(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	addr := strings.TrimPrefix(server.URL, "http://")

	conn, err := net.DialTimeout("tcp", addr, 2*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	key := "dGhlIHNhbXBsZSBub25jZQ=="
	request := "GET /api/v1/ws HTTP/1.1\r\nHost: " + addr + "\r\nUpgrade: websocket\r\n" +
		"Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + key + "\r\n" +
		"Cookie: edgeos_session=" + operator.cookie.Value + "\r\n\r\n"
	if _, err := conn.Write([]byte(request)); err != nil {
		t.Fatal(err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	reader := bufio.NewReader(conn)
	statusLine, err := reader.ReadString('\n')
	if err != nil || !strings.Contains(statusLine, "101") {
		t.Fatalf("handshake status %q err %v", statusLine, err)
	}
	for {
		line, err := reader.ReadString('\n')
		if err != nil {
			t.Fatal(err)
		}
		if line == "\r\n" {
			break
		}
	}
	first := make([]byte, 1)
	if _, err := io.ReadFull(reader, first); err != nil {
		t.Fatal(err)
	}
	if first[0] != 0x81 {
		t.Fatalf("first frame opcode = 0x%x", first[0])
	}
	lengthByte := make([]byte, 1)
	if _, err := io.ReadFull(reader, lengthByte); err != nil {
		t.Fatal(err)
	}
	var payloadLen int
	if lengthByte[0] < 126 {
		payloadLen = int(lengthByte[0])
	} else {
		ext := make([]byte, 2)
		if _, err := io.ReadFull(reader, ext); err != nil {
			t.Fatal(err)
		}
		payloadLen = int(ext[0])<<8 | int(ext[1])
	}
	payload := make([]byte, payloadLen)
	if _, err := io.ReadFull(reader, payload); err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(payload), `"type":"telemetry"`) {
		t.Fatalf("websocket payload = %s", payload)
	}
}

func TestStaticServing(t *testing.T) {
	dir := t.TempDir()
	if err := os.WriteFile(filepath.Join(dir, "index.html"), []byte("<html>ok</html>"), 0o600); err != nil {
		t.Fatal(err)
	}
	wd, err := newWebd(config{uds: "/nonexistent", listen: "127.0.0.1:0", www: dir, insecureLoopback: true},
		testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	server := httptest.NewServer(wd)
	defer server.Close()
	resp, err := http.Get(server.URL + "/")
	if err != nil {
		t.Fatal(err)
	}
	body, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	if resp.StatusCode != 200 || !strings.Contains(string(body), "ok") {
		t.Fatalf("static = %d %s", resp.StatusCode, body)
	}
	resp, _ = http.Get(server.URL + "/api/v1/unknown")
	resp.Body.Close()
	if resp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("unknown api = %d, want 401 before auth", resp.StatusCode)
	}
}

func wsStatusLine(t *testing.T, base, cookie, origin, query string) string {
	t.Helper()
	addr := strings.TrimPrefix(base, "http://")
	conn, err := net.DialTimeout("tcp", addr, 2*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	request := "GET /api/v1/ws" + query + " HTTP/1.1\r\nHost: " + addr +
		"\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n" +
		"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
	if origin != "" {
		request += "Origin: " + origin + "\r\n"
	}
	if cookie != "" {
		request += "Cookie: edgeos_session=" + cookie + "\r\n"
	}
	request += "\r\n"
	if _, err := conn.Write([]byte(request)); err != nil {
		t.Fatal(err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	line, err := bufio.NewReader(conn).ReadString('\n')
	if err != nil {
		t.Fatalf("ws status read: %v", err)
	}
	return line
}

func TestWebSocketRejectsCrossOriginAndInvalidHandles(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	if line := wsStatusLine(t, server.URL, operator.cookie.Value,
		"https://evil.attacker.invalid", ""); !strings.Contains(line, "403") {
		t.Fatalf("cross-origin ws = %q, want 403", line)
	}
	if line := wsStatusLine(t, server.URL, operator.cookie.Value, "", "?handles=1%2Cabc"); !strings.Contains(line, "400") {
		t.Fatalf("invalid handles ws = %q, want 400", line)
	}
	if line := wsStatusLine(t, server.URL, operator.cookie.Value, "", "?handles=1,,2"); !strings.Contains(line, "400") {
		t.Fatalf("malformed handles ws = %q, want 400", line)
	}
}

func TestWebSocketRejectsAtCapacity(t *testing.T) {
	product := &fakeProduct{}
	wd, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	wd.wsMu.Lock()
	wd.wsActive = maxWSConnections
	wd.wsMu.Unlock()
	line := wsStatusLine(t, server.URL, operator.cookie.Value, "", "")
	if !strings.Contains(line, "503") {
		t.Fatalf("ws at capacity = %q, want 503", line)
	}
	wd.wsMu.Lock()
	wd.wsActive = 0
	wd.wsMu.Unlock()
}

func TestWebSocketClosesAfterSessionRevoked(t *testing.T) {
	product := &fakeProduct{}
	wd, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	addr := strings.TrimPrefix(server.URL, "http://")
	conn, err := net.DialTimeout("tcp", addr, 2*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	request := "GET /api/v1/ws HTTP/1.1\r\nHost: " + addr + "\r\nUpgrade: websocket\r\n" +
		"Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n" +
		"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n" +
		"Cookie: edgeos_session=" + operator.cookie.Value + "\r\n\r\n"
	if _, err := conn.Write([]byte(request)); err != nil {
		t.Fatal(err)
	}
	reader := bufio.NewReader(conn)
	if line, err := reader.ReadString('\n'); err != nil || !strings.Contains(line, "101") {
		t.Fatalf("ws handshake %q err %v", line, err)
	}
	for {
		line, err := reader.ReadString('\n')
		if err != nil {
			t.Fatal(err)
		}
		if line == "\r\n" {
			break
		}
	}

	req, _ := http.NewRequest(http.MethodPost, server.URL+"/api/v1/auth/logout", nil)
	req.AddCookie(operator.cookie)
	req.Header.Set("X-CSRF-Token", operator.csrf)
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("logout = %d/%s", resp.StatusCode, env.Code)
	}

	_ = conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	buffer := make([]byte, 256)
	for {
		if _, err := conn.Read(buffer); err != nil {
			break
		}
	}
	waitWSActive(t, wd, 0)
}

func TestRequestBodyLimitReturns413(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")
	body := bytes.Repeat([]byte("x"), maxRequestBody+1)
	req, _ := http.NewRequest(http.MethodPost, server.URL+"/api/v1/apps", bytes.NewReader(body))
	req.AddCookie(admin.cookie)
	req.Header.Set("X-CSRF-Token", admin.csrf)
	req.Header.Set("Content-Type", "application/json")
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusRequestEntityTooLarge || env.Code != "PAYLOAD_TOO_LARGE" {
		t.Fatalf("oversized body = %d/%s", resp.StatusCode, env.Code)
	}
}

func TestAppUpgradeRollbackAndIdempotencyForwarding(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")

	post := func(path, body, idem string, session loggedIn) (*http.Response, testEnvelope) {
		req, _ := http.NewRequest(http.MethodPost, server.URL+path, strings.NewReader(body))
		req.Header.Set("Content-Type", "application/json")
		req.Header.Set("X-CSRF-Token", session.csrf)
		req.Header.Set("Origin", server.URL)
		req.AddCookie(session.cookie)
		if idem != "" {
			req.Header.Set("Idempotency-Key", idem)
		}
		return doJSON(t, req)
	}

	resp, env := post("/api/v1/apps/ref-connector/upgrade",
		`{"package_hex":"0061736d01000000","idempotency_key":"body-idem"}`, "idem-upgrade-1", operator)
	if resp.StatusCode != http.StatusOK || env.Code != "" {
		t.Fatalf("upgrade proxy = %d/%s", resp.StatusCode, env.Code)
	}
	product.mu.Lock()
	path, body, idem := product.lastPath, product.lastBody, product.lastIdempotency
	product.mu.Unlock()
	if path != "/api/v1/apps/ref-connector/upgrade" || body != `{"package_hex":"0061736d01000000","idempotency_key":"body-idem"}` || idem != "idem-upgrade-1" {
		t.Fatalf("upgrade forwarded path=%q body=%q idem=%q", path, body, idem)
	}

	resp, env = post("/api/v1/apps/ref-connector/rollback", `{}`, "idem-rollback-1", operator)
	if resp.StatusCode != http.StatusOK || env.Code != "" {
		t.Fatalf("rollback proxy = %d/%s", resp.StatusCode, env.Code)
	}
	product.mu.Lock()
	path, idem = product.lastPath, product.lastIdempotency
	product.mu.Unlock()
	if path != "/api/v1/apps/ref-connector/rollback" || idem != "idem-rollback-1" {
		t.Fatalf("rollback forwarded path=%q idem=%q", path, idem)
	}

	resp, env = post("/api/v1/apps", `{"package_hex":"00"}`, "idem-install-1", operator)
	if resp.StatusCode != http.StatusOK || env.Code != "" {
		t.Fatalf("install proxy = %d/%s", resp.StatusCode, env.Code)
	}
	product.mu.Lock()
	path, idem = product.lastPath, product.lastIdempotency
	product.mu.Unlock()
	if path != "/api/v1/apps" || idem != "idem-install-1" {
		t.Fatalf("install forwarded path=%q idem=%q", path, idem)
	}

	viewer := login(t, server.URL, "viewer", "Viewer-Pass-2026")
	resp, env = post("/api/v1/apps/ref-connector/upgrade", `{}`, "viewer-idem", viewer)
	if resp.StatusCode != http.StatusForbidden || env.Code != "PERMISSION_DENIED" {
		t.Fatalf("viewer upgrade = %d/%s", resp.StatusCode, env.Code)
	}
}

func TestStaticDirectoryListingDisabled(t *testing.T) {
	dir := t.TempDir()
	if err := os.WriteFile(filepath.Join(dir, "index.html"), []byte("<html>ok</html>"), 0o600); err != nil {
		t.Fatal(err)
	}
	hidden := filepath.Join(dir, "secret")
	if err := os.Mkdir(hidden, 0o700); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(hidden, "file.txt"), []byte("secret"), 0o600); err != nil {
		t.Fatal(err)
	}
	wd, err := newWebd(config{uds: "/nonexistent", listen: "127.0.0.1:0", www: dir, insecureLoopback: true},
		testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	server := httptest.NewServer(wd)
	defer server.Close()
	resp, err := http.Get(server.URL + "/secret/")
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if resp.StatusCode != http.StatusNotFound {
		t.Fatalf("directory listing = %d, want 404", resp.StatusCode)
	}
}

func TestLoginFailuresPruneEvictAndClear(t *testing.T) {
	w := &webd{loginFails: make(map[string][]time.Time)}

	// Expired entries are pruned before the cap is considered.
	old := time.Now().Add(-2 * loginWindow)
	w.loginFails["198.51.100.9"] = []time.Time{old, old, old, old, old}
	w.recordLoginFailure("203.0.113.1")
	if _, ok := w.loginFails["198.51.100.9"]; ok {
		t.Fatal("expired IP entry survived prune")
	}

	// A valid login clears accumulated failures for that address.
	ip := "203.0.113.2"
	for i := 0; i < loginAttempts-1; i++ {
		w.recordLoginFailure(ip)
	}
	if w.loginRateLimited(ip) {
		t.Fatal("below-threshold failures reported rate limited")
	}
	w.clearLoginFailures(ip)
	for i := 0; i < loginAttempts-1; i++ {
		w.recordLoginFailure(ip)
	}
	if w.loginRateLimited(ip) {
		t.Fatal("clearLoginFailures did not reset the failure counter")
	}

	// A locked IP must survive a flood of distinct addresses at the cap.
	victim := "203.0.113.10"
	for i := 0; i < loginAttempts; i++ {
		w.recordLoginFailure(victim)
	}
	if !w.loginRateLimited(victim) {
		t.Fatal("victim was not locked before the flood")
	}
	for i := 0; i < 4097; i++ {
		other := fmt.Sprintf("198.18.%d.%d", (i/254)%254+1, i%254+1)
		w.recordLoginFailure(other)
	}
	if !w.loginRateLimited(victim) {
		t.Fatal("locked IP was evicted by the 4097-IP flood")
	}
	if len(w.loginFails) > loginMaxEntries {
		t.Fatalf("loginFails grew to %d entries, cap is %d", len(w.loginFails), loginMaxEntries)
	}
	w.clearLoginFailures(victim)
	if w.loginRateLimited(victim) {
		t.Fatal("clearLoginFailures did not unlock victim")
	}
}

func TestLoginFailuresBoundedWhenAllLocked(t *testing.T) {
	w := &webd{loginFails: make(map[string][]time.Time)}
	now := time.Now()
	expiring := "198.51.100.254"
	for i := 0; i < loginMaxEntries-1; i++ {
		entry := make([]time.Time, loginAttempts)
		for j := range entry {
			entry[j] = now
		}
		w.loginFails[fmt.Sprintf("10.%d.%d.%d", (i>>16)&0xff, (i>>8)&0xff, i&0xff)] = entry
	}
	expiringEntry := make([]time.Time, loginAttempts)
	expiringEntry[0] = now.Add(-loginWindow / 2)
	for j := 1; j < loginAttempts; j++ {
		expiringEntry[j] = now
	}
	w.loginFails[expiring] = expiringEntry

	// All 4096 entries are locked. Lock 10 more distinct addresses (4106
	// locked addresses over the test) and keep len(loginFails) <= 4096 on
	// every record; the locked entry closest to expiry is evicted first.
	for i := 0; i < 10; i++ {
		ip := fmt.Sprintf("172.16.0.%d", i+1)
		for j := 0; j < loginAttempts; j++ {
			w.recordLoginFailure(ip)
			if len(w.loginFails) > loginMaxEntries {
				t.Fatalf("loginFails grew to %d entries under locked flood, cap is %d",
					len(w.loginFails), loginMaxEntries)
			}
		}
		if !w.loginRateLimited(ip) {
			t.Fatalf("%s was not locked after %d failures", ip, loginAttempts)
		}
		if i == 0 {
			if _, ok := w.loginFails[expiring]; ok {
				t.Fatal("locked entry closest to window expiry was not evicted first")
			}
		}
	}
	if len(w.loginFails) != loginMaxEntries {
		t.Fatalf("loginFails = %d entries after locked flood, want %d",
			len(w.loginFails), loginMaxEntries)
	}
}

func TestLoginRateLimitAndSemaphore(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	for i := 0; i < loginAttempts; i++ {
		body := `{"username":"admin","password":"wrong"}`
		req, _ := http.NewRequest(http.MethodPost, server.URL+"/api/v1/auth/login", strings.NewReader(body))
		resp, env := doJSON(t, req)
		if resp.StatusCode != http.StatusUnauthorized {
			t.Fatalf("bad login %d = %d/%s", i, resp.StatusCode, env.Code)
		}
	}
	req, _ := http.NewRequest(http.MethodPost, server.URL+"/api/v1/auth/login",
		strings.NewReader(`{"username":"admin","password":"Admin-Pass-2026"}`))
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusTooManyRequests || env.Code != "LOGIN_RATE_LIMITED" {
		t.Fatalf("rate limited login = %d/%s", resp.StatusCode, env.Code)
	}

	busy, err := newWebd(config{uds: "/nonexistent", insecureLoopback: true}, testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	busy.loginGate <- struct{}{}
	busy.loginGate <- struct{}{}
	rec := httptest.NewRecorder()
	loginReq := httptest.NewRequest(http.MethodPost, "/api/v1/auth/login",
		strings.NewReader(`{"username":"admin","password":"Admin-Pass-2026"}`))
	busy.handleLogin(rec, loginReq)
	if rec.Code != http.StatusTooManyRequests {
		t.Fatalf("busy login = %d, want 429", rec.Code)
	}
	<-busy.loginGate
	<-busy.loginGate
}

func TestLoginStalledBodyDoesNotExhaustGate(t *testing.T) {
	product := &fakeProduct{}
	sock := newFakeUDS(t, product)
	wd, err := newWebd(config{uds: sock, listen: "127.0.0.1:0", insecureLoopback: true},
		testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	wd.loginReadTimeout = 300 * time.Millisecond
	server := httptest.NewServer(wd)
	defer server.Close()
	addr := strings.TrimPrefix(server.URL, "http://")

	var stalled []net.Conn
	for i := 0; i < loginConcurrency; i++ {
		conn, err := net.DialTimeout("tcp", addr, 2*time.Second)
		if err != nil {
			t.Fatal(err)
		}
		stalled = append(stalled, conn)
		partial := "POST /api/v1/auth/login HTTP/1.1\r\nHost: " + addr +
			"\r\nContent-Type: application/json\r\nContent-Length: 64\r\n\r\n{\"username\":"
		if _, err := io.WriteString(conn, partial); err != nil {
			t.Fatal(err)
		}
	}
	defer func() {
		for _, conn := range stalled {
			_ = conn.Close()
		}
	}()
	// Let the server handlers block in the bounded body read.
	time.Sleep(50 * time.Millisecond)

	req, _ := http.NewRequest(http.MethodPost, server.URL+"/api/v1/auth/login",
		strings.NewReader(`{"username":"admin","password":"Admin-Pass-2026"}`))
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("login while stalled bodies hold connections = %d/%s", resp.StatusCode, env.Code)
	}

	for _, conn := range stalled {
		_ = conn.SetReadDeadline(time.Now().Add(2 * time.Second))
		line, err := bufio.NewReader(conn).ReadString('\n')
		if err != nil {
			t.Fatalf("stalled login response: %v", err)
		}
		if !strings.Contains(line, "408") {
			t.Fatalf("stalled login status = %q, want 408", line)
		}
	}
}

func TestLoginBodyLimitReturns413(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	body := bytes.Repeat([]byte("x"), loginBodyLimit+1)
	req, _ := http.NewRequest(http.MethodPost, server.URL+"/api/v1/auth/login", bytes.NewReader(body))
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusRequestEntityTooLarge || env.Code != "PAYLOAD_TOO_LARGE" {
		t.Fatalf("oversized login = %d/%s", resp.StatusCode, env.Code)
	}
}

func dialTestWS(t *testing.T, base, cookie string) (net.Conn, *bufio.Reader) {
	t.Helper()
	return dialTestWSQuery(t, base, cookie, "")
}

func dialTestWSQuery(t *testing.T, base, cookie, query string) (net.Conn, *bufio.Reader) {
	t.Helper()
	addr := strings.TrimPrefix(base, "http://")
	conn, err := net.DialTimeout("tcp", addr, 2*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	request := "GET /api/v1/ws" + query + " HTTP/1.1\r\nHost: " + addr + "\r\nUpgrade: websocket\r\n" +
		"Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n" +
		"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n" +
		"Cookie: edgeos_session=" + cookie + "\r\n\r\n"
	if _, err := conn.Write([]byte(request)); err != nil {
		_ = conn.Close()
		t.Fatal(err)
	}
	reader := bufio.NewReader(conn)
	_ = conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	statusLine, err := reader.ReadString('\n')
	if err != nil || !strings.Contains(statusLine, "101") {
		_ = conn.Close()
		t.Fatalf("ws handshake status %q err %v", statusLine, err)
	}
	for {
		line, err := reader.ReadString('\n')
		if err != nil {
			_ = conn.Close()
			t.Fatal(err)
		}
		if line == "\r\n" {
			break
		}
	}
	return conn, reader
}

func writeTestWSFrame(conn net.Conn, opcode byte, payload []byte) error {
	mask := [4]byte{0x12, 0x34, 0x56, 0x78}
	frame := []byte{0x80 | opcode}
	switch {
	case len(payload) < 126:
		frame = append(frame, 0x80|byte(len(payload)))
	case len(payload) <= 65535:
		frame = append(frame, 0x80|126, byte(len(payload)>>8), byte(len(payload)))
	default:
		return fmt.Errorf("test payload too large")
	}
	frame = append(frame, mask[:]...)
	for i, b := range payload {
		frame = append(frame, b^mask[i%4])
	}
	_, err := conn.Write(frame)
	return err
}

func readTestWSFrame(r *bufio.Reader) (byte, []byte, error) {
	var header [2]byte
	if _, err := io.ReadFull(r, header[:]); err != nil {
		return 0, nil, err
	}
	opcode := header[0] & 0x0f
	if header[1]&0x80 != 0 {
		return 0, nil, fmt.Errorf("server frame is masked")
	}
	length := int(header[1] & 0x7f)
	switch length {
	case 126:
		var ext [2]byte
		if _, err := io.ReadFull(r, ext[:]); err != nil {
			return 0, nil, err
		}
		length = int(ext[0])<<8 | int(ext[1])
	case 127:
		var ext [8]byte
		if _, err := io.ReadFull(r, ext[:]); err != nil {
			return 0, nil, err
		}
		length = int(ext[4])<<24 | int(ext[5])<<16 | int(ext[6])<<8 | int(ext[7])
	}
	payload := make([]byte, length)
	if _, err := io.ReadFull(r, payload); err != nil {
		return 0, nil, err
	}
	return opcode, payload, nil
}

func waitWSActive(t *testing.T, wd *webd, want int) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for {
		wd.wsMu.Lock()
		got := wd.wsActive
		wd.wsMu.Unlock()
		if got == want {
			return
		}
		if time.Now().After(deadline) {
			t.Fatalf("wsActive = %d, want %d", got, want)
		}
		time.Sleep(10 * time.Millisecond)
	}
}

func readTestTelemetryFrame(t *testing.T, conn net.Conn, reader *bufio.Reader) map[string]interface{} {
	t.Helper()
	_ = conn.SetReadDeadline(time.Now().Add(3 * time.Second))
	for {
		opcode, payload, err := readTestWSFrame(reader)
		if err != nil {
			t.Fatalf("read telemetry frame: %v", err)
		}
		if opcode != wsOpcodeText {
			continue
		}
		var msg map[string]interface{}
		if err := json.Unmarshal(payload, &msg); err != nil {
			t.Fatalf("telemetry payload is not JSON: %v", err)
		}
		if msg["type"] == "telemetry" {
			return msg
		}
	}
}

func TestWebSocketSharedTelemetryPollCache(t *testing.T) {
	product := &fakeProduct{latestDelay: 80 * time.Millisecond}
	wd, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	query := "?handles=7,8"
	connA, readerA := dialTestWSQuery(t, server.URL, operator.cookie.Value, query)
	defer connA.Close()
	connB, readerB := dialTestWSQuery(t, server.URL, operator.cookie.Value, query)
	defer connB.Close()

	latestCalls := func() int {
		product.mu.Lock()
		defer product.mu.Unlock()
		return product.latestCalls
	}
	for tick := 1; tick <= 2; tick++ {
		msgA := readTestTelemetryFrame(t, connA, readerA)
		msgB := readTestTelemetryFrame(t, connB, readerB)
		payloadA, okA := msgA["payload"].(map[string]interface{})
		payloadB, okB := msgB["payload"].(map[string]interface{})
		if !okA || !okB {
			t.Fatalf("telemetry payload missing: A=%v B=%v", msgA["payload"], msgB["payload"])
		}
		if _, ok := payloadA["items"]; !ok {
			t.Fatalf("telemetry A payload = %v, want cached product data", payloadA)
		}
		if _, ok := payloadB["items"]; !ok {
			t.Fatalf("telemetry B payload = %v, want cached product data", payloadB)
		}
		if calls := latestCalls(); calls != tick {
			t.Fatalf("after tick %d shared poll UDS calls = %d, want %d fresh coalesced refresh(es)",
				tick, calls, tick)
		}
	}
	product.mu.Lock()
	lastQuery := product.lastQuery
	product.mu.Unlock()
	if lastQuery != "handles=7,8" {
		t.Fatalf("latest query = %q, want handles=7,8", lastQuery)
	}

	_ = connA.Close()
	_ = connB.Close()
	waitWSActive(t, wd, 0)
	wd.telemetry.mu.Lock()
	entries := len(wd.telemetry.entries)
	wd.telemetry.mu.Unlock()
	if entries != 0 {
		t.Fatalf("telemetry cache entries after disconnect = %d, want 0", entries)
	}
}

func TestWebSocketSharedTelemetryWaitDoesNotPinSlot(t *testing.T) {
	product := &fakeProduct{latestDelay: time.Second}
	wd, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	query := "?handles=7,8"
	connA, _ := dialTestWSQuery(t, server.URL, operator.cookie.Value, query)
	defer connA.Close()
	connB, _ := dialTestWSQuery(t, server.URL, operator.cookie.Value, query)
	defer connB.Close()
	waitWSActive(t, wd, 2)

	deadline := time.Now().Add(2 * time.Second)
	for {
		product.mu.Lock()
		calls := product.latestCalls
		product.mu.Unlock()
		if calls >= 1 {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("shared telemetry poll never started")
		}
		time.Sleep(10 * time.Millisecond)
	}

	_ = connA.Close()
	_ = connB.Close()
	releaseDeadline := time.Now().Add(300 * time.Millisecond)
	for {
		wd.wsMu.Lock()
		active := wd.wsActive
		wd.wsMu.Unlock()
		if active == 0 {
			break
		}
		if time.Now().After(releaseDeadline) {
			t.Fatalf("wsActive = %d after disconnect during stalled poll, want 0", active)
		}
		time.Sleep(10 * time.Millisecond)
	}
}

func TestWebSocketPingPongCloseAndSlotRelease(t *testing.T) {
	product := &fakeProduct{}
	sock := newFakeUDS(t, product)
	wd, err := newWebd(config{uds: sock, listen: "127.0.0.1:0", insecureLoopback: true},
		testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	wd.wsReadTimeout = 2 * time.Second
	wd.wsPingInterval = time.Second
	wd.wsWriteTimeout = time.Second
	server := httptest.NewServer(wd)
	defer server.Close()
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	conn, reader := dialTestWS(t, server.URL, operator.cookie.Value)
	defer conn.Close()
	waitWSActive(t, wd, 1)

	if err := writeTestWSFrame(conn, wsOpcodePing, []byte("probe")); err != nil {
		t.Fatal(err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(2 * time.Second))
	for {
		opcode, payload, err := readTestWSFrame(reader)
		if err != nil {
			t.Fatalf("read pong: %v", err)
		}
		if opcode == wsOpcodePong {
			if string(payload) != "probe" {
				t.Fatalf("pong payload = %q, want probe", payload)
			}
			break
		}
	}

	closePayload := []byte{0x03, 0xe8}
	if err := writeTestWSFrame(conn, wsOpcodeClose, closePayload); err != nil {
		t.Fatal(err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(2 * time.Second))
	for {
		opcode, payload, err := readTestWSFrame(reader)
		if err != nil {
			t.Fatalf("read close reply: %v", err)
		}
		if opcode == wsOpcodeClose {
			if !bytes.Equal(payload, closePayload) {
				t.Fatalf("close reply payload = %x, want %x", payload, closePayload)
			}
			break
		}
	}
	waitWSActive(t, wd, 0)
}

func TestWebSocketReleasesSlotOnDisconnectAndDeadClient(t *testing.T) {
	product := &fakeProduct{}
	sock := newFakeUDS(t, product)
	wd, err := newWebd(config{uds: sock, listen: "127.0.0.1:0", insecureLoopback: true},
		testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	wd.wsReadTimeout = 150 * time.Millisecond
	wd.wsPingInterval = 50 * time.Millisecond
	wd.wsWriteTimeout = 100 * time.Millisecond
	server := httptest.NewServer(wd)
	defer server.Close()
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")

	conn, _ := dialTestWS(t, server.URL, operator.cookie.Value)
	waitWSActive(t, wd, 1)
	_ = conn.Close()
	waitWSActive(t, wd, 0)

	dead, _ := dialTestWS(t, server.URL, operator.cookie.Value)
	waitWSActive(t, wd, 1)
	waitWSActive(t, wd, 0)
	_ = dead.SetReadDeadline(time.Now().Add(2 * time.Second))
	buffer := make([]byte, 256)
	for {
		if _, err := dead.Read(buffer); err != nil {
			break
		}
	}
	_ = dead.Close()
}

func TestPathAndIDValidation(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")

	badPaths := []string{
		"/api/v1/apps/../secrets/key",
		"/api/v1/apps/%2e%2e/secrets/key",
		"/api/v1/apps//secrets/key",
		"/api/v1//devices",
		"/api/v1/apps/demo/secrets/../key",
		"/api/v1/apps/..%2fsecrets/key",
	}
	for _, path := range badPaths {
		req, _ := http.NewRequest(http.MethodPut, server.URL+path, strings.NewReader(`{}`))
		req.AddCookie(admin.cookie)
		req.Header.Set("X-CSRF-Token", admin.csrf)
		resp, env := doJSON(t, req)
		if resp.StatusCode != http.StatusBadRequest || env.Code != "INVALID_PATH" {
			t.Fatalf("path %q = %d/%s, want 400/INVALID_PATH", path, resp.StatusCode, env.Code)
		}
	}

	product.mu.Lock()
	product.lastPath = ""
	product.mu.Unlock()
	badIDs := []string{
		"/api/v1/apps/bad!id/start",
		"/api/v1/apps/demo/secrets/bad%20key",
		"/api/v1/apps/..x/start",
	}
	for _, path := range badIDs {
		req, _ := http.NewRequest(http.MethodPost, server.URL+path, strings.NewReader(`{}`))
		if strings.Contains(path, "/secrets/") {
			req.Method = http.MethodPut
		}
		req.AddCookie(admin.cookie)
		req.Header.Set("X-CSRF-Token", admin.csrf)
		resp, env := doJSON(t, req)
		if resp.StatusCode != http.StatusNotFound || env.Code != "NOT_FOUND" {
			t.Fatalf("invalid id path %q = %d/%s, want 404/NOT_FOUND", path, resp.StatusCode, env.Code)
		}
	}
	product.mu.Lock()
	seen := product.lastPath
	product.mu.Unlock()
	if seen != "" {
		t.Fatalf("invalid app path was forwarded to product: %q", seen)
	}

	// A valid dotted app id and secret key still pass canonical validation.
	req, _ := http.NewRequest(http.MethodPut,
		server.URL+"/api/v1/apps/demo.v1_2/secrets/api_token-1", strings.NewReader(`{}`))
	req.AddCookie(admin.cookie)
	req.Header.Set("X-CSRF-Token", admin.csrf)
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusNotFound || env.Code != "NOT_FOUND" {
		t.Fatalf("valid app secret = %d/%s", resp.StatusCode, env.Code)
	}
	product.mu.Lock()
	seen = product.lastPath
	product.mu.Unlock()
	if seen != "/api/v1/apps/demo.v1_2/secrets/api_token-1" {
		t.Fatalf("valid app secret not forwarded: %q", seen)
	}
}

func TestProxyPointsValidatesHandles(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")

	req := mustReqWithCookie(t, http.MethodGet, server.URL+"/api/v1/points/latest?handles=1,2", admin.cookie)
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("valid points = %d/%s", resp.StatusCode, env.Code)
	}
	product.mu.Lock()
	query := product.lastQuery
	product.mu.Unlock()
	if query != "handles=1,2" {
		t.Fatalf("points query = %q, want handles=1,2", query)
	}

	for _, raw := range []string{
		"/api/v1/points/latest",
		"/api/v1/points/latest?handles=1,abc",
		"/api/v1/points/latest?handles=1&handles=2",
		"/api/v1/points/latest?handles=1;2",
	} {
		req = mustReqWithCookie(t, http.MethodGet, server.URL+raw, admin.cookie)
		resp, env = doJSON(t, req)
		if resp.StatusCode != http.StatusBadRequest || env.Code != "INVALID_HANDLES" {
			t.Fatalf("points %q = %d/%s, want 400/INVALID_HANDLES", raw, resp.StatusCode, env.Code)
		}
	}
}

func TestDeadPasswordRouteRemoved(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	req, _ := http.NewRequest(http.MethodPost, server.URL+"/api/v1/auth/password", nil)
	req.AddCookie(operator.cookie)
	req.Header.Set("X-CSRF-Token", operator.csrf)
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusForbidden || env.Code != "PERMISSION_DENIED" {
		t.Fatalf("dead password route = %d/%s", resp.StatusCode, env.Code)
	}
}
