package main

import (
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
	ChecksumCRC32   uint32 `json:"crc32"`
}

type consoleAuditStore struct {
	mu      sync.Mutex
	entries []consoleAuditEntry
	nextID  uint64
	file    *os.File
}

func newConsoleAuditStore(path string, required bool) (*consoleAuditStore, error) {
	store := &consoleAuditStore{}
	if path == "" {
		return store, nil
	}
	f, err := os.OpenFile(path, os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0o600)
	if err != nil {
		if required {
			return nil, err
		}
		return store, nil
	}
	store.file = f
	return store, nil
}

func consoleAuditCRC(e *consoleAuditEntry) uint32 {
	var b strings.Builder
	fmt.Fprintf(&b, "%d\x00%d\x00%s\x00%s\x00%s\x00%s\x00%s\x00%s\x00%t\x00%s\x00%d\x00%s\x00%s",
		e.ID, e.TimestampNS, e.Username, e.Role, e.AccountRole, e.ClientIP, e.Command,
		e.RiskLevel, e.TwoManVerified, e.SupervisorUser, e.ExecutionStatus, e.Result,
		e.ResponseSummary)
	return crc32.ChecksumIEEE([]byte(b.String()))
}

func (a *consoleAuditStore) record(e consoleAuditEntry) (consoleAuditEntry, error) {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.nextID++
	e.ID = a.nextID
	if e.TimestampNS == 0 {
		e.TimestampNS = uint64(time.Now().UnixNano())
	}
	if e.Timestamp == "" {
		e.Timestamp = time.Unix(0, int64(e.TimestampNS)).UTC().Format(time.RFC3339Nano)
	}
	e.ChecksumCRC32 = consoleAuditCRC(&e)
	a.entries = append(a.entries, e)
	if a.file != nil {
		raw, err := json.Marshal(e)
		if err != nil {
			return e, err
		}
		raw = append(raw, '\n')
		if _, err := a.file.Write(raw); err != nil {
			return e, err
		}
		if err := a.file.Sync(); err != nil {
			return e, err
		}
	}
	return e, nil
}

func (a *consoleAuditStore) list() []consoleAuditEntry {
	a.mu.Lock()
	defer a.mu.Unlock()
	out := make([]consoleAuditEntry, len(a.entries))
	copy(out, a.entries)
	return out
}

func (a *consoleAuditStore) verify() (valid, tampered int) {
	a.mu.Lock()
	defer a.mu.Unlock()
	for i := range a.entries {
		if consoleAuditCRC(&a.entries[i]) == a.entries[i].ChecksumCRC32 {
			valid++
		} else {
			tampered++
		}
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
	sup, ok := w.store.user(user)
	if !ok {
		return "SUPERVISOR_AUTH_FAILED", "supervisor credentials rejected", false
	}
	if err := verifyPassword(sup.PasswordHash, token); err != nil {
		return "SUPERVISOR_AUTH_FAILED", "supervisor credentials rejected", false
	}
	_, supAllowed := consoleRole(sup.Role)
	if !supAllowed || (sup.Role != "engineer" && sup.Role != "admin") {
		return "SUPERVISOR_AUTH_FAILED", "supervisor role cannot approve high-risk commands", false
	}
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
		_, _ = w.consoleAudit(s, r, roleName, cmd, riskLow, false, "", http.StatusForbidden,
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
			if code == "" {
				code = "TWO_MAN_REQUIRED"
				msg = "high-risk command requires a second operator credential"
			}
			_, _ = w.consoleAudit(s, r, roleName, cmd, risk, false, "", http.StatusForbidden,
				"denied", msg)
			writeError(rw, r, http.StatusForbidden, code, msg)
			return
		}
		twoMan = true
		supervisor = msg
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
	writeOK(rw, r, map[string]interface{}{
		"valid":      tampered == 0,
		"validCount": valid,
		"tampered":   tampered,
	})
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
