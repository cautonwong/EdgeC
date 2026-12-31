package main

import (
	"encoding/json"
	"fmt"
	"hash/crc32"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func newAuditTestServer(t *testing.T, product *fakeProduct, auditPath string) (*webd, *httptest.Server) {
	t.Helper()
	sock := newFakeUDS(t, product)
	wd, err := newWebd(config{uds: sock, listen: "127.0.0.1:0", insecureLoopback: true,
		auditLog: auditPath}, testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	server := httptest.NewServer(wd)
	t.Cleanup(server.Close)
	return wd, server
}

func TestConsoleAuditMemoryWindowBound(t *testing.T) {
	store, err := newConsoleAuditStore("", false)
	if err != nil {
		t.Fatal(err)
	}
	total := consoleAuditMemoryMax + 7
	for i := 0; i < total; i++ {
		if _, err := store.record(consoleAuditEntry{
			Username: "admin", Role: "Admin", Command: fmt.Sprintf("cmd %d", i), Result: "success",
		}); err != nil {
			t.Fatalf("record %d: %v", i, err)
		}
	}
	entries := store.list()
	if len(entries) != consoleAuditMemoryMax {
		t.Fatalf("in-memory entries = %d, want %d", len(entries), consoleAuditMemoryMax)
	}
	wantFirst := uint64(total - consoleAuditMemoryMax + 1)
	if entries[0].ID != wantFirst || entries[len(entries)-1].ID != uint64(total) {
		t.Fatalf("window IDs = [%d..%d], want [%d..%d]",
			entries[0].ID, entries[len(entries)-1].ID, wantFirst, total)
	}
	valid, tampered := store.verify()
	if valid != consoleAuditMemoryMax || tampered != 0 {
		t.Fatalf("verify after eviction = valid=%d tampered=%d", valid, tampered)
	}

	// Truncation must not disable tamper detection for the retained window.
	store.mu.Lock()
	store.entries[0].Command = "tampered"
	store.mu.Unlock()
	valid, tampered = store.verify()
	if valid != consoleAuditMemoryMax-1 || tampered != 1 {
		t.Fatalf("verify after tamper = valid=%d tampered=%d", valid, tampered)
	}
}

func TestConsoleAuditFailedWriteKeepsMemoryDiskAligned(t *testing.T) {
	path := filepath.Join(t.TempDir(), "console-audit.jsonl")
	store, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	first, err := store.record(consoleAuditEntry{
		Username: "admin", Role: "Admin", Command: "datahub stats", Result: "success",
	})
	if err != nil {
		t.Fatal(err)
	}
	store.mu.Lock()
	if err := store.file.Close(); err != nil {
		store.mu.Unlock()
		t.Fatal(err)
	}
	store.mu.Unlock()

	if _, err := store.record(consoleAuditEntry{
		Username: "admin", Role: "Admin", Command: "datahub dump", Result: "success",
	}); err == nil {
		t.Fatal("record succeeded after the audit file was closed")
	}
	entries := store.list()
	if len(entries) != 1 || entries[0].ID != first.ID {
		t.Fatalf("memory diverged after failed write: %+v", entries)
	}
	store.mu.Lock()
	nextID := store.nextID
	head := store.chainHead
	store.mu.Unlock()
	if nextID != first.ID || head != first.ChecksumCRC32 {
		t.Fatalf("chain state advanced on failure: nextID=%d head=%08X", nextID, head)
	}
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if n := strings.Count(string(raw), "\n"); n != 1 {
		t.Fatalf("disk records = %d, want 1", n)
	}
	valid, tampered := store.verify()
	if valid != 1 || tampered != 0 {
		t.Fatalf("verify after rollback = valid=%d tampered=%d", valid, tampered)
	}
}

func TestConsoleObserverDeniedDoesNotPersistToDisk(t *testing.T) {
	product := &fakeProduct{}
	auditPath := filepath.Join(t.TempDir(), "console-audit.jsonl")
	_, server := newAuditTestServer(t, product, auditPath)
	viewer := login(t, server.URL, "viewer", "Viewer-Pass-2026")
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")

	for i := 0; i < 25; i++ {
		resp, env := consolePost(t, server.URL, `{"command":"datahub stats"}`, viewer)
		if resp.StatusCode != http.StatusForbidden || env.Code != "CONSOLE_FORBIDDEN" {
			t.Fatalf("observer denial %d = %d/%s", i, resp.StatusCode, env.Code)
		}
	}
	raw, err := os.ReadFile(auditPath)
	if err != nil {
		t.Fatal(err)
	}
	if len(raw) != 0 {
		t.Fatalf("observer denials wrote %d bytes to disk: %q", len(raw), raw)
	}
	records := auditRecords(t, server.URL, admin)
	if len(records) != 25 {
		t.Fatalf("in-memory observer denials = %d, want 25", len(records))
	}
	if records[len(records)-1].Username != "viewer" || records[len(records)-1].Role != "Observer" ||
		records[len(records)-1].Result != "denied" {
		t.Fatalf("observer denial missing from memory window: %+v", records[len(records)-1])
	}
	valid, tampered := getAuditVerify(t, server.URL, admin)
	if !valid || tampered != 0 {
		t.Fatalf("verify with ephemeral observer records = valid=%v tampered=%d", valid, tampered)
	}
}

func getAuditVerify(t *testing.T, base string, s loggedIn) (bool, int) {
	t.Helper()
	req := mustReqWithCookie(t, http.MethodGet, base+"/api/v1/debug/cli/audit/verify", s.cookie)
	resp, env := doJSON(t, req)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("audit verify = %d/%s", resp.StatusCode, env.Code)
	}
	var payload struct {
		Valid    bool `json:"valid"`
		Tampered int  `json:"tampered"`
	}
	if err := json.Unmarshal(env.Data, &payload); err != nil {
		t.Fatal(err)
	}
	return payload.Valid, payload.Tampered
}

func TestConsoleAuditFailurePreventsHighRiskExecution(t *testing.T) {
	product := &fakeProduct{}
	auditPath := filepath.Join(t.TempDir(), "console-audit.jsonl")
	wd, server := newAuditTestServer(t, product, auditPath)
	engineer := login(t, server.URL, "engineer", "Engineer-Pass-2026")
	_ = login(t, server.URL, "admin", "Admin-Pass-2026")

	// Inject a durable-audit failure: the pending record cannot be written.
	wd.audit.mu.Lock()
	if err := wd.audit.file.Close(); err != nil {
		wd.audit.mu.Unlock()
		t.Fatal(err)
	}
	wd.audit.mu.Unlock()

	resp, env := consolePost(t, server.URL,
		`{"command":"tag write 7 42","supervisorUser":"admin","supervisorToken":"Admin-Pass-2026"}`,
		engineer)
	if resp.StatusCode != http.StatusInternalServerError || env.Code != "AUDIT_FAILED" {
		t.Fatalf("audit failure response = %d/%s", resp.StatusCode, env.Code)
	}
	product.mu.Lock()
	path := product.lastPath
	product.mu.Unlock()
	if path == "/api/v1/actor/set" {
		t.Fatal("high-risk command executed despite pending audit failure")
	}
}

func TestConsoleHighRiskPendingAuditWrittenBeforeExecution(t *testing.T) {
	product := &fakeProduct{}
	auditPath := filepath.Join(t.TempDir(), "console-audit.jsonl")
	_, server := newAuditTestServer(t, product, auditPath)
	engineer := login(t, server.URL, "engineer", "Engineer-Pass-2026")
	admin := login(t, server.URL, "admin", "Admin-Pass-2026")

	resp, env := consolePost(t, server.URL,
		`{"command":"tag write 7 42","supervisorUser":"admin","supervisorToken":"Admin-Pass-2026"}`,
		engineer)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("high-risk exec = %d/%s %s", resp.StatusCode, env.Code, env.Data)
	}
	raw, err := os.ReadFile(auditPath)
	if err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(strings.TrimSpace(string(raw)), "\n")
	if len(lines) != 2 {
		t.Fatalf("high-risk audit records = %d, want pending+result (2)", len(lines))
	}
	var pending, result consoleAuditEntry
	if err := json.Unmarshal([]byte(lines[0]), &pending); err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal([]byte(lines[1]), &result); err != nil {
		t.Fatal(err)
	}
	if pending.Result != "pending" || !pending.TwoManVerified || pending.SupervisorUser != "admin" {
		t.Fatalf("pending record wrong: %+v", pending)
	}
	if result.Result != "success" || result.ID != pending.ID+1 || result.PrevHash != pending.ChecksumCRC32 {
		t.Fatalf("result record wrong: pending=%+v result=%+v", pending, result)
	}
	if valid, tampered := getAuditVerify(t, server.URL, admin); !valid || tampered != 0 {
		t.Fatalf("verify after high-risk exec = valid=%v tampered=%d", valid, tampered)
	}
}

func TestConsoleSupervisorRateLimitAndGate(t *testing.T) {
	product := &fakeProduct{}
	_, server := newTestWebd(t, product)
	engineer := login(t, server.URL, "engineer", "Engineer-Pass-2026")
	_ = login(t, server.URL, "admin", "Admin-Pass-2026")

	for i := 0; i < loginAttempts; i++ {
		resp, env := consolePost(t, server.URL,
			`{"command":"tag write 7 42","supervisorUser":"admin","supervisorToken":"wrong-token"}`,
			engineer)
		if resp.StatusCode != http.StatusForbidden || env.Code != "SUPERVISOR_AUTH_FAILED" {
			t.Fatalf("failed supervisor attempt %d = %d/%s", i, resp.StatusCode, env.Code)
		}
	}
	// Locked out even with the correct supervisor token.
	resp, env := consolePost(t, server.URL,
		`{"command":"tag write 7 42","supervisorUser":"admin","supervisorToken":"Admin-Pass-2026"}`,
		engineer)
	if resp.StatusCode != http.StatusTooManyRequests || env.Code != "SUPERVISOR_RATE_LIMITED" {
		t.Fatalf("locked supervisor verify = %d/%s", resp.StatusCode, env.Code)
	}

	// The shared login concurrency gate makes supervisor verification fail
	// fast when saturated.
	wd, err := newWebd(config{uds: "/nonexistent", insecureLoopback: true}, testAuthStore(t))
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < loginConcurrency; i++ {
		wd.loginGate <- struct{}{}
	}
	s := &session{Username: "engineer", Role: "engineer"}
	code, _, ok := wd.verifyConsoleSupervisor(s, "admin", "Admin-Pass-2026")
	if ok || code != "SUPERVISOR_BUSY" {
		t.Fatalf("busy supervisor verify = code=%q ok=%v, want SUPERVISOR_BUSY", code, ok)
	}
	for i := 0; i < loginConcurrency; i++ {
		<-wd.loginGate
	}
}

func TestConsoleAuditRestartReplay(t *testing.T) {
	path := filepath.Join(t.TempDir(), "console-audit.jsonl")
	store, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	var last consoleAuditEntry
	for i := 0; i < 3; i++ {
		last, err = store.record(consoleAuditEntry{
			Username: "admin", Role: "Admin", Command: fmt.Sprintf("cmd %d", i), Result: "success",
		})
		if err != nil {
			t.Fatal(err)
		}
	}
	if err := store.close(); err != nil {
		t.Fatal(err)
	}

	reopened, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	defer reopened.close()
	entries := reopened.list()
	if len(entries) != 3 || entries[0].ID != 1 || entries[2].ID != 3 {
		t.Fatalf("replayed entries = %+v", entries)
	}
	reopened.mu.Lock()
	nextID := reopened.nextID
	head := reopened.chainHead
	reopened.mu.Unlock()
	if nextID != 3 || head != last.ChecksumCRC32 {
		t.Fatalf("replayed state nextID=%d head=%08X, want 3/%08X", nextID, head, last.ChecksumCRC32)
	}
	if valid, tampered := reopened.verify(); valid != 3 || tampered != 0 {
		t.Fatalf("replayed verify = valid=%d tampered=%d", valid, tampered)
	}
	next, err := reopened.record(consoleAuditEntry{
		Username: "admin", Role: "Admin", Command: "after restart", Result: "success",
	})
	if err != nil {
		t.Fatal(err)
	}
	if next.ID != 4 || next.PrevHash != last.ChecksumCRC32 {
		t.Fatalf("post-restart record = id=%d prev=%08X", next.ID, next.PrevHash)
	}
	if valid, tampered := reopened.verify(); valid != 4 || tampered != 0 {
		t.Fatalf("verify after restart append = valid=%d tampered=%d", valid, tampered)
	}
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if n := strings.Count(string(raw), "\n"); n != 4 {
		t.Fatalf("disk records after restart = %d, want 4", n)
	}
}

func TestConsoleAuditReplayWindowBound(t *testing.T) {
	path := filepath.Join(t.TempDir(), "console-audit.jsonl")
	builder, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	total := consoleAuditMemoryMax + 5
	for i := 0; i < total; i++ {
		if _, err := builder.record(consoleAuditEntry{
			Username: "admin", Role: "Admin", Command: fmt.Sprintf("cmd %d", i), Result: "success",
		}); err != nil {
			t.Fatal(err)
		}
	}
	if err := builder.close(); err != nil {
		t.Fatal(err)
	}
	store, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	defer store.close()
	entries := store.list()
	if len(entries) != consoleAuditMemoryMax {
		t.Fatalf("replayed window = %d, want %d", len(entries), consoleAuditMemoryMax)
	}
	wantFirst := uint64(total - consoleAuditMemoryMax + 1)
	if entries[0].ID != wantFirst || entries[len(entries)-1].ID != uint64(total) {
		t.Fatalf("replayed window IDs = [%d..%d], want [%d..%d]",
			entries[0].ID, entries[len(entries)-1].ID, wantFirst, total)
	}
	if valid, tampered := store.verify(); valid != consoleAuditMemoryMax || tampered != 0 {
		t.Fatalf("replayed window verify = valid=%d tampered=%d", valid, tampered)
	}
	next, err := store.record(consoleAuditEntry{
		Username: "admin", Role: "Admin", Command: "after window", Result: "success",
	})
	if err != nil {
		t.Fatal(err)
	}
	if next.ID != uint64(total+1) {
		t.Fatalf("post-window record id = %d, want %d", next.ID, total+1)
	}
	if valid, tampered := store.verify(); valid != consoleAuditMemoryMax || tampered != 0 {
		t.Fatalf("post-window verify = valid=%d tampered=%d", valid, tampered)
	}
}

func createAuditFile(t *testing.T, path string, records int) []string {
	t.Helper()
	store, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < records; i++ {
		if _, err := store.record(consoleAuditEntry{
			Username: "admin", Role: "Admin", Command: fmt.Sprintf("cmd %d", i), Result: "success",
		}); err != nil {
			t.Fatal(err)
		}
	}
	if err := store.close(); err != nil {
		t.Fatal(err)
	}
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return strings.Split(strings.TrimSpace(string(raw)), "\n")
}

func TestConsoleAuditTamperedHistoryDetected(t *testing.T) {
	t.Run("modified field", func(t *testing.T) {
		path := filepath.Join(t.TempDir(), "audit.jsonl")
		lines := createAuditFile(t, path, 3)
		var e consoleAuditEntry
		if err := json.Unmarshal([]byte(lines[1]), &e); err != nil {
			t.Fatal(err)
		}
		e.Command = "tampered"
		raw, err := json.Marshal(e)
		if err != nil {
			t.Fatal(err)
		}
		lines[1] = string(raw)
		if err := os.WriteFile(path, []byte(strings.Join(lines, "\n")+"\n"), 0o600); err != nil {
			t.Fatal(err)
		}
		store, err := newConsoleAuditStore(path, true)
		if err != nil {
			t.Fatal(err)
		}
		defer store.close()
		if _, tampered := store.verify(); tampered == 0 {
			t.Fatal("modified history record was not detected")
		}
		if store.historyError() == "" {
			t.Fatal("modified history did not surface a history error")
		}
		next, err := store.record(consoleAuditEntry{
			Username: "admin", Role: "Admin", Command: "next", Result: "success",
		})
		if err != nil {
			t.Fatal(err)
		}
		if next.ID != 4 {
			t.Fatalf("next id after tampered replay = %d, want 4 (no reuse)", next.ID)
		}
	})

	t.Run("deleted middle record", func(t *testing.T) {
		path := filepath.Join(t.TempDir(), "audit.jsonl")
		lines := createAuditFile(t, path, 3)
		trimmed := []string{lines[0], lines[2]}
		if err := os.WriteFile(path, []byte(strings.Join(trimmed, "\n")+"\n"), 0o600); err != nil {
			t.Fatal(err)
		}
		store, err := newConsoleAuditStore(path, true)
		if err != nil {
			t.Fatal(err)
		}
		defer store.close()
		if valid, tampered := store.verify(); valid != 1 || tampered != 1 {
			t.Fatalf("deleted record not detected: valid=%d tampered=%d", valid, tampered)
		}
		if store.historyError() == "" {
			t.Fatal("deleted history record did not surface a history error")
		}
	})

	t.Run("malformed middle line", func(t *testing.T) {
		path := filepath.Join(t.TempDir(), "audit.jsonl")
		lines := createAuditFile(t, path, 3)
		lines[1] = `{"id":2,"broken":`
		if err := os.WriteFile(path, []byte(strings.Join(lines, "\n")+"\n"), 0o600); err != nil {
			t.Fatal(err)
		}
		store, err := newConsoleAuditStore(path, true)
		if err != nil {
			t.Fatal(err)
		}
		defer store.close()
		if _, tampered := store.verify(); tampered == 0 {
			t.Fatal("malformed history line was not detected")
		}
		if store.historyError() == "" {
			t.Fatal("malformed history line did not surface a history error")
		}
	})

	t.Run("torn trailing line truncated", func(t *testing.T) {
		path := filepath.Join(t.TempDir(), "audit.jsonl")
		_ = createAuditFile(t, path, 2)
		before, err := os.Stat(path)
		if err != nil {
			t.Fatal(err)
		}
		f, err := os.OpenFile(path, os.O_APPEND|os.O_WRONLY, 0o600)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := f.WriteString(`{"id":3,"command":"torn`); err != nil {
			t.Fatal(err)
		}
		if err := f.Close(); err != nil {
			t.Fatal(err)
		}
		store, err := newConsoleAuditStore(path, true)
		if err != nil {
			t.Fatalf("torn trailing line bricked startup: %v", err)
		}
		defer store.close()
		if valid, tampered := store.verify(); valid != 2 || tampered != 0 {
			t.Fatalf("verify after torn line = valid=%d tampered=%d", valid, tampered)
		}
		after, err := os.Stat(path)
		if err != nil {
			t.Fatal(err)
		}
		if after.Size() != before.Size() {
			t.Fatalf("torn tail not truncated: size=%d want %d", after.Size(), before.Size())
		}
		next, err := store.record(consoleAuditEntry{
			Username: "admin", Role: "Admin", Command: "clean", Result: "success",
		})
		if err != nil {
			t.Fatal(err)
		}
		if next.ID != 3 {
			t.Fatalf("next id after torn tail = %d, want 3", next.ID)
		}
		if valid, tampered := store.verify(); valid != 3 || tampered != 0 {
			t.Fatalf("verify after clean append = valid=%d tampered=%d", valid, tampered)
		}
	})

	t.Run("empty and fresh files", func(t *testing.T) {
		dir := t.TempDir()
		empty := filepath.Join(dir, "empty.jsonl")
		if err := os.WriteFile(empty, nil, 0o600); err != nil {
			t.Fatal(err)
		}
		store, err := newConsoleAuditStore(empty, true)
		if err != nil {
			t.Fatal(err)
		}
		if len(store.list()) != 0 || store.historyError() != "" {
			t.Fatalf("empty file state = %+v", store.list())
		}
		if _, err := store.record(consoleAuditEntry{
			Username: "admin", Role: "Admin", Command: "first", Result: "success",
		}); err != nil {
			t.Fatal(err)
		}
		if err := store.close(); err != nil {
			t.Fatal(err)
		}
		fresh := filepath.Join(dir, "fresh.jsonl")
		store2, err := newConsoleAuditStore(fresh, true)
		if err != nil {
			t.Fatal(err)
		}
		defer store2.close()
		if len(store2.list()) != 0 {
			t.Fatal("fresh file replay was not empty")
		}
	})
}

// legacyAuditEntry mirrors the pre-chain on-disk record: no prev_hash field.
// Tests build fixtures independently of production code so the old checksum
// formula is pinned here.
type legacyAuditEntry struct {
	ID              uint64 `json:"id"`
	TimestampNS     uint64 `json:"timestamp_ns"`
	Timestamp       string `json:"timestamp"`
	Username        string `json:"username"`
	Role            string `json:"role"`
	AccountRole     string `json:"account_role"`
	ClientIP        string `json:"client_ip"`
	Command         string `json:"command"`
	RiskLevel       string `json:"risk_level"`
	TwoManVerified  bool   `json:"two_man_verified"`
	SupervisorUser  string `json:"supervisor_user"`
	ExecutionStatus int    `json:"execution_status"`
	Result          string `json:"result"`
	ResponseSummary string `json:"response_summary"`
	ChecksumCRC32   uint32 `json:"crc32"`
}

func legacyAuditCRC(e legacyAuditEntry) uint32 {
	var b strings.Builder
	fmt.Fprintf(&b, "%d\x00%d\x00%s\x00%s\x00%s\x00%s\x00%s\x00%s\x00%t\x00%s\x00%d\x00%s\x00%s",
		e.ID, e.TimestampNS, e.Username, e.Role, e.AccountRole, e.ClientIP, e.Command,
		e.RiskLevel, e.TwoManVerified, e.SupervisorUser, e.ExecutionStatus, e.Result,
		e.ResponseSummary)
	return crc32.ChecksumIEEE([]byte(b.String()))
}

func makeLegacyAuditEntries(n int) []legacyAuditEntry {
	entries := make([]legacyAuditEntry, n)
	for i := range entries {
		e := legacyAuditEntry{
			ID:          uint64(i + 1),
			TimestampNS: uint64(1700000000000000000 + i),
			Timestamp:   "2026-01-01T00:00:00Z",
			Username:    "admin",
			Role:        "Admin",
			Command:     fmt.Sprintf("legacy cmd %d", i),
			Result:      "success",
		}
		e.ChecksumCRC32 = legacyAuditCRC(e)
		entries[i] = e
	}
	return entries
}

func writeLegacyAuditFile(t *testing.T, path string, entries []legacyAuditEntry) {
	t.Helper()
	lines := make([]string, len(entries))
	for i, e := range entries {
		raw, err := json.Marshal(e)
		if err != nil {
			t.Fatal(err)
		}
		lines[i] = string(raw)
	}
	if err := os.WriteFile(path, []byte(strings.Join(lines, "\n")+"\n"), 0o600); err != nil {
		t.Fatal(err)
	}
}

func TestConsoleAuditLegacyFileReplay(t *testing.T) {
	path := filepath.Join(t.TempDir(), "audit.jsonl")
	legacy := makeLegacyAuditEntries(3)
	writeLegacyAuditFile(t, path, legacy)

	store, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	entries := store.list()
	if len(entries) != 3 {
		t.Fatalf("replayed legacy entries = %d, want 3", len(entries))
	}
	for i, e := range entries {
		if !e.legacy {
			t.Fatalf("entry %d not marked legacy", i)
		}
	}
	store.mu.Lock()
	nextID, head := store.nextID, store.chainHead
	store.mu.Unlock()
	if nextID != 3 || head != legacy[2].ChecksumCRC32 {
		t.Fatalf("legacy replay state nextID=%d head=%08X, want 3/%08X",
			nextID, head, legacy[2].ChecksumCRC32)
	}
	if valid, tampered := store.verify(); valid != 3 || tampered != 0 {
		t.Fatalf("legacy replay verify = valid=%d tampered=%d", valid, tampered)
	}
	if errText := store.historyError(); errText != "" {
		t.Fatalf("legacy replay reported history error: %s", errText)
	}

	next, err := store.record(consoleAuditEntry{
		Username: "admin", Role: "Admin", Command: "post-upgrade", Result: "success",
	})
	if err != nil {
		t.Fatal(err)
	}
	if next.ID != 4 || next.PrevHash != legacy[2].ChecksumCRC32 {
		t.Fatalf("post-upgrade record id=%d prev=%08X, want 4/%08X",
			next.ID, next.PrevHash, legacy[2].ChecksumCRC32)
	}
	if valid, tampered := store.verify(); valid != 4 || tampered != 0 {
		t.Fatalf("verify after legacy append = valid=%d tampered=%d", valid, tampered)
	}
	if err := store.close(); err != nil {
		t.Fatal(err)
	}

	reopened, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	defer reopened.close()
	if valid, tampered := reopened.verify(); valid != 4 || tampered != 0 {
		t.Fatalf("mixed replay verify = valid=%d tampered=%d", valid, tampered)
	}
	if errText := reopened.historyError(); errText != "" {
		t.Fatalf("mixed replay reported history error: %s", errText)
	}
}

func TestConsoleAuditLegacyCorruptionDetected(t *testing.T) {
	path := filepath.Join(t.TempDir(), "audit.jsonl")
	legacy := makeLegacyAuditEntries(2)
	legacy[1].Command = "tampered"
	writeLegacyAuditFile(t, path, legacy)

	store, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	defer store.close()
	valid, tampered := store.verify()
	if valid != 1 || tampered != 1 {
		t.Fatalf("corrupted legacy verify = valid=%d tampered=%d, want 1/1", valid, tampered)
	}
	if store.historyError() == "" {
		t.Fatal("corrupted legacy record did not surface a history error")
	}
}

func TestConsoleAuditMixedLegacyAndNewFile(t *testing.T) {
	path := filepath.Join(t.TempDir(), "audit.jsonl")
	legacy := makeLegacyAuditEntries(3)
	writeLegacyAuditFile(t, path, legacy)

	store, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 2; i++ {
		if _, err := store.record(consoleAuditEntry{
			Username: "admin", Role: "Admin", Command: fmt.Sprintf("new cmd %d", i), Result: "success",
		}); err != nil {
			t.Fatal(err)
		}
	}
	if err := store.close(); err != nil {
		t.Fatal(err)
	}

	reopened, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	defer reopened.close()
	if valid, tampered := reopened.verify(); valid != 5 || tampered != 0 {
		t.Fatalf("mixed file verify = valid=%d tampered=%d, want 5/0", valid, tampered)
	}
	if errText := reopened.historyError(); errText != "" {
		t.Fatalf("mixed file reported history error: %s", errText)
	}
	if _, err := reopened.record(consoleAuditEntry{
		Username: "admin", Role: "Admin", Command: "after mixed", Result: "success",
	}); err != nil {
		t.Fatal(err)
	}
	if valid, tampered := reopened.verify(); valid != 6 || tampered != 0 {
		t.Fatalf("mixed file append verify = valid=%d tampered=%d, want 6/0", valid, tampered)
	}
}

func TestConsoleAuditMixedEvictionAnchor(t *testing.T) {
	t.Run("legacy evicted first", func(t *testing.T) {
		path := filepath.Join(t.TempDir(), "audit.jsonl")
		legacy := makeLegacyAuditEntries(consoleAuditMemoryMax + 5)
		writeLegacyAuditFile(t, path, legacy)
		store, err := newConsoleAuditStore(path, true)
		if err != nil {
			t.Fatal(err)
		}
		for i := 0; i < 10; i++ {
			if _, err := store.record(consoleAuditEntry{
				Username: "admin", Role: "Admin", Command: fmt.Sprintf("new %d", i), Result: "success",
			}); err != nil {
				t.Fatal(err)
			}
		}
		if valid, tampered := store.verify(); valid != consoleAuditMemoryMax || tampered != 0 {
			t.Fatalf("mixed eviction verify = valid=%d tampered=%d", valid, tampered)
		}
		if err := store.close(); err != nil {
			t.Fatal(err)
		}
		reopened, err := newConsoleAuditStore(path, true)
		if err != nil {
			t.Fatal(err)
		}
		defer reopened.close()
		if valid, tampered := reopened.verify(); valid != consoleAuditMemoryMax || tampered != 0 {
			t.Fatalf("mixed eviction replay verify = valid=%d tampered=%d", valid, tampered)
		}
	})

	t.Run("all legacy evicted", func(t *testing.T) {
		path := filepath.Join(t.TempDir(), "audit.jsonl")
		writeLegacyAuditFile(t, path, makeLegacyAuditEntries(5))
		store, err := newConsoleAuditStore(path, true)
		if err != nil {
			t.Fatal(err)
		}
		for i := 0; i < consoleAuditMemoryMax+5; i++ {
			if _, err := store.record(consoleAuditEntry{
				Username: "admin", Role: "Admin", Command: fmt.Sprintf("new %d", i), Result: "success",
			}); err != nil {
				t.Fatal(err)
			}
		}
		entries := store.list()
		if len(entries) != consoleAuditMemoryMax || entries[0].legacy {
			t.Fatalf("window head still legacy or wrong size: len=%d legacy=%v",
				len(entries), entries[0].legacy)
		}
		if valid, tampered := store.verify(); valid != consoleAuditMemoryMax || tampered != 0 {
			t.Fatalf("all-legacy-evicted verify = valid=%d tampered=%d", valid, tampered)
		}
		if err := store.close(); err != nil {
			t.Fatal(err)
		}
		reopened, err := newConsoleAuditStore(path, true)
		if err != nil {
			t.Fatal(err)
		}
		defer reopened.close()
		if valid, tampered := reopened.verify(); valid != consoleAuditMemoryMax || tampered != 0 {
			t.Fatalf("all-legacy-evicted replay verify = valid=%d tampered=%d", valid, tampered)
		}
	})
}

func TestConsoleAuditLegacyAfterChainedFlagged(t *testing.T) {
	path := filepath.Join(t.TempDir(), "audit.jsonl")
	store, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := store.record(consoleAuditEntry{
		Username: "admin", Role: "Admin", Command: "new first", Result: "success",
	}); err != nil {
		t.Fatal(err)
	}
	if err := store.close(); err != nil {
		t.Fatal(err)
	}
	forged := makeLegacyAuditEntries(1)[0]
	forged.ID = 2
	forged.Command = "downgraded"
	forged.ChecksumCRC32 = legacyAuditCRC(forged)
	raw, err := json.Marshal(forged)
	if err != nil {
		t.Fatal(err)
	}
	f, err := os.OpenFile(path, os.O_APPEND|os.O_WRONLY, 0o600)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := f.Write(append(raw, '\n')); err != nil {
		t.Fatal(err)
	}
	if err := f.Close(); err != nil {
		t.Fatal(err)
	}

	replayed, err := newConsoleAuditStore(path, true)
	if err != nil {
		t.Fatal(err)
	}
	defer replayed.close()
	if _, tampered := replayed.verify(); tampered == 0 {
		t.Fatal("legacy record after chained records was not flagged")
	}
	if replayed.historyError() == "" {
		t.Fatal("legacy record after chained records did not surface a history error")
	}
}
