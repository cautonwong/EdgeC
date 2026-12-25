package edgeappsdk_test

import (
	"bufio"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"testing"
	"time"

	sdk "edgeos/sdk/go"
)

func TestRejectsZeroAndOversizeFrameLengths(t *testing.T) {
	for _, size := range []uint32{0, (1 << 20) + 1} {
		appFile, hostFile := socketpair(t)
		var header [4]byte
		binary.BigEndian.PutUint32(header[:], size)
		if _, err := hostFile.Write(header[:]); err != nil {
			t.Fatalf("write header %d: %v", size, err)
		}
		client := sdk.New(appFile, appFile)
		if _, err := client.Now(); err == nil || err.Error() != "protocol" {
			t.Fatalf("frame size %d: got err %v want protocol", size, err)
		}
		appFile.Close()
		hostFile.Close()
	}
}

func TestInterleavedEventsDuringCall(t *testing.T) {
	appFile, hostFile := socketpair(t)
	defer appFile.Close()
	defer hostFile.Close()

	done := make(chan error, 1)
	go func() {
		reader := bufio.NewReader(hostFile)
		request, err := readFrame(reader)
		if err != nil {
			done <- fmt.Errorf("read first request: %w", err)
			return
		}
		if request["fn"] != "point_read" {
			done <- fmt.Errorf("first request fn got %v", request["fn"])
			return
		}
		events := []map[string]any{
			{"id": 101, "fn": "app_on_event", "args": map[string]any{
				"kind": "point_change", "point": 7, "payload": "first",
			}},
			{"id": 102, "fn": "app_on_event", "args": map[string]any{
				"kind": "tick", "point": nil, "payload": "second",
			}},
		}
		for _, event := range events {
			if err := writeFrame(hostFile, event); err != nil {
				done <- fmt.Errorf("write event: %w", err)
				return
			}
		}
		response := map[string]any{
			"id": request["id"], "ok": true,
			"result": map[string]any{
				"value": map[string]any{"float": 2.5}, "quality": "good", "source_ts": 9,
			},
		}
		if err := writeFrame(hostFile, response); err != nil {
			done <- fmt.Errorf("write response: %w", err)
			return
		}
		for _, wantID := range []float64{101, 102} {
			ack, err := readFrame(reader)
			if err != nil {
				done <- fmt.Errorf("read ack: %w", err)
				return
			}
			if ack["id"] != wantID {
				done <- fmt.Errorf("ack id got %v want %v", ack["id"], wantID)
				return
			}
		}
		second, err := readFrame(reader)
		if err != nil {
			done <- fmt.Errorf("read second request: %w", err)
			return
		}
		if second["fn"] != "now" {
			done <- fmt.Errorf("second request fn got %v", second["fn"])
			return
		}
		if err := writeFrame(hostFile, map[string]any{
			"id": second["id"], "ok": true,
			"result": map[string]any{"now_ms": 123},
		}); err != nil {
			done <- fmt.Errorf("write second response: %w", err)
			return
		}
		done <- nil
	}()

	client := sdk.New(appFile, appFile)
	var events []json.RawMessage
	client.SetExports(sdk.Exports{OnEvent: func(event json.RawMessage) {
		events = append(events, event)
	}})

	sample, err := client.PointRead(7)
	if err != nil {
		t.Fatalf("PointRead: %v", err)
	}
	if sample.Value != 2.5 || sample.Quality != "good" || sample.SourceTS != 9 {
		t.Fatalf("PointRead got %+v", sample)
	}
	now, err := client.Now()
	if err != nil {
		t.Fatalf("Now: %v", err)
	}
	if now != 123 {
		t.Fatalf("Now got %d want 123", now)
	}

	select {
	case err := <-done:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("fake host did not finish")
	}

	if len(events) != 2 {
		t.Fatalf("got %d events want 2: %s", len(events), events)
	}
	var payloads []string
	for _, event := range events {
		var decoded struct {
			Kind    string `json:"kind"`
			Payload string `json:"payload"`
		}
		if err := json.Unmarshal(event, &decoded); err != nil {
			t.Fatalf("event %s: %v", event, err)
		}
		payloads = append(payloads, decoded.Kind+":"+decoded.Payload)
	}
	if payloads[0] != "point_change:first" || payloads[1] != "tick:second" {
		t.Fatalf("events got %v", payloads)
	}
}
