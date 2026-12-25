// Package edgeappsdk is a thin client for the frozen EdgeC app host ABI v1.
//
// Wire format is one request/response per message: a 4-byte big-endian length
// prefix followed by UTF-8 JSON. See sdk/README.md for the contract.
package edgeappsdk

import (
	"bufio"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"reflect"
	"sync"
	"syscall"
)

// Error keeps the original host error code, including DENIED_* values.
type Error struct {
	Code string
}

func (e *Error) Error() string { return e.Code }

// Sample carries a decoded point value and its quality.
type Sample struct {
	Value    any
	Quality  string
	SourceTS uint64
}

// Exports are the three functions the app registers with the future app-host.
type Exports struct {
	Init    func()
	OnEvent func(event json.RawMessage)
	Stop    func()
}

const eventQueueCap = 16
const maxFrameBytes = 1 << 20

// Event is one host-to-app app_on_event request delivered in async mode.
type Event struct {
	ID   uint64
	Args json.RawMessage
}

type asyncResponse struct {
	payload []byte
	err     error
}

type Client struct {
	r          *bufio.Reader
	w          io.Writer
	rawRCloser io.Closer
	rawWCloser io.Closer
	writeMu    sync.Mutex
	mu         sync.Mutex
	nextID     uint64
	exports    Exports

	started    bool
	closed     bool
	done       chan struct{}
	doneOnce   sync.Once
	events     chan Event
	eventsOnce sync.Once
	readerDone chan struct{}
	pending    map[uint64]chan asyncResponse
	asyncErr   error
	asyncWG    sync.WaitGroup
}

func New(r io.Reader, w io.Writer) *Client {
	var readerCloser, writerCloser io.Closer
	if closer, ok := r.(io.Closer); ok {
		readerCloser = closer
	}
	if closer, ok := w.(io.Closer); ok {
		writerCloser = closer
	}
	return &Client{
		r:          bufio.NewReader(r),
		w:          w,
		rawRCloser: readerCloser,
		rawWCloser: writerCloser,
		nextID:     1,
		done:       make(chan struct{}),
		events:     make(chan Event, eventQueueCap),
		pending:    make(map[uint64]chan asyncResponse),
	}
}

func (c *Client) Events() <-chan Event {
	return c.events
}

func (c *Client) closeDone() {
	c.doneOnce.Do(func() { close(c.done) })
}

func (c *Client) closeEvents() {
	c.eventsOnce.Do(func() { close(c.events) })
}

// StartAsync starts the full-duplex reader goroutine. It is safe to call more
// than once; after Close it returns a transport error.
func (c *Client) StartAsync() error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return &Error{Code: "transport"}
	}
	if c.started {
		return nil
	}
	c.started = true
	c.readerDone = make(chan struct{})
	go c.readerLoop()
	return nil
}

func sameCloser(a, b io.Closer) bool {
	if a == nil || b == nil {
		return false
	}
	va, vb := reflect.ValueOf(a), reflect.ValueOf(b)
	if va.Type() != vb.Type() || !va.Type().Comparable() {
		return false
	}
	return a == b
}

// Close stops async mode, wakes pending callers and closes Events(). It is
// idempotent.
func (c *Client) Close() error {
	c.mu.Lock()
	if c.closed {
		rd := c.readerDone
		started := c.started
		c.mu.Unlock()
		if started && rd != nil {
			<-rd
			c.asyncWG.Wait()
		}
		return nil
	}
	c.closed = true
	started := c.started
	rd := c.readerDone
	c.mu.Unlock()
	c.closeDone()

	var closeErr error
	if c.rawRCloser != nil {
		if sc, ok := c.rawRCloser.(syscall.Conn); ok {
			if raw, err := sc.SyscallConn(); err == nil {
				_ = raw.Control(func(fd uintptr) {
					_ = syscall.Shutdown(int(fd), syscall.SHUT_RDWR)
				})
			}
		}
		closeErr = c.rawRCloser.Close()
	}
	if c.rawWCloser != nil && !sameCloser(c.rawRCloser, c.rawWCloser) {
		_ = c.rawWCloser.Close()
	}
	if started && rd != nil {
		<-rd
		c.asyncWG.Wait()
	} else {
		c.failPending(&Error{Code: "transport"})
		c.closeEvents()
	}
	return closeErr
}

func (c *Client) failPending(err error) {
	c.mu.Lock()
	pending := c.pending
	c.pending = make(map[uint64]chan asyncResponse)
	c.mu.Unlock()
	for _, ch := range pending {
		ch <- asyncResponse{err: err}
	}
}

func (c *Client) readerLoop() {
	defer close(c.readerDone)
	var loopErr error = &Error{Code: "transport"}
	for {
		payload, err := c.readFrame()
		if err != nil {
			loopErr = err
			break
		}
		var probe struct {
			ID   uint64          `json:"id"`
			Fn   string          `json:"fn"`
			Args json.RawMessage `json:"args"`
		}
		if err := json.Unmarshal(payload, &probe); err != nil {
			loopErr = &Error{Code: "protocol"}
			break
		}
		if probe.Fn != "" {
			if probe.Fn == "app_on_event" {
				select {
				case <-c.done:
					loopErr = &Error{Code: "transport"}
					goto cleanup
				default:
				}
				args := probe.Args
				if len(args) == 0 {
					args = json.RawMessage("{}")
				}
				ev := Event{ID: probe.ID, Args: args}
				select {
				case c.events <- ev:
				default:
					select {
					case <-c.events:
					default:
					}
					select {
					case c.events <- ev:
					default:
					}
				}
				if err := c.writeMessage(map[string]any{"id": probe.ID}); err != nil {
					loopErr = err
					break
				}
				continue
			}
			var request map[string]any
			if err := json.Unmarshal(payload, &request); err != nil {
				loopErr = &Error{Code: "protocol"}
				break
			}
			if probe.Fn == "app_init" || probe.Fn == "app_stop" {
				c.asyncWG.Add(1)
				go func(req map[string]any) {
					defer c.asyncWG.Done()
					_ = c.writeMessage(c.Dispatch(req))
				}(request)
				continue
			}
			if err := c.writeMessage(c.Dispatch(request)); err != nil {
				loopErr = err
				break
			}
			continue
		}
		c.mu.Lock()
		ch := c.pending[probe.ID]
		if ch != nil {
			delete(c.pending, probe.ID)
		}
		c.mu.Unlock()
		if ch != nil {
			select {
			case ch <- asyncResponse{payload: payload}:
			case <-c.done:
				loopErr = &Error{Code: "transport"}
				goto cleanup
			}
		}
	}
cleanup:
	c.mu.Lock()
	c.asyncErr = loopErr
	c.mu.Unlock()
	c.closeDone()
	c.failPending(loopErr)
	c.closeEvents()
}

func (c *Client) SetExports(exports Exports) {
	c.mu.Lock()
	c.exports = exports
	c.mu.Unlock()
}

// Dispatch handles one host-to-app request (app_init / app_on_event / app_stop)
// and returns the response message.
func (c *Client) Dispatch(request map[string]any) map[string]any {
	id := request["id"]
	fn, _ := request["fn"].(string)
	c.mu.Lock()
	exports := c.exports
	c.mu.Unlock()
	switch fn {
	case "hello":
		return map[string]any{"id": id, "ok": true, "result": map[string]any{"abi": ABIVersion}}
	case "app_init":
		if exports.Init != nil {
			exports.Init()
		}
	case "app_on_event":
		if exports.OnEvent != nil {
			event, err := json.Marshal(request["args"])
			if err != nil {
				return map[string]any{"id": id, "ok": false, "code": "protocol"}
			}
			exports.OnEvent(event)
		}
	case "app_stop":
		if exports.Stop != nil {
			exports.Stop()
		}
	default:
		return map[string]any{"id": id, "ok": false, "code": "not_found"}
	}
	return map[string]any{"id": id, "ok": true, "result": map[string]any{}}
}

func (c *Client) writeMessage(message any) error {
	body, err := json.Marshal(message)
	if err != nil {
		return err
	}
	if len(body) > maxFrameBytes {
		return &Error{Code: "protocol"}
	}
	var prefix [4]byte
	binary.BigEndian.PutUint32(prefix[:], uint32(len(body)))
	frame := make([]byte, 0, 4+len(body))
	frame = append(frame, prefix[:]...)
	frame = append(frame, body...)
	c.writeMu.Lock()
	defer c.writeMu.Unlock()
	for len(frame) > 0 {
		n, err := c.w.Write(frame)
		if err != nil {
			return err
		}
		if n <= 0 {
			return io.ErrShortWrite
		}
		frame = frame[n:]
	}
	return nil
}

func (c *Client) readFrame() ([]byte, error) {
	var prefix [4]byte
	if _, err := io.ReadFull(c.r, prefix[:]); err != nil {
		return nil, err
	}
	size := binary.BigEndian.Uint32(prefix[:])
	if size == 0 || size > maxFrameBytes {
		return nil, &Error{Code: "protocol"}
	}
	payload := make([]byte, size)
	if _, err := io.ReadFull(c.r, payload); err != nil {
		return nil, err
	}
	return payload, nil
}

func (c *Client) parseResponse(id uint64, payload []byte) (json.RawMessage, error) {
	var response struct {
		ID     uint64          `json:"id"`
		OK     bool            `json:"ok"`
		Result json.RawMessage `json:"result"`
		Code   string          `json:"code"`
	}
	if err := json.Unmarshal(payload, &response); err != nil {
		return nil, err
	}
	if response.ID != id {
		return nil, &Error{Code: "protocol"}
	}
	if !response.OK {
		return nil, &Error{Code: response.Code}
	}
	return response.Result, nil
}

func (c *Client) callAsync(fn string, args any) (json.RawMessage, error) {
	c.mu.Lock()
	if c.closed || !c.started {
		c.mu.Unlock()
		return nil, &Error{Code: "transport"}
	}
	id := c.nextID
	c.nextID++
	ch := make(chan asyncResponse, 1)
	c.pending[id] = ch
	c.mu.Unlock()
	if err := c.writeMessage(map[string]any{"id": id, "fn": fn, "args": args}); err != nil {
		c.mu.Lock()
		delete(c.pending, id)
		c.mu.Unlock()
		return nil, err
	}
	select {
	case res := <-ch:
		if res.err != nil {
			return nil, res.err
		}
		return c.parseResponse(id, res.payload)
	case <-c.done:
		select {
		case res := <-ch:
			if res.err != nil {
				return nil, res.err
			}
			return c.parseResponse(id, res.payload)
		default:
		}
		c.mu.Lock()
		delete(c.pending, id)
		err := c.asyncErr
		c.mu.Unlock()
		if err == nil {
			err = &Error{Code: "transport"}
		}
		return nil, err
	}
}

func (c *Client) call(fn string, args any) (json.RawMessage, error) {
	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return nil, &Error{Code: "transport"}
	}
	async := c.started
	if async {
		c.mu.Unlock()
		return c.callAsync(fn, args)
	}
	id := c.nextID
	c.nextID++
	c.mu.Unlock()
	if err := c.writeMessage(map[string]any{"id": id, "fn": fn, "args": args}); err != nil {
		return nil, err
	}
	var events []map[string]any
	for {
		payload, err := c.readFrame()
		if err != nil {
			return nil, err
		}
		var probe map[string]any
		if err := json.Unmarshal(payload, &probe); err != nil {
			return nil, err
		}
		// Host event ids and call ids are independent sequences; match by fn.
		if frameFn, _ := probe["fn"].(string); frameFn == "app_on_event" {
			if len(events) == eventQueueCap {
				events = events[1:]
			}
			events = append(events, probe)
			continue
		}
		var response struct {
			ID     uint64          `json:"id"`
			OK     bool            `json:"ok"`
			Result json.RawMessage `json:"result"`
			Code   string          `json:"code"`
		}
		if err := json.Unmarshal(payload, &response); err != nil {
			return nil, err
		}
		if response.ID != id {
			return nil, &Error{Code: "protocol"}
		}
		for _, event := range events {
			c.Dispatch(event)
			if err := c.writeMessage(map[string]any{"id": event["id"]}); err != nil {
				return nil, err
			}
		}
		if !response.OK {
			return nil, &Error{Code: response.Code}
		}
		return response.Result, nil
	}
}

func (c *Client) PointResolve(name string) (uint32, string, error) {
	raw, err := c.call(FnPointResolve, map[string]any{"name": name})
	if err != nil {
		return 0, "", err
	}
	var result struct {
		Handle uint32 `json:"handle"`
		Access string `json:"access"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return 0, "", &Error{Code: "protocol"}
	}
	return result.Handle, result.Access, nil
}

func (c *Client) PointRead(handle uint32) (Sample, error) {
	raw, err := c.call(FnPointRead, map[string]any{"handle": handle})
	if err != nil {
		return Sample{}, err
	}
	var wire struct {
		Value    map[string]json.RawMessage `json:"value"`
		Quality  string                     `json:"quality"`
		SourceTS uint64                     `json:"source_ts"`
	}
	if err := json.Unmarshal(raw, &wire); err != nil {
		return Sample{}, &Error{Code: "protocol"}
	}
	value, err := decodeValue(wire.Value)
	if err != nil {
		return Sample{}, err
	}
	return Sample{Value: value, Quality: wire.Quality, SourceTS: wire.SourceTS}, nil
}

func (c *Client) PointSubscribe(handle uint32, deadband float64, minIntervalMS, maxIntervalMS uint32) (uint32, error) {
	raw, err := c.call(FnPointSubscribe, map[string]any{
		"handle":          handle,
		"deadband":        deadband,
		"min_interval_ms": minIntervalMS,
		"max_interval_ms": maxIntervalMS,
	})
	if err != nil {
		return 0, err
	}
	var result struct {
		Subscription uint32 `json:"subscription"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return 0, &Error{Code: "protocol"}
	}
	return result.Subscription, nil
}

func (c *Client) PointPublish(handle uint32, sample Sample) error {
	value, err := encodeValue(sample.Value)
	if err != nil {
		return err
	}
	quality := sample.Quality
	if quality == "" {
		quality = "good"
	}
	_, err = c.call(FnPointPublish, map[string]any{
		"handle": handle,
		"sample": map[string]any{
			"value":     value,
			"quality":   quality,
			"source_ts": sample.SourceTS,
		},
	})
	return err
}

func (c *Client) Log(level, message string) error {
	_, err := c.call(FnLog, map[string]any{"level": level, "message": message})
	return err
}

func (c *Client) Now() (uint64, error) {
	raw, err := c.call(FnNow, map[string]any{})
	if err != nil {
		return 0, err
	}
	var result struct {
		NowMS uint64 `json:"now_ms"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return 0, &Error{Code: "protocol"}
	}
	return result.NowMS, nil
}

func decodeValue(encoded map[string]json.RawMessage) (any, error) {
	if raw, ok := encoded["float"]; ok {
		var value float64
		if err := json.Unmarshal(raw, &value); err != nil {
			return nil, &Error{Code: "protocol"}
		}
		return value, nil
	}
	if raw, ok := encoded["integer"]; ok {
		var value int64
		if err := json.Unmarshal(raw, &value); err != nil {
			return nil, &Error{Code: "protocol"}
		}
		return value, nil
	}
	if raw, ok := encoded["boolean"]; ok {
		var value bool
		if err := json.Unmarshal(raw, &value); err != nil {
			return nil, &Error{Code: "protocol"}
		}
		return value, nil
	}
	if raw, ok := encoded["text"]; ok {
		var value string
		if err := json.Unmarshal(raw, &value); err != nil {
			return nil, &Error{Code: "protocol"}
		}
		return value, nil
	}
	return nil, &Error{Code: "protocol"}
}

func encodeValue(value any) (map[string]any, error) {
	switch v := value.(type) {
	case bool:
		return map[string]any{"boolean": v}, nil
	case int:
		return map[string]any{"integer": v}, nil
	case int64:
		return map[string]any{"integer": v}, nil
	case float64:
		return map[string]any{"float": v}, nil
	case string:
		return map[string]any{"text": v}, nil
	}
	return nil, fmt.Errorf("unsupported point value %T", value)
}

// Call invokes any host function, including edgeos:app@2.0.0 host-v2 names,
// and returns the decoded JSON result.
func (c *Client) Call(fn string, args any) (any, error) {
	raw, err := c.call(fn, args)
	if err != nil {
		return nil, err
	}
	var out any
	if err := json.Unmarshal(raw, &out); err != nil {
		return nil, &Error{Code: "protocol"}
	}
	return out, nil
}

// edgeos:app@2.0.0 host-v2 methods (additive over frozen v1).
func (c *Client) PointPublishBatch(items []map[string]any) (uint32, error) {
	raw, err := c.call(FnPointPublishBatch, map[string]any{"items": items})
	if err != nil {
		return 0, err
	}
	var result struct {
		Count uint32 `json:"count"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return 0, &Error{Code: "protocol"}
	}
	return result.Count, nil
}

func (c *Client) HealthReport(status string, errorCount uint32, detail *string) error {
	var detailValue any
	if detail != nil {
		detailValue = *detail
	}
	_, err := c.call(FnHealthReport, map[string]any{
		"status":      status,
		"error_count": errorCount,
		"detail":      detailValue,
	})
	return err
}

func (c *Client) CommandAck(ack map[string]any) error {
	_, err := c.call(FnCommandAck, map[string]any{"ack": ack})
	return err
}

func (c *Client) CommandSubmit(handle uint32, value any, reqID string) (string, error) {
	encoded, err := encodeValue(value)
	if err != nil {
		return "", err
	}
	raw, err := c.call(FnCommandSubmit, map[string]any{
		"handle": handle,
		"value":  encoded,
		"req_id": reqID,
	})
	if err != nil {
		return "", err
	}
	var result struct {
		ReqID string `json:"req_id"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return "", &Error{Code: "protocol"}
	}
	return result.ReqID, nil
}

func (c *Client) StreamPull(afterCursor uint64, limit uint32) ([]map[string]any, error) {
	raw, err := c.call(FnStreamPull, map[string]any{"after_cursor": afterCursor, "limit": limit})
	if err != nil {
		return nil, err
	}
	var result struct {
		Records []map[string]any `json:"records"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return nil, &Error{Code: "protocol"}
	}
	return result.Records, nil
}

func (c *Client) StreamAck(cursor uint64) error {
	_, err := c.call(FnStreamAck, map[string]any{"cursor": cursor})
	return err
}

func (c *Client) SecretGet(key string) (string, error) {
	raw, err := c.call(FnSecretGet, map[string]any{"key": key})
	if err != nil {
		return "", err
	}
	var result struct {
		Value string `json:"value"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return "", &Error{Code: "protocol"}
	}
	return result.Value, nil
}

func (c *Client) AlarmRaise(code, severity, detail string) error {
	_, err := c.call(FnAlarmRaise, map[string]any{
		"code": code, "severity": severity, "detail": detail,
	})
	return err
}

func (c *Client) AlarmClear(code string) error {
	_, err := c.call(FnAlarmClear, map[string]any{"code": code})
	return err
}

func (c *Client) PointHistoryQuery(handle uint32, startMS, endMS uint64, maxRows uint32) ([]map[string]any, error) {
	raw, err := c.call(FnPointHistoryQuery, map[string]any{
		"handle": handle, "start_ms": startMS, "end_ms": endMS, "max_rows": maxRows,
	})
	if err != nil {
		return nil, err
	}
	var result struct {
		Rows []map[string]any `json:"rows"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return nil, &Error{Code: "protocol"}
	}
	return result.Rows, nil
}

func (c *Client) ActionAck(ack map[string]any) error {
	_, err := c.call(FnActionAck, map[string]any{"ack": ack})
	return err
}

// v2.1 typed wrappers (point_read_batch / point_list / KV).

// BatchItem is one decoded point_read_batch result.
type BatchItem struct {
	Handle   uint32
	Value    any
	Quality  string
	SourceTS uint64
}

// PointInfo is one point_list entry.
type PointInfo struct {
	Handle uint32
	Name   string
	Access string
}

func (c *Client) PointReadBatch(handles []uint32) ([]BatchItem, error) {
	raw, err := c.call(FnPointReadBatch, map[string]any{"handles": handles})
	if err != nil {
		return nil, err
	}
	var wire struct {
		Items []struct {
			Handle uint32 `json:"handle"`
			Sample struct {
				Value    map[string]json.RawMessage `json:"value"`
				Quality  string                     `json:"quality"`
				SourceTS uint64                     `json:"source_ts"`
			} `json:"sample"`
		} `json:"items"`
	}
	if err := json.Unmarshal(raw, &wire); err != nil {
		return nil, &Error{Code: "protocol"}
	}
	items := make([]BatchItem, 0, len(wire.Items))
	for _, item := range wire.Items {
		value, err := decodeValue(item.Sample.Value)
		if err != nil {
			return nil, err
		}
		items = append(items, BatchItem{
			Handle:   item.Handle,
			Value:    value,
			Quality:  item.Sample.Quality,
			SourceTS: item.Sample.SourceTS,
		})
	}
	return items, nil
}

func (c *Client) PointList(offset, limit uint32) ([]PointInfo, error) {
	raw, err := c.call(FnPointList, map[string]any{"offset": offset, "limit": limit})
	if err != nil {
		return nil, err
	}
	var result struct {
		Points []struct {
			Handle uint32 `json:"handle"`
			Name   string `json:"name"`
			Access string `json:"access"`
		} `json:"points"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return nil, &Error{Code: "protocol"}
	}
	points := make([]PointInfo, 0, len(result.Points))
	for _, point := range result.Points {
		points = append(points, PointInfo{
			Handle: point.Handle,
			Name:   point.Name,
			Access: point.Access,
		})
	}
	return points, nil
}

func (c *Client) KVGet(key string) (string, error) {
	raw, err := c.call(FnKvGet, map[string]any{"key": key})
	if err != nil {
		return "", err
	}
	var result struct {
		Value string `json:"value"`
	}
	if err := json.Unmarshal(raw, &result); err != nil {
		return "", &Error{Code: "protocol"}
	}
	return result.Value, nil
}

func (c *Client) KVSet(key, value string) error {
	_, err := c.call(FnKvSet, map[string]any{"key": key, "value": value})
	return err
}

func (c *Client) KVDelete(key string) error {
	_, err := c.call(FnKvDelete, map[string]any{"key": key})
	return err
}
