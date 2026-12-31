package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func consolePost(t *testing.T, base string, body string, s loggedIn) (*http.Response, testEnvelope) {
	t.Helper()
	return mutationWithBody(t, base, "/api/v1/debug/cli/exec", s.csrf, base, s.cookie, body)
}

func auditRecords(t *testing.T, base string, s loggedIn) []consoleAuditEntry {
	t.Helper()
	req := mustReqWithCookie(t, http.MethodGet, base+"/api/v1/debug/cli/audit", s.cookie)
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("audit query = %d/%s", resp.StatusCode, env.Code)
	}
	var payload struct {
		Total   int                 `json:"total"`
		Records []consoleAuditEntry `json:"records"`
	}
	if err := json.Unmarshal(env.Data, &payload); err != nil {
		t.Fatal(err)
	}
	return payload.Records
}

func TestConsoleObserverDeniedAndAudited(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	viewer := login(t, server.URL, "viewer", "Viewer-Pass-2026")
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")

	resp, env := consolePost(t, server.URL, `{"command":"datahub stats","role":"Admin","user":"admin"}`, viewer)
	if resp.StatusCode != http.StatusForbidden || env.Code != "CONSOLE_FORBIDDEN" {
		t.Fatalf("observer exec = %d/%s", resp.StatusCode, env.Code)
	}
	req := mustReqWithCookie(t, http.MethodGet, server.URL+"/api/v1/debug/cli/completions?prefix=d", viewer.cookie)
	resp, env = doJSON(t, req)
	if resp.StatusCode != http.StatusForbidden || env.Code != "CONSOLE_FORBIDDEN" {
		t.Fatalf("observer completions = %d/%s", resp.StatusCode, env.Code)
	}
	records := auditRecords(t, server.URL, admin)
	if len(records) == 0 || records[0].Username != "viewer" || records[0].Role != "Observer" ||
		records[0].Result != "denied" {
		t.Fatalf("observer denial audit missing: %+v", records)
	}
}

func TestConsoleOperatorReadOnlyAndForgedRoleIgnored(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")

	// A read-only diagnostic command succeeds and reaches the product.
	resp, env := consolePost(t, server.URL, `{"command":"datahub stats"}`, operator)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(env.Data), "watermark") {
		t.Fatalf("operator read = %d %s %s", resp.StatusCode, env.Code, env.Data)
	}
	product.mu.Lock()
	path := product.lastPath
	product.mu.Unlock()
	if path != "/api/v1/system/stats" {
		t.Fatalf("operator read product path = %q", path)
	}

	// Write/control commands are denied even if the body claims Admin.
	resp, env = consolePost(t, server.URL,
		`{"command":"tag write 1 2.5","role":"Admin","user":"admin","twoManVerified":true,
		  "supervisorUser":"admin","supervisorToken":"Admin-Pass-2026"}`, operator)
	if resp.StatusCode != http.StatusForbidden || env.Code != "RBAC_PERMISSION_DENIED" {
		t.Fatalf("operator write = %d/%s", resp.StatusCode, env.Code)
	}
	resp, env = consolePost(t, server.URL, `{"command":"system reboot"}`, operator)
	if resp.StatusCode != http.StatusForbidden || env.Code != "RBAC_PERMISSION_DENIED" {
		t.Fatalf("operator reboot = %d/%s", resp.StatusCode, env.Code)
	}
	product.mu.Lock()
	path = product.lastPath
	product.mu.Unlock()
	if path == "/api/v1/actor/set" {
		t.Fatalf("operator write reached the product")
	}

	records := auditRecords(t, server.URL, admin)
	found := false
	for _, r := range records {
		if r.Username == "operator" && r.Command == "tag write 1 2.5" &&
			r.Result == "denied" && r.ExecutionStatus == http.StatusForbidden {
			found = true
		}
	}
	if !found {
		t.Fatalf("operator write denial not audited: %+v", records)
	}
}

func TestConsoleHighRiskRequiresVerifiedSecondOperator(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	engineer := login(t, server.URL, "engineer", "Engineer-Pass-2026")
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")

	// No reviewer credential.
	resp, env := consolePost(t, server.URL, `{"command":"tag write 7 42"}`, engineer)
	if resp.StatusCode != http.StatusForbidden || env.Code != "TWO_MAN_REQUIRED" {
		t.Fatalf("no two-man = %d/%s", resp.StatusCode, env.Code)
	}
	// Self-review is rejected.
	resp, env = consolePost(t, server.URL,
		`{"command":"tag write 7 42","supervisorUser":"engineer","supervisorToken":"Engineer-Pass-2026"}`,
		engineer)
	if resp.StatusCode != http.StatusForbidden || env.Code != "SELF_REVIEW_DENIED" {
		t.Fatalf("self review = %d/%s", resp.StatusCode, env.Code)
	}
	// Forged/wrong credential is rejected.
	resp, env = consolePost(t, server.URL,
		`{"command":"tag write 7 42","supervisorUser":"admin","supervisorToken":"wrong-token"}`,
		engineer)
	if resp.StatusCode != http.StatusForbidden || env.Code != "SUPERVISOR_AUTH_FAILED" {
		t.Fatalf("forged review = %d/%s", resp.StatusCode, env.Code)
	}
	// A non-approver role cannot approve high-risk writes.
	resp, env = consolePost(t, server.URL,
		`{"command":"tag write 7 42","supervisorUser":"operator","supervisorToken":"Operator-Pass-2026"}`,
		engineer)
	if resp.StatusCode != http.StatusForbidden || env.Code != "SUPERVISOR_AUTH_FAILED" {
		t.Fatalf("operator review = %d/%s", resp.StatusCode, env.Code)
	}
	// None of the denied attempts reached the product.
	product.mu.Lock()
	path := product.lastPath
	product.mu.Unlock()
	if path == "/api/v1/actor/set" {
		t.Fatalf("denied high-risk command reached product")
	}

	// Valid second operator credential succeeds and is forwarded.
	resp, env = consolePost(t, server.URL,
		`{"command":"tag write 7 42","supervisorUser":"admin","supervisorToken":"Admin-Pass-2026"}`,
		engineer)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("verified two-man = %d/%s %s", resp.StatusCode, env.Code, env.Data)
	}
	product.mu.Lock()
	path = product.lastPath
	body := product.lastBody
	product.mu.Unlock()
	if path != "/api/v1/actor/set" || !strings.Contains(body, `"tag":7`) ||
		!strings.Contains(body, `"value":42`) {
		t.Fatalf("high-risk forwarded path=%q body=%q", path, body)
	}

	records := auditRecords(t, server.URL, admin)
	var approved *consoleAuditEntry
	for i := range records {
		if records[i].Command == "tag write 7 42" && records[i].Result == "success" {
			approved = &records[i]
		}
	}
	if approved == nil || !approved.TwoManVerified || approved.SupervisorUser != "admin" ||
		approved.Username != "engineer" || approved.Role != "Engineer" ||
		approved.ClientIP == "" || approved.TimestampNS == 0 || approved.ChecksumCRC32 == 0 {
		t.Fatalf("successful two-man audit wrong: %+v", approved)
	}
}

func TestConsoleAuditServerCRCAndPersistence(t *testing.T) {
	product := &fakeProduct{}
	auditPath := filepath.Join(t.TempDir(), "console-audit.jsonl")
	sock := newFakeUDS(t, product)
	wd, err := newWebd(config{uds: sock, listen: "127.0.0.1:0", insecureLoopback: true,
		auditLog: auditPath}, testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	server := httptest.NewServer(wd)
	t.Cleanup(server.Close)
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")
	operator := login(t, server.URL, "operator", "Operator-Pass-2026")

	resp, env := consolePost(t, server.URL, `{"command":"datahub stats"}`, admin)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("admin read = %d/%s", resp.StatusCode, env.Code)
	}
	// A forged CRC field in the request must not override the server seal.
	resp, env = consolePost(t, server.URL, `{"command":"datahub stats","crc32":"0xDEADBEEF"}`, admin)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("admin read forged crc = %d/%s", resp.StatusCode, env.Code)
	}
	records := auditRecords(t, server.URL, operator)
	if len(records) != 2 || records[0].ChecksumCRC32 == 0 || records[0].ChecksumCRC32 == 0xDEADBEEF {
		t.Fatalf("server audit records = %+v", records)
	}
	req := mustReqWithCookie(t, http.MethodGet, server.URL+"/api/v1/debug/cli/audit/verify", operator.cookie)
	resp, env = doJSON(t, req)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(env.Data), `"valid":true`) {
		t.Fatalf("audit verify = %d %s", resp.StatusCode, env.Data)
	}
	raw, err := os.ReadFile(auditPath)
	if err != nil || strings.Count(string(raw), "\n") != 2 {
		t.Fatalf("audit log file = %q err=%v", raw, err)
	}
	// Tampering with the stored record is detected by the server seal.
	wd.audit.mu.Lock()
	wd.audit.entries[0].Command = "tampered"
	wd.audit.mu.Unlock()
	req = mustReqWithCookie(t, http.MethodGet, server.URL+"/api/v1/debug/cli/audit/verify", operator.cookie)
	resp, env = doJSON(t, req)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(env.Data), `"tampered":1`) ||
		!strings.Contains(string(env.Data), `"valid":false`) {
		t.Fatalf("tampered audit verify = %d %s", resp.StatusCode, env.Data)
	}
}

func TestConsoleUnknownCommandAndCSRF(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")

	resp, env := consolePost(t, server.URL, `{"command":"rm -rf /"}`, admin)
	if resp.StatusCode != http.StatusBadRequest || env.Code != "UNKNOWN_COMMAND" {
		t.Fatalf("unknown command = %d/%s", resp.StatusCode, env.Code)
	}
	// CSRF is enforced by the shared mutation gate before the console handler.
	body := `{"command":"datahub stats"}`
	resp, env = mutationWithBody(t, server.URL, "/api/v1/debug/cli/exec", "", server.URL, admin.cookie, body)
	if resp.StatusCode != http.StatusForbidden || env.Code != "CSRF_FAILED" {
		t.Fatalf("console csrf = %d/%s", resp.StatusCode, env.Code)
	}
}
