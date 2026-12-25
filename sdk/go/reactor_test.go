package edgeappsdk_test

import (
	"bufio"
	"encoding/json"
	"fmt"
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
