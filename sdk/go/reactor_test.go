package edgeappsdk_test

import (
	"bufio"
	"encoding/json"
	"fmt"
	"os"
	"testing"
	"time"

	sdk "edgeos/sdk/go"
)

func TestAsyncCallEventsAndClose(t *testing.T) {
	appFile, hostFile := socketpair(t)
	client := sdk.New(appFile, appFile)
	if err := client.StartAsync(); err != nil {
		t.Fatalf("StartAsync: %v", err)
	}
	events := client.Events()

	hostDone := make(chan error, 1)
	go func() {
		hostFile.SetDeadline(time.Now().Add(3 * time.Second))
		reader := bufio.NewReader(hostFile)
		request, err := readFrame(reader)
		if err != nil {
			hostDone <- fmt.Errorf("read request: %w", err)
			return
		}
		if request["fn"] != "now" {
			hostDone <- fmt.Errorf("request fn got %v", request["fn"])
			return
		}
		if err := writeFrame(hostFile, map[string]any{
			"id": 101, "fn": "app_on_event",
			"args": map[string]any{"kind": "point_change", "point": 7},
		}); err != nil {
			hostDone <- fmt.Errorf("write event: %w", err)
			return
		}
		ack, err := readFrame(reader)
		if err != nil {
			hostDone <- fmt.Errorf("read ack: %w", err)
			return
		}
		if ack["id"] != float64(101) {
			hostDone <- fmt.Errorf("ack id got %v want 101", ack["id"])
			return
		}
		if err := writeFrame(hostFile, map[string]any{
			"id": request["id"], "ok": true,
			"result": map[string]any{"now_ms": 123},
		}); err != nil {
			hostDone <- fmt.Errorf("write response: %w", err)
			return
		}
		hostDone <- nil
	}()

	type callResult struct {
		now uint64
		err error
	}
	callCh := make(chan callResult, 1)
	go func() {
		now, err := client.Now()
		callCh <- callResult{now: now, err: err}
	}()
	deviceCh := make(chan int, 1)
	go func() { deviceCh <- 7 }()

	gotEvent, gotDevice, gotCall := false, false, false
	timeout := time.After(3 * time.Second)
	for !(gotEvent && gotDevice && gotCall) {
		select {
		case event, ok := <-events:
			if !ok {
				t.Fatal("Events closed before event delivered")
			}
			if event.ID != 101 {
				t.Fatalf("event ID got %d want 101", event.ID)
			}
			var args struct {
				Kind  string `json:"kind"`
				Point int    `json:"point"`
			}
			if err := json.Unmarshal(event.Args, &args); err != nil {
				t.Fatalf("event args %s: %v", event.Args, err)
			}
			if args.Kind != "point_change" || args.Point != 7 {
				t.Fatalf("event args got %+v", args)
			}
			gotEvent = true
		case value := <-deviceCh:
			if value != 7 {
				t.Fatalf("device channel got %d", value)
			}
			gotDevice = true
		case result := <-callCh:
			if result.err != nil {
				t.Fatalf("Now: %v", result.err)
			}
			if result.now != 123 {
				t.Fatalf("Now got %d want 123", result.now)
			}
			gotCall = true
		case <-timeout:
			t.Fatalf("timeout event=%v device=%v call=%v", gotEvent, gotDevice, gotCall)
		}
	}
	select {
	case err := <-hostDone:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("host did not finish")
	}

	if err := client.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	select {
	case _, ok := <-events:
		if ok {
			t.Fatal("Events channel still open after Close")
		}
	case <-time.After(time.Second):
		t.Fatal("Events channel not closed after Close")
	}
}

func TestAsyncEventsOverflowDoesNotBlockCall(t *testing.T) {
	appFile, hostFile := socketpair(t)
	client := sdk.New(appFile, appFile)
	if err := client.StartAsync(); err != nil {
		t.Fatalf("StartAsync: %v", err)
	}
	const total = 24
	hostDone := make(chan error, 1)
	go func() {
		hostFile.SetDeadline(time.Now().Add(3 * time.Second))
		for i := 0; i < total; i++ {
			if err := writeFrame(hostFile, map[string]any{
				"id": 1000 + i, "fn": "app_on_event",
				"args": map[string]any{"seq": i},
			}); err != nil {
				hostDone <- fmt.Errorf("write event %d: %w", i, err)
				return
			}
		}
		reader := bufio.NewReader(hostFile)
		acks := make(map[float64]bool)
		nowReplied := false
		for len(acks) < total || !nowReplied {
			msg, err := readFrame(reader)
			if err != nil {
				hostDone <- fmt.Errorf("read: %w", err)
				return
			}
			if fn, _ := msg["fn"].(string); fn == "now" {
				if err := writeFrame(hostFile, map[string]any{
					"id": msg["id"], "ok": true,
					"result": map[string]any{"now_ms": 555},
				}); err != nil {
					hostDone <- fmt.Errorf("reply now: %w", err)
					return
				}
				nowReplied = true
				continue
			}
			id, ok := msg["id"].(float64)
			if !ok {
				hostDone <- fmt.Errorf("non-id ack %v", msg)
				return
			}
			acks[id] = true
		}
		hostDone <- nil
	}()

	type callResult struct {
		now uint64
		err error
	}
	callCh := make(chan callResult, 1)
	go func() {
		now, err := client.Now()
		callCh <- callResult{now: now, err: err}
	}()
	select {
	case result := <-callCh:
		if result.err != nil {
			t.Fatalf("Now: %v", result.err)
		}
		if result.now != 555 {
			t.Fatalf("Now got %d want 555", result.now)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("Now blocked behind full Events channel")
	}
	select {
	case err := <-hostDone:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("host did not receive all ACKs")
	}

	events := client.Events()
	for i := 0; i < 16; i++ {
		select {
		case event, ok := <-events:
			if !ok {
				t.Fatal("Events closed early")
			}
			want := uint64(1008 + i)
			if event.ID != want {
				t.Fatalf("event %d ID got %d want %d", i, event.ID, want)
			}
		case <-time.After(time.Second):
			t.Fatalf("missing event %d", i)
		}
	}
	select {
	case event := <-events:
		t.Fatalf("unexpected extra event %+v", event)
	default:
	}
	if err := client.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
}

func TestAsyncInitAndStopCanCall(t *testing.T) {
	appFile, hostFile := socketpair(t)
	var client *sdk.Client
	initDone := make(chan error, 1)
	stopDone := make(chan error, 1)
	client = sdk.New(appFile, appFile)
	client.SetExports(sdk.Exports{
		Init: func() {
			_, err := client.Now()
			initDone <- err
		},
		Stop: func() {
			_, err := client.Now()
			stopDone <- err
		},
	})
	if err := client.StartAsync(); err != nil {
		t.Fatalf("StartAsync: %v", err)
	}
	hostDone := make(chan error, 1)
	go func() {
		hostFile.SetDeadline(time.Now().Add(3 * time.Second))
		if err := writeFrame(hostFile, map[string]any{
			"id": 7, "fn": "app_init", "args": map[string]any{},
		}); err != nil {
			hostDone <- err
			return
		}
		if err := writeFrame(hostFile, map[string]any{
			"id": 8, "fn": "app_stop", "args": map[string]any{},
		}); err != nil {
			hostDone <- err
			return
		}
		reader := bufio.NewReader(hostFile)
		nowCalls := 0
		gotInit, gotStop := false, false
		for !gotInit || !gotStop || nowCalls < 2 {
			msg, err := readFrame(reader)
			if err != nil {
				hostDone <- fmt.Errorf("read: %w", err)
				return
			}
			if fn, _ := msg["fn"].(string); fn == "now" {
				nowCalls++
				if err := writeFrame(hostFile, map[string]any{
					"id": msg["id"], "ok": true,
					"result": map[string]any{"now_ms": 900 + nowCalls},
				}); err != nil {
					hostDone <- err
					return
				}
				continue
			}
			id, _ := msg["id"].(float64)
			if id == 7 {
				if msg["ok"] != true {
					hostDone <- fmt.Errorf("app_init reply %v", msg)
					return
				}
				gotInit = true
			} else if id == 8 {
				if msg["ok"] != true {
					hostDone <- fmt.Errorf("app_stop reply %v", msg)
					return
				}
				gotStop = true
			}
		}
		hostDone <- nil
	}()
	for _, ch := range []chan error{initDone, stopDone} {
		select {
		case err := <-ch:
			if err != nil {
				t.Fatalf("callback RPC: %v", err)
			}
		case <-time.After(3 * time.Second):
			t.Fatal("Init/Stop RPC deadlocked")
		}
	}
	select {
	case err := <-hostDone:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("host did not complete init/stop")
	}
	if err := client.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
}

func TestCloseOnOSPipe(t *testing.T) {
	pr, pw, err := os.Pipe()
	if err != nil {
		t.Fatalf("os.Pipe: %v", err)
	}
	client := sdk.New(pr, pw)
	if err := client.StartAsync(); err != nil {
		t.Fatalf("StartAsync: %v", err)
	}
	done := make(chan error, 1)
	go func() { done <- client.Close() }()
	select {
	case err := <-done:
		if err != nil {
			t.Fatalf("Close: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("Close hung on os.Pipe")
	}
	select {
	case _, ok := <-client.Events():
		if ok {
			t.Fatal("Events still open after Close")
		}
	case <-time.After(time.Second):
		t.Fatal("Events not closed after Close")
	}
}

func TestAsyncSetExportsConcurrent(t *testing.T) {
	appFile, hostFile := socketpair(t)
	client := sdk.New(appFile, appFile)
	client.SetExports(sdk.Exports{Init: func() {}, Stop: func() {}})
	if err := client.StartAsync(); err != nil {
		t.Fatalf("StartAsync: %v", err)
	}
	stop := make(chan struct{})
	setterDone := make(chan struct{})
	go func() {
		defer close(setterDone)
		for {
			select {
			case <-stop:
				return
			default:
				client.SetExports(sdk.Exports{Init: func() {}, Stop: func() {}})
			}
		}
	}()
	hostDone := make(chan error, 1)
	go func() {
		hostFile.SetDeadline(time.Now().Add(3 * time.Second))
		const count = 20
		for i := 0; i < count; i++ {
			if err := writeFrame(hostFile, map[string]any{
				"id": 200 + i, "fn": "app_init", "args": map[string]any{},
			}); err != nil {
				hostDone <- err
				return
			}
		}
		reader := bufio.NewReader(hostFile)
		seen := make(map[float64]bool)
		for len(seen) < count {
			msg, err := readFrame(reader)
			if err != nil {
				hostDone <- fmt.Errorf("read: %w", err)
				return
			}
			id, _ := msg["id"].(float64)
			if msg["ok"] != true {
				hostDone <- fmt.Errorf("reply %v", msg)
				return
			}
			seen[id] = true
		}
		hostDone <- nil
	}()
	select {
	case err := <-hostDone:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("host did not receive init replies")
	}
	close(stop)
	<-setterDone
	if err := client.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
}

func TestAsyncEOFAndCloseWakePending(t *testing.T) {
	t.Run("EOF", func(t *testing.T) {
		appFile, hostFile := socketpair(t)
		client := sdk.New(appFile, appFile)
		if err := client.StartAsync(); err != nil {
			t.Fatalf("StartAsync: %v", err)
		}
		events := client.Events()
		hostReady := make(chan struct{})
		go func() {
			hostFile.SetDeadline(time.Now().Add(3 * time.Second))
			reader := bufio.NewReader(hostFile)
			if _, err := readFrame(reader); err == nil {
				close(hostReady)
			}
			hostFile.Close()
		}()
		errCh := make(chan error, 1)
		go func() {
			_, err := client.Now()
			errCh <- err
		}()
		select {
		case <-hostReady:
		case <-time.After(3 * time.Second):
			t.Fatal("host never saw request")
		}
		select {
		case err := <-errCh:
			if err == nil {
				t.Fatal("pending Call succeeded after EOF")
			}
		case <-time.After(3 * time.Second):
			t.Fatal("pending Call not woken on EOF")
		}
		select {
		case _, ok := <-events:
			if ok {
				t.Fatal("Events still open after EOF")
			}
		case <-time.After(3 * time.Second):
			t.Fatal("Events not closed after EOF")
		}
		if err := client.Close(); err != nil {
			t.Fatalf("Close: %v", err)
		}
	})

	t.Run("Close", func(t *testing.T) {
		appFile, hostFile := socketpair(t)
		client := sdk.New(appFile, appFile)
		if err := client.StartAsync(); err != nil {
			t.Fatalf("StartAsync: %v", err)
		}
		events := client.Events()
		hostReady := make(chan struct{})
		go func() {
			hostFile.SetDeadline(time.Now().Add(3 * time.Second))
			reader := bufio.NewReader(hostFile)
			if _, err := readFrame(reader); err == nil {
				close(hostReady)
			}
		}()
		errCh := make(chan error, 1)
		go func() {
			_, err := client.Now()
			errCh <- err
		}()
		select {
		case <-hostReady:
		case <-time.After(3 * time.Second):
			t.Fatal("host never saw request")
		}
		if err := client.Close(); err != nil {
			t.Fatalf("Close: %v", err)
		}
		select {
		case err := <-errCh:
			if err == nil {
				t.Fatal("pending Call succeeded after Close")
			}
		case <-time.After(3 * time.Second):
			t.Fatal("pending Call not woken on Close")
		}
		select {
		case _, ok := <-events:
			if ok {
				t.Fatal("Events still open after Close")
			}
		case <-time.After(3 * time.Second):
			t.Fatal("Events not closed after Close")
		}
		hostFile.Close()
	})
}
