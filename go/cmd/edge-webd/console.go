package main

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"hash/crc32"
	"io"
	"net"
	"net/http"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Console command risk levels mirror components/edge_mgmt/include/edgeos/console_rbac.h,
// but the decision is made here in the server from the authenticated session.
type consoleRisk int

const (
	riskLow consoleRisk = iota
	riskMedium
	riskHigh
	riskCritical
)

func (r consoleRisk) String() string {
	switch r {
	case riskMedium:
		return "medium"
	case riskHigh:
		return "high"
	case riskCritical:
		return "critical"
	default:
		return "low"
	}
}

const (
	consoleBodyLimit = 16 << 10
	consoleCmdLimit  = 512

	// consoleAuditMemoryMax bounds the in-memory audit window; the on-disk
	// .jsonl file remains the full history. Verification anchors the window
	// to the hash of the newest record evicted from memory.
	consoleAuditMemoryMax = 1000

	consoleSupervisorKeyPrefix        = "console_supervisor:"
	consoleSupervisorSessionKeyPrefix = "console_supervisor_session:"
)

type consoleRule struct {
	prefix string
	risk   consoleRisk
}

// Explicit catalog: anything not listed here is rejected (fail-closed) rather
// than falling through as low risk.
var consoleRules = []consoleRule{
	{"help", riskLow}, {"version", riskLow}, {"uptime", riskLow},
	{"datahub stats", riskLow}, {"datahub dump", riskLow},
	{"dds peers", riskLow}, {"dds qos", riskLow}, {"dds nodes", riskLow},
	{"mtt clock", riskLow}, {"mtt jitter", riskLow},
	{"drivers list", riskLow}, {"drivers poll", riskLow},
	{"streams dag", riskLow}, {"streams stats", riskLow},
	{"storage wal", riskLow}, {"storage snf", riskLow},
	{"metrics top", riskLow}, {"metrics openmetrics", riskLow}, {"metrics", riskLow},
	{"tag read", riskLow},
	{"audit", riskLow}, {"audit log", riskLow}, {"audit export", riskLow}, {"audit verify", riskLow},
	{"auth whoami", riskLow},
	{"system info", riskLow}, {"ping", riskLow}, {"top", riskLow}, {"ps", riskLow},
	{"pipeline start", riskMedium}, {"streams start", riskMedium},
	{"driver reload", riskMedium}, {"tag mock", riskMedium},
	{"tag write", riskHigh}, {"do write", riskHigh},
	{"relay trip", riskHigh}, {"relay close", riskHigh},
	{"breaker trip", riskHigh}, {"breaker close", riskHigh},
	{"pipeline stop", riskHigh}, {"streams stop", riskHigh},
	{"param apply", riskHigh}, {"param set", riskHigh},
	{"kill", riskHigh}, {"driver stop", riskHigh},
	{"reboot", riskCritical}, {"poweroff", riskCritical}, {"shutdown", riskCritical},
	{"system reboot", riskCritical}, {"system reset", riskCritical},
	{"wal format", riskCritical}, {"storage format", riskCritical}, {"flash erase", riskCritical},
}

func consoleNormalizeCommand(cmd string) string {
	fields := strings.Fields(cmd)
	return strings.ToLower(strings.Join(fields, " "))
}

func consoleHasPrefix(norm, prefix string) bool {
	return norm == prefix || strings.HasPrefix(norm, prefix+" ")
}

func classifyConsoleCommand(cmd string) (consoleRisk, bool) {
	norm := consoleNormalizeCommand(cmd)
	best := riskLow
	found := false
	for _, rule := range consoleRules {
		if consoleHasPrefix(norm, rule.prefix) {
			if !found || rule.risk > best {
				best = rule.risk
				found = true
			}
		}
	}
	return best, found
}

// consoleRole returns the canonical console role for a session role.
// Observer (viewer) has no console access at all; Operator is read-only.
func consoleRole(sessionRole string) (string, bool) {
	switch sessionRole {
	case "viewer":
		return "Observer", false
	case "operator":
		return "Operator", true
	case "engineer":
		return "Engineer", true
	case "admin":
		return "Admin", true
	default:
		return "Anonymous", false
	}
}

type consoleAuditEntry struct {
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
	PrevHash        uint32 `json:"prev_hash"`
	ChecksumCRC32   uint32 `json:"crc32"`

	// durable is false for in-memory-only records (denied Observer requests);
	// such records never enter the disk history, ID sequence or hash chain.
	durable bool
	// replayTampered marks a record whose on-disk CRC/chain check failed while
	// replaying; it is only needed if that record is later evicted from the
	// bounded window (retained records are re-checked by verify).
	replayTampered bool
	// legacy marks a pre-chain record replayed from an old log (no prev_hash):
	// it is validated with the legacy CRC formula and carries no chain link.
	legacy bool
}

// consoleAuditDiskRecord is the replay view of a log line. PrevHash is a
// pointer so its absence (a pre-chain legacy line) is distinguishable from a
// chained line whose PrevHash is legitimately 0.
type consoleAuditDiskRecord struct {
	consoleAuditEntry
	PrevHash *uint32 `json:"prev_hash"`
}

type consoleAuditStore struct {
	mu              sync.Mutex
	entries         []consoleAuditEntry
	nextID          uint64
	chainHead       uint32
	anchorHash      uint32
	file            *os.File
	historyErr      error
	historyTampered int
}

func newConsoleAuditStore(path string, required bool) (*consoleAuditStore, error) {
	store := &consoleAuditStore{}
	if path == "" {
		return store, nil
	}
	if err := store.replayFile(path); err != nil {
		if required {
			return nil, err
		}
		return &consoleAuditStore{}, nil
	}
	f, err := os.OpenFile(path, os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0o600)
	if err != nil {
		if required {
			return nil, err
		}
		return &consoleAuditStore{}, nil
	}
	store.file = f
	return store, nil
}

// replayFile restores nextID, the hash-chain head and the recent in-memory
// window from an existing .jsonl log. The whole on-disk chain is validated:
// a mid-file corruption or hash-chain break is recorded in historyErr so
// verification reports it instead of silently accepting a corrupt history.
// A trailing fragment without a terminating newline is an interrupted write
// (the writer only commits complete newline-terminated records); it is
// truncated so startup is not bricked by a torn last line.
func (a *consoleAuditStore) replayFile(path string) error {
	f, err := os.Open(path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return nil
		}
		return err
	}
	defer f.Close()
	var expectedPrev uint32
	var lastCRC uint32
	var seenChained bool
	// Stream the log through a bounded rolling window so a large history does
	// not allocate every record in memory.
	ring := make([]consoleAuditEntry, 0, consoleAuditMemoryMax)
	ringHead := 0
	var completeBytes int64
	reader := bufio.NewReader(f)
	for {
		line, readErr := reader.ReadBytes('\n')
		if len(line) == 0 {
			if readErr == nil || errors.Is(readErr, io.EOF) {
				break
			}
			return readErr
		}
		if line[len(line)-1] != '\n' {
			// Torn trailing line: the writer only commits complete
			// newline-terminated records. Drop the fragment and keep the
			// complete prefix so startup is not bricked.
			if err := os.Truncate(path, completeBytes); err != nil {
				return err
			}
			break
		}
		completeBytes += int64(len(line))
		line = line[:len(line)-1]
		if len(bytes.TrimSpace(line)) == 0 {
			if readErr != nil && !errors.Is(readErr, io.EOF) {
				return readErr
			}
			continue
		}
		var rec consoleAuditDiskRecord
		if err := json.Unmarshal(line, &rec); err != nil {
			a.historyTampered++
			a.historyErr = fmt.Errorf("audit history line corrupted: %w", err)
			if readErr != nil && !errors.Is(readErr, io.EOF) {
				return readErr
			}
			continue
		}
		e := rec.consoleAuditEntry
		e.durable = true
		if e.ID > a.nextID {
			a.nextID = e.ID
		}
		// Log format is monotonic: pre-chain legacy records first, then
		// chained records. A legacy record after chained ones is a downgrade
		// or forgery and is flagged even if its legacy CRC matches.
		var lineTampered bool
		if rec.PrevHash == nil {
			e.legacy = true
			lineTampered = seenChained || consoleAuditLegacyCRC(&e) != e.ChecksumCRC32
		} else {
			seenChained = true
			e.PrevHash = *rec.PrevHash
			lineTampered = consoleAuditCRC(&e) != e.ChecksumCRC32 || e.PrevHash != expectedPrev
		}
		if lineTampered {
			e.replayTampered = true
			a.historyErr = errors.New("audit history chain verification failed")
		}
		expectedPrev = e.ChecksumCRC32
		lastCRC = e.ChecksumCRC32
		if len(ring) < consoleAuditMemoryMax {
			ring = append(ring, e)
		} else {
			dropped := ring[ringHead]
			if dropped.replayTampered {
				a.historyTampered++
			}
			a.anchorHash = dropped.ChecksumCRC32
			ring[ringHead] = e
			ringHead = (ringHead + 1) % consoleAuditMemoryMax
		}
		if readErr != nil && !errors.Is(readErr, io.EOF) {
			return readErr
		}
	}
	a.chainHead = lastCRC
	if len(ring) < consoleAuditMemoryMax {
		a.entries = append([]consoleAuditEntry(nil), ring...)
	} else {
		a.entries = make([]consoleAuditEntry, 0, consoleAuditMemoryMax)
		a.entries = append(a.entries, ring[ringHead:]...)
		a.entries = append(a.entries, ring[:ringHead]...)
	}
	return nil
}

func consoleAuditCRC(e *consoleAuditEntry) uint32 {
	var b strings.Builder
	fmt.Fprintf(&b, "%d\x00%d\x00%d\x00%s\x00%s\x00%s\x00%s\x00%s\x00%s\x00%t\x00%s\x00%d\x00%s\x00%s",
		e.ID, e.PrevHash, e.TimestampNS, e.Username, e.Role, e.AccountRole, e.ClientIP, e.Command,
		e.RiskLevel, e.TwoManVerified, e.SupervisorUser, e.ExecutionStatus, e.Result,
		e.ResponseSummary)
	return crc32.ChecksumIEEE([]byte(b.String()))
}

// consoleAuditLegacyCRC is the pre-chain checksum formula (no PrevHash). It is
// kept only to validate records written before the hash chain was introduced.
func consoleAuditLegacyCRC(e *consoleAuditEntry) uint32 {
	var b strings.Builder
	fmt.Fprintf(&b, "%d\x00%d\x00%s\x00%s\x00%s\x00%s\x00%s\x00%s\x00%t\x00%s\x00%d\x00%s\x00%s",
		e.ID, e.TimestampNS, e.Username, e.Role, e.AccountRole, e.ClientIP, e.Command,
		e.RiskLevel, e.TwoManVerified, e.SupervisorUser, e.ExecutionStatus, e.Result,
		e.ResponseSummary)
	return crc32.ChecksumIEEE([]byte(b.String()))
}

// appendMemoryLocked appends to the bounded window, evicting the oldest
// records and moving the verification anchor to the newest evicted durable
// record's hash.
func (a *consoleAuditStore) appendMemoryLocked(e consoleAuditEntry) {
	a.entries = append(a.entries, e)
	if len(a.entries) > consoleAuditMemoryMax {
		drop := len(a.entries) - consoleAuditMemoryMax
		for i := 0; i < drop; i++ {
			if a.entries[i].durable {
				a.anchorHash = a.entries[i].ChecksumCRC32
			}
		}
		a.entries = append([]consoleAuditEntry(nil), a.entries[drop:]...)
	}
}

func (a *consoleAuditStore) record(e consoleAuditEntry) (consoleAuditEntry, error) {
	a.mu.Lock()
	defer a.mu.Unlock()
	e.ID = a.nextID + 1
	if e.TimestampNS == 0 {
		e.TimestampNS = uint64(time.Now().UnixNano())
	}
	if e.Timestamp == "" {
		e.Timestamp = time.Unix(0, int64(e.TimestampNS)).UTC().Format(time.RFC3339Nano)
	}
	e.PrevHash = a.chainHead
	e.durable = true
	e.ChecksumCRC32 = consoleAuditCRC(&e)
	if a.file != nil {
		raw, err := json.Marshal(e)
		if err != nil {
			return e, err
		}
		raw = append(raw, '\n')
		info, statErr := a.file.Stat()
		if statErr != nil {
			return e, statErr
		}
		offset := info.Size()
		n, writeErr := a.file.Write(raw)
		if writeErr == nil && n != len(raw) {
			writeErr = io.ErrShortWrite
		}
		if writeErr == nil {
			writeErr = a.file.Sync()
		}
		if writeErr != nil {
			// Roll back any partial append and keep nextID/chain head at the
			// last durable record so memory and disk never diverge.
			if truncErr := a.file.Truncate(offset); truncErr != nil {
				a.historyErr = fmt.Errorf("audit rollback truncate failed: %w", truncErr)
			} else {
				_ = a.file.Sync()
			}
			return e, writeErr
		}
	}
	a.nextID = e.ID
	a.chainHead = e.ChecksumCRC32
	a.appendMemoryLocked(e)
	return e, nil
}

// recordEphemeral stores a denied Observer request in the bounded in-memory
// window only. Persisting every denied Observer request would let a viewer
// account fsync-amplify the audit log; Observer has no console access, so
// the denial stays visible in memory without touching the durable chain.
func (a *consoleAuditStore) recordEphemeral(e consoleAuditEntry) consoleAuditEntry {
	a.mu.Lock()
	defer a.mu.Unlock()
	e.ID = 0
	if e.TimestampNS == 0 {
		e.TimestampNS = uint64(time.Now().UnixNano())
	}
	if e.Timestamp == "" {
		e.Timestamp = time.Unix(0, int64(e.TimestampNS)).UTC().Format(time.RFC3339Nano)
	}
	e.PrevHash = 0
	e.durable = false
	e.ChecksumCRC32 = consoleAuditCRC(&e)
	a.appendMemoryLocked(e)
	return e
}

func (a *consoleAuditStore) close() error {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.file == nil {
		return nil
	}
	err := a.file.Close()
	a.file = nil
	return err
}

func (a *consoleAuditStore) list() []consoleAuditEntry {
	a.mu.Lock()
	defer a.mu.Unlock()
	out := make([]consoleAuditEntry, len(a.entries))
	copy(out, a.entries)
	return out
}

func (a *consoleAuditStore) historyError() string {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.historyErr == nil {
		return ""
	}
	return a.historyErr.Error()
}

func (a *consoleAuditStore) verify() (valid, tampered int) {
	a.mu.Lock()
	defer a.mu.Unlock()
	prev := a.anchorHash
	seenChained := false
	for i := range a.entries {
		e := &a.entries[i]
		if !e.durable {
			if consoleAuditCRC(e) == e.ChecksumCRC32 {
				valid++
			} else {
				tampered++
			}
			continue
		}
		var ok bool
		if e.legacy {
			// Pre-chain records have no PrevHash link; only the legacy CRC
			// applies, and they must not follow chained records.
			ok = !seenChained && !e.replayTampered && consoleAuditLegacyCRC(e) == e.ChecksumCRC32
		} else {
			seenChained = true
			ok = !e.replayTampered && consoleAuditCRC(e) == e.ChecksumCRC32 && e.PrevHash == prev
		}
		if ok {
			valid++
		} else {
			tampered++
		}
		prev = e.ChecksumCRC32
	}
	tampered += a.historyTampered
	// A recorded history integrity failure (including a failed rollback
	// truncate) must never verify as clean.
	if tampered == 0 && a.historyErr != nil {
		tampered = 1
	}
	return valid, tampered
}

func (w *webd) consoleClientIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err == nil {
		return host
	}
	return r.RemoteAddr
}

func (w *webd) consoleAudit(s *session, r *http.Request, role, cmd string, risk consoleRisk,
	twoMan bool, supervisor string, status int, result, summary string) (consoleAuditEntry, error) {
	return w.audit.record(consoleAuditEntry{
		Username:        s.Username,
		Role:            role,
		AccountRole:     s.Role,
		ClientIP:        w.consoleClientIP(r),
		Command:         cmd,
		RiskLevel:       risk.String(),
		TwoManVerified:  twoMan,
		SupervisorUser:  supervisor,
		ExecutionStatus: status,
		Result:          result,
		ResponseSummary: summary,
	})
}

func (w *webd) consoleAuditEphemeral(s *session, r *http.Request, role, cmd string, risk consoleRisk,
	status int, result, summary string) consoleAuditEntry {
	return w.audit.recordEphemeral(consoleAuditEntry{
		Username:        s.Username,
		Role:            role,
		AccountRole:     s.Role,
		ClientIP:        w.consoleClientIP(r),
		Command:         cmd,
		RiskLevel:       risk.String(),
		ExecutionStatus: status,
		Result:          result,
		ResponseSummary: summary,
	})
}

type consoleExecRequest struct {
	Command         string `json:"command"`
	SupervisorUser  string `json:"supervisorUser"`
	SupervisorToken string `json:"supervisorToken"`
	Reason          string `json:"reason"`
	// snake_case aliases are accepted for non-browser callers.
	SupervisorUserSnake  string `json:"supervisor_user"`
	SupervisorTokenSnake string `json:"supervisor_token"`
}

func readConsoleBody(r *http.Request) ([]byte, error) {
	if r.Body == nil {
		return nil, errors.New("empty body")
	}
	raw, err := io.ReadAll(io.LimitReader(r.Body, consoleBodyLimit+1))
	if err != nil {
		return nil, err
	}
	if len(raw) > consoleBodyLimit {
		return nil, errors.New("body too large")
	}
	return raw, nil
}

func validConsoleCommandText(cmd string) bool {
	if cmd == "" || len(cmd) > consoleCmdLimit {
		return false
	}
	for _, c := range cmd {
		if c < 0x20 || c == 0x7f {
			return false
		}
	}
	return true
}

func (w *webd) verifyConsoleSupervisor(s *session, user, token string) (string, string, bool) {
	user = strings.TrimSpace(user)
	token = strings.TrimSpace(token)
	if user == "" || token == "" {
		return "", "", false
	}
	if strings.EqualFold(user, s.Username) {
		return "SELF_REVIEW_DENIED", "supervisor must be a different principal", false
	}
	supKey := consoleSupervisorKeyPrefix + strings.ToLower(user)
	sessionKey := consoleSupervisorSessionKeyPrefix + s.Username
	if w.loginRateLimited(supKey) || w.loginRateLimited(sessionKey) {
		return "SUPERVISOR_RATE_LIMITED", "too many failed supervisor verification attempts", false
	}
	// Share the login Argon2id concurrency gate; fail fast when saturated
	// rather than queueing unbounded password verification work.
	select {
	case w.loginGate <- struct{}{}:
		defer func() { <-w.loginGate }()
	default:
		return "SUPERVISOR_BUSY", "supervisor verification capacity exhausted", false
	}
	fail := func() (string, string, bool) {
		w.recordLoginFailure(supKey)
		w.recordLoginFailure(sessionKey)
		return "SUPERVISOR_AUTH_FAILED", "supervisor credentials rejected", false
	}
	sup, ok := w.store.user(user)
	if !ok {
		w.verifyDummy(token)
		return fail()
	}
	if err := verifyPassword(sup.PasswordHash, token); err != nil {
		return fail()
	}
	_, supAllowed := consoleRole(sup.Role)
	if !supAllowed || (sup.Role != "engineer" && sup.Role != "admin") {
		return fail()
	}
	w.clearLoginFailures(supKey)
	w.clearLoginFailures(sessionKey)
	return "", sup.Username, true
}

func (w *webd) handleConsoleExec(rw http.ResponseWriter, r *http.Request, s *session) {
	raw, err := readConsoleBody(r)
	if err != nil {
		writeError(rw, r, http.StatusBadRequest, "INVALID_REQUEST", err.Error())
		return
	}
	var req consoleExecRequest
	if err := json.Unmarshal(raw, &req); err != nil {
		writeError(rw, r, http.StatusBadRequest, "INVALID_REQUEST", "invalid JSON body")
		return
	}
	if req.SupervisorUser == "" {
		req.SupervisorUser = req.SupervisorUserSnake
	}
	if req.SupervisorToken == "" {
		req.SupervisorToken = req.SupervisorTokenSnake
	}
	cmd := strings.TrimSpace(req.Command)
	roleName, allowed := consoleRole(s.Role)
	if !allowed {
		// Observer denials are memory-only: no disk write/fsync per request.
		w.consoleAuditEphemeral(s, r, roleName, cmd, riskLow, http.StatusForbidden,
			"denied", "Observer role has no console access")
		writeError(rw, r, http.StatusForbidden, "CONSOLE_FORBIDDEN",
			"role "+s.Role+" has no access to the interactive console")
		return
	}
	if !validConsoleCommandText(cmd) {
		_, _ = w.consoleAudit(s, r, roleName, cmd, riskLow, false, "", http.StatusBadRequest,
			"denied", "invalid command")
		writeError(rw, r, http.StatusBadRequest, "INVALID_COMMAND", "command is required and bounded")
		return
	}
	risk, known := classifyConsoleCommand(cmd)
	if !known {
		_, _ = w.consoleAudit(s, r, roleName, cmd, riskLow, false, "", http.StatusBadRequest,
			"denied", "unknown command")
		writeError(rw, r, http.StatusBadRequest, "UNKNOWN_COMMAND", "command is not recognized")
		return
	}
	if s.Role == "operator" && risk >= riskMedium {
		_, _ = w.consoleAudit(s, r, roleName, cmd, risk, false, "", http.StatusForbidden,
			"denied", "Operator role restricted to read-only commands")
		writeError(rw, r, http.StatusForbidden, "RBAC_PERMISSION_DENIED",
			"Operator role is restricted to read-only diagnostic commands")
		return
	}
	twoMan := false
	supervisor := ""
	if risk >= riskHigh {
		code, msg, ok := w.verifyConsoleSupervisor(s, req.SupervisorUser, req.SupervisorToken)
		if !ok {
			status := http.StatusForbidden
			if code == "SUPERVISOR_BUSY" || code == "SUPERVISOR_RATE_LIMITED" {
				status = http.StatusTooManyRequests
			}
			if code == "" {
				code = "TWO_MAN_REQUIRED"
				msg = "high-risk command requires a second operator credential"
			}
			_, _ = w.consoleAudit(s, r, roleName, cmd, risk, false, "", status,
				"denied", msg)
			writeError(rw, r, status, code, msg)
			return
		}
		twoMan = true
		supervisor = msg
	}

	// High-risk commands are audited before execution: if the durable
	// pending/authorized record cannot be appended, the command must not run.
	if risk >= riskHigh {
		if _, auditErr := w.consoleAudit(s, r, roleName, cmd, risk, twoMan, supervisor, 0,
			"pending", "two-man authorized; awaiting execution"); auditErr != nil {
			writeError(rw, r, http.StatusInternalServerError, "AUDIT_FAILED", "audit record failed")
			return
		}
	}

	output, execStatus, code, msg := w.runConsoleCommand(r.Context(), s, cmd)
	if code != "" {
		_, auditErr := w.consoleAudit(s, r, roleName, cmd, risk, twoMan, supervisor, execStatus,
			"error", msg)
		if auditErr != nil {
			writeError(rw, r, http.StatusInternalServerError, "AUDIT_FAILED", "audit record failed")
			return
		}
		writeError(rw, r, execStatus, code, msg)
		return
	}
	auditEntry, auditErr := w.consoleAudit(s, r, roleName, cmd, risk, twoMan, supervisor, 0,
		"success", "executed")
	if auditErr != nil {
		writeError(rw, r, http.StatusInternalServerError, "AUDIT_FAILED", "audit record failed")
		return
	}
	writeOK(rw, r, map[string]interface{}{
		"output":      output,
		"risk":        risk.String(),
		"twoMan":      twoMan,
		"supervisor":  supervisor,
		"auditId":     auditEntry.ID,
		"auditCrc32":  auditEntry.ChecksumCRC32,
		"consoleRole": roleName,
	})
}

func (w *webd) handleConsoleCompletions(rw http.ResponseWriter, r *http.Request, s *session) {
	roleName, allowed := consoleRole(s.Role)
	if !allowed {
		writeError(rw, r, http.StatusForbidden, "CONSOLE_FORBIDDEN",
			"role "+s.Role+" has no access to the interactive console")
		return
	}
	prefix := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("prefix")))
	var out []string
	for _, rule := range consoleRules {
		if s.Role == "operator" && rule.risk > riskLow {
			continue
		}
		if strings.HasPrefix(rule.prefix, prefix) {
			out = append(out, rule.prefix)
		}
	}
	if out == nil {
		out = []string{}
	}
	writeOK(rw, r, map[string]interface{}{"completions": out, "consoleRole": roleName})
}

func (w *webd) handleConsoleAudit(rw http.ResponseWriter, r *http.Request, s *session) {
	roleName, allowed := consoleRole(s.Role)
	if !allowed {
		writeError(rw, r, http.StatusForbidden, "CONSOLE_FORBIDDEN",
			"role "+s.Role+" has no access to the interactive console")
		return
	}
	entries := w.audit.list()
	writeOK(rw, r, map[string]interface{}{
		"total":       len(entries),
		"records":     entries,
		"consoleRole": roleName,
	})
}

func (w *webd) handleConsoleAuditVerify(rw http.ResponseWriter, r *http.Request, s *session) {
	if _, allowed := consoleRole(s.Role); !allowed {
		writeError(rw, r, http.StatusForbidden, "CONSOLE_FORBIDDEN",
			"role "+s.Role+" has no access to the interactive console")
		return
	}
	valid, tampered := w.audit.verify()
	payload := map[string]interface{}{
		"valid":      tampered == 0,
		"validCount": valid,
		"tampered":   tampered,
	}
	if historyErr := w.audit.historyError(); historyErr != "" {
		payload["historyError"] = historyErr
	}
	writeOK(rw, r, payload)
}

func (w *webd) consoleProductGet(ctx context.Context, path, actor string) (string, int, string, string) {
	status, env, err := w.uds.do(ctx, http.MethodGet, path, nil, "", sanitizeActor(actor))
	if err != nil {
		return "", http.StatusBadGateway, "PRODUCT_UNAVAILABLE", err.Error()
	}
	if env == nil {
		return "", http.StatusBadGateway, "PRODUCT_UNAVAILABLE", "empty product response"
	}
	if status < 200 || status >= 300 || env.Code != "" {
		code := strings.ToUpper(env.Code)
		if code == "" {
			code = "PRODUCT_ERROR"
		}
		msg := env.Message
		if msg == "" {
			msg = "product rejected the command"
		}
		if status < 400 || status > 599 {
			status = http.StatusBadGateway
		}
		return "", status, code, msg
	}
	if len(env.Data) == 0 {
		return "", 0, "", ""
	}
	var pretty interface{}
	if err := json.Unmarshal(env.Data, &pretty); err == nil {
		if b, err := json.MarshalIndent(pretty, "", "  "); err == nil {
			return string(b), 0, "", ""
		}
	}
	return string(env.Data), 0, "", ""
}

func formatConsoleAuditLog(entries []consoleAuditEntry) string {
	if len(entries) == 0 {
		return "No console audit records."
	}
	var b strings.Builder
	b.WriteString("ID    TIME                       USER        ROLE       IP              STATUS 2-MAN CRC32       COMMAND\n")
	for _, e := range entries {
		fmt.Fprintf(&b, "%-5d %-26s %-11s %-10s %-15s %-6d %-5t %08X  %s\n",
			e.ID, e.Timestamp, e.Username, e.Role, e.ClientIP, e.ExecutionStatus,
			e.TwoManVerified, e.ChecksumCRC32, e.Command)
	}
	return b.String()
}

func (w *webd) runConsoleCommand(ctx context.Context, s *session, cmd string) (string, int, string, string) {
	norm := consoleNormalizeCommand(cmd)
	switch {
	case norm == "help":
		return fmt.Sprintf("Commands available to %s: %s", s.Role,
			"help, auth whoami, audit log, audit export, audit verify, datahub stats, "+
				"drivers list, streams dag, storage wal, metrics top, tag read <handle>, "+
				"tag write <handle> <value> (two-man), version, system info"), 0, "", ""
	case norm == "auth whoami":
		roleName, _ := consoleRole(s.Role)
		return fmt.Sprintf("Username:   %s\nRole:       %s\nAccountRole: %s", s.Username,
			roleName, s.Role), 0, "", ""
	case norm == "audit" || norm == "audit log":
		return formatConsoleAuditLog(w.audit.list()), 0, "", ""
	case norm == "audit export":
		raw, err := json.MarshalIndent(w.audit.list(), "", "  ")
		if err != nil {
			return "", http.StatusInternalServerError, "AUDIT_FAILED", "could not export audit"
		}
		return string(raw), 0, "", ""
	case norm == "audit verify":
		valid, tampered := w.audit.verify()
		return fmt.Sprintf("Records Scanned: %d\nTampered Count:  %d\nIntegrity Status: %s",
				valid+tampered, tampered, map[bool]string{true: "VALID", false: "TAMPERED"}[tampered == 0]),
			0, "", ""
	}
	fields := strings.Fields(norm)
	if len(fields) == 0 {
		return "", http.StatusBadRequest, "INVALID_COMMAND", "command is empty"
	}
	switch norm {
	case "version", "system info":
		return w.consoleProductGet(ctx, "/api/v1/system/info", s.Username)
	case "datahub stats", "datahub dump", "storage wal", "storage snf",
		"metrics", "metrics top", "metrics openmetrics":
		return w.consoleProductGet(ctx, "/api/v1/system/stats", s.Username)
	case "drivers list", "drivers poll":
		return w.consoleProductGet(ctx, "/api/v1/devices", s.Username)
	case "streams dag", "streams stats":
		return w.consoleProductGet(ctx, "/api/v1/stream/topology", s.Username)
	case "mtt clock", "mtt jitter":
		return w.consoleProductGet(ctx, "/api/v1/system/time", s.Username)
	case "uptime", "ping", "top", "ps":
		return w.consoleProductGet(ctx, "/api/v1/health", s.Username)
	}
	if len(fields) == 3 && fields[0] == "tag" && fields[1] == "read" {
		if _, err := strconv.ParseUint(fields[2], 10, 32); err != nil {
			return "", http.StatusBadRequest, "INVALID_ARGUMENT", "tag read requires a numeric handle"
		}
		return w.consoleProductGet(ctx, "/api/v1/points/latest?handles="+fields[2], s.Username)
	}
	if len(fields) == 4 && fields[0] == "tag" && fields[1] == "write" {
		handle, err := strconv.ParseUint(fields[2], 10, 32)
		if err != nil {
			return "", http.StatusBadRequest, "INVALID_ARGUMENT", "tag write requires a numeric handle"
		}
		value, err := strconv.ParseFloat(fields[3], 64)
		if err != nil {
			return "", http.StatusBadRequest, "INVALID_ARGUMENT", "tag write requires a numeric value"
		}
		body, _ := json.Marshal(map[string]interface{}{
			"dev_id": 0, "tag": handle, "value": value,
		})
		status, env, err := w.uds.do(ctx, http.MethodPost, "/api/v1/actor/set", body, "",
			sanitizeActor(s.Username))
		if err != nil {
			return "", http.StatusBadGateway, "PRODUCT_UNAVAILABLE", err.Error()
		}
		if status < 200 || status >= 300 || env == nil || env.Code != "" {
			code := "PRODUCT_ERROR"
			msg := "product rejected the command"
			if env != nil && env.Code != "" {
				code = strings.ToUpper(env.Code)
			}
			if env != nil && env.Message != "" {
				msg = env.Message
			}
			if status < 400 || status > 599 {
				status = http.StatusBadGateway
			}
			return "", status, code, msg
		}
		return "tag write committed", 0, "", ""
	}
	return "", http.StatusNotImplemented, "COMMAND_UNSUPPORTED",
		"command is recognized but has no wired product endpoint"
}
