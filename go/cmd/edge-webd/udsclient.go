package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"regexp"
	"strings"
	"time"
)

const (
	maxRequestBody     = 8 << 20
	maxProductResponse = 16 << 20
)

var errBodyTooLarge = errors.New("request body exceeds 8 MiB")

var actorPattern = regexp.MustCompile(`^[A-Za-z0-9._@-]{1,63}$`)

// sanitizeActor keeps the UDS actor header inside the ratified v1.0 contract.
func sanitizeActor(name string) string {
	if actorPattern.MatchString(name) {
		return name
	}
	return "local"
}

// udsClient speaks HTTP/1.1 to the C product over its management socket.
// One request per connection is enough; the C server answers Connection: close.
type udsClient struct {
	path string
	http *http.Client
}

func newUDSClient(path string) *udsClient {
	dialer := &net.Dialer{Timeout: 5 * time.Second}
	transport := &http.Transport{
		DialContext: func(ctx context.Context, _, _ string) (net.Conn, error) {
			return dialer.DialContext(ctx, "unix", path)
		},
		MaxIdleConns:    4,
		IdleConnTimeout: 30 * time.Second,
	}
	return &udsClient{path: path, http: &http.Client{Transport: transport, Timeout: 10 * time.Second}}
}

type udsEnvelope struct {
	Data      json.RawMessage `json:"data"`
	Code      string          `json:"code"`
	Message   string          `json:"message"`
	Details   json.RawMessage `json:"details"`
	RequestID string          `json:"request_id"`
}

// do returns the C product's HTTP status and decoded envelope. The request
// path keeps its query string so batch reads reach the product unchanged.
func (c *udsClient) do(ctx context.Context, method, path string, body []byte, requestID, actor string) (int, *udsEnvelope, error) {
	return c.doWithIdempotency(ctx, method, path, body, requestID, actor, "")
}

func (c *udsClient) doWithIdempotency(ctx context.Context, method, path string, body []byte, requestID, actor, idempotencyKey string) (int, *udsEnvelope, error) {
	req, err := http.NewRequestWithContext(ctx, method, "http://unix"+path, bytes.NewReader(body))
	if err != nil {
		return 0, nil, err
	}
	req.Header.Set("Content-Type", "application/json")
	if requestID != "" {
		req.Header.Set("X-Request-Id", requestID)
	}
	if actor != "" {
		req.Header.Set("X-Edge-Actor", actor)
	}
	if idempotencyKey != "" && len(idempotencyKey) <= 128 && sanitizeHeaderValue(idempotencyKey) {
		req.Header.Set("Idempotency-Key", idempotencyKey)
	}
	resp, err := c.http.Do(req)
	if err != nil {
		return 0, nil, err
	}
	defer resp.Body.Close()
	raw, err := io.ReadAll(io.LimitReader(resp.Body, maxProductResponse+1))
	if err != nil {
		return 0, nil, err
	}
	if len(raw) > maxProductResponse {
		return resp.StatusCode, nil, errors.New("uds response exceeds 16 MiB")
	}
	var env udsEnvelope
	if err := json.Unmarshal(raw, &env); err != nil {
		return resp.StatusCode, nil, fmt.Errorf("uds response is not an envelope: %w", err)
	}
	return resp.StatusCode, &env, nil
}

// sanitizeHeaderValue keeps a forwarded idempotency key on one printable line.
func sanitizeHeaderValue(value string) bool {
	for _, c := range value {
		if c < 0x20 || c > 0x7e {
			return false
		}
	}
	return true
}

// proxy passthrough keeps the product's data/code and replaces the request id.
func (w *webd) proxy(wr http.ResponseWriter, r *http.Request, path string, body []byte, actor string) {
	w.proxyWithIdempotency(wr, r, path, body, actor, "")
}

func (w *webd) proxyWithIdempotency(wr http.ResponseWriter, r *http.Request, path string, body []byte, actor, idempotencyKey string) {
	reqID := requestID(r)
	status, env, err := w.uds.doWithIdempotency(r.Context(), r.Method, path, body, reqID, actor, idempotencyKey)
	if err != nil {
		writeError(wr, r, http.StatusBadGateway, "UDS_UNAVAILABLE", err.Error())
		return
	}
	if env == nil {
		writeError(wr, r, http.StatusBadGateway, "UDS_BAD_RESPONSE", "empty management response")
		return
	}
	if status >= 200 && status < 300 && env.Code == "" {
		var data interface{}
		if len(env.Data) > 0 {
			if err := json.Unmarshal(env.Data, &data); err != nil {
				writeError(wr, r, http.StatusBadGateway, "UDS_BAD_RESPONSE", "invalid data")
				return
			}
		}
		writeOK(wr, r, data)
		return
	}
	code := strings.ToUpper(env.Code)
	if code == "" {
		code = "UDS_ERROR"
	}
	message := env.Message
	if message == "" {
		message = "management request failed"
	}
	if status < 400 || status > 599 {
		status = http.StatusBadRequest
	}
	writeError(wr, r, status, code, message)
}

func (w *webd) proxyHealth(wr http.ResponseWriter, r *http.Request) {
	w.proxy(wr, r, "/api/v1/health", nil, "")
}

func (w *webd) proxyPoints(wr http.ResponseWriter, r *http.Request) {
	handles := r.URL.Query()["handles"]
	if len(handles) != 1 || !validHandles(handles[0]) {
		writeError(wr, r, http.StatusBadRequest, "INVALID_HANDLES", "handles must be comma-separated ids")
		return
	}
	w.proxy(wr, r, "/api/v1/points/latest?handles="+handles[0], nil, "")
}

func (w *webd) proxyDevices(wr http.ResponseWriter, r *http.Request) {
	w.proxy(wr, r, "/api/v1/devices", nil, "")
}

// proxyAlarms forwards the alarm management contract unchanged; the C product
// owns the state machine, so the proxy only carries the path, query and body.
// The actor always comes from the session, never from the inbound request.
func (w *webd) proxyAlarms(wr http.ResponseWriter, r *http.Request, username string) {
	body, err := readBody(r)
	if err != nil {
		writeBodyError(wr, r, err)
		return
	}
	target := r.URL.Path
	if r.URL.RawQuery != "" {
		target += "?" + r.URL.RawQuery
	}
	w.proxy(wr, r, target, body, sanitizeActor(username))
}

func (w *webd) proxyApps(wr http.ResponseWriter, r *http.Request) {
	body, err := readBody(r)
	if err != nil {
		writeBodyError(wr, r, err)
		return
	}
	w.proxyWithIdempotency(wr, r, r.URL.Path, body, "", r.Header.Get("Idempotency-Key"))
}

func (w *webd) proxyAppAction(wr http.ResponseWriter, r *http.Request) {
	body, err := readBody(r)
	if err != nil {
		writeBodyError(wr, r, err)
		return
	}
	w.proxyWithIdempotency(wr, r, r.URL.Path, body, "", r.Header.Get("Idempotency-Key"))
}

func (w *webd) proxyControl(wr http.ResponseWriter, r *http.Request) {
	body, err := readBody(r)
	if err != nil {
		writeBodyError(wr, r, err)
		return
	}
	if w.uds.path == "" {
		writeError(wr, r, http.StatusBadGateway, "UDS_UNAVAILABLE", "no management socket")
		return
	}
	w.proxy(wr, r, "/api/v1/control", body, "")
}

func readBody(r *http.Request) ([]byte, error) {
	if r.Body == nil {
		return nil, nil
	}
	raw, err := io.ReadAll(io.LimitReader(r.Body, maxRequestBody+1))
	if err != nil {
		return nil, errors.New("body read failed")
	}
	if len(raw) > maxRequestBody {
		return nil, errBodyTooLarge
	}
	return raw, nil
}

func writeBodyError(wr http.ResponseWriter, r *http.Request, err error) {
	if errors.Is(err, errBodyTooLarge) {
		writeError(wr, r, http.StatusRequestEntityTooLarge, "PAYLOAD_TOO_LARGE", err.Error())
		return
	}
	writeError(wr, r, http.StatusBadRequest, "INVALID_BODY", err.Error())
}
