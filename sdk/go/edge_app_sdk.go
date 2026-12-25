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

type Client struct {
	r       *bufio.Reader
	w       io.Writer
	nextID  uint64
	exports Exports
}

func New(r io.Reader, w io.Writer) *Client {
	return &Client{r: bufio.NewReader(r), w: w, nextID: 1}
}

func (c *Client) SetExports(exports Exports) {
	c.exports = exports
}

// Dispatch handles one host-to-app request (app_init / app_on_event / app_stop)
// and returns the response message.
func (c *Client) Dispatch(request map[string]any) map[string]any {
	id := request["id"]
	fn, _ := request["fn"].(string)
	switch fn {
	case "hello":
		return map[string]any{"id": id, "ok": true, "result": map[string]any{"abi": ABIVersion}}
	case "app_init":
		if c.exports.Init != nil {
			c.exports.Init()
		}
	case "app_on_event":
		if c.exports.OnEvent != nil {
			event, err := json.Marshal(request["args"])
			if err != nil {
				return map[string]any{"id": id, "ok": false, "code": "protocol"}
			}
			c.exports.OnEvent(event)
		}
	case "app_stop":
		if c.exports.Stop != nil {
			c.exports.Stop()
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
	var prefix [4]byte
	binary.BigEndian.PutUint32(prefix[:], uint32(len(body)))
	_, err = c.w.Write(append(prefix[:], body...))
	return err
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

func (c *Client) call(fn string, args any) (json.RawMessage, error) {
	id := c.nextID
	c.nextID++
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
