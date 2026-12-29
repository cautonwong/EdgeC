// Command lang-go is the minimal Go .eapp sample (ABI v2 native).
//
// One-shot smoke app: hello -> resolve -> read -> publish(read+1.0) -> log.
// CI runs it against the fake host in catalog/eapp_harness.py.
package main

import (
	"bufio"
	"encoding/binary"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"os"

	sdk "edgeos/sdk/go"
)

func readFrame(r *bufio.Reader) (map[string]any, error) {
	var prefix [4]byte
	if _, err := io.ReadFull(r, prefix[:]); err != nil {
		return nil, err
	}
	size := binary.BigEndian.Uint32(prefix[:])
	if size == 0 || size > 1024*1024 {
		return nil, fmt.Errorf("frame too large")
	}
	payload := make([]byte, size)
	if _, err := io.ReadFull(r, payload); err != nil {
		return nil, err
	}
	var message map[string]any
	if err := json.Unmarshal(payload, &message); err != nil {
		return nil, err
	}
	return message, nil
}

func writeFrame(w io.Writer, message map[string]any) error {
	body, err := json.Marshal(message)
	if err != nil {
		return err
	}
	var prefix [4]byte
	binary.BigEndian.PutUint32(prefix[:], uint32(len(body)))
	_, err = w.Write(append(prefix[:], body...))
	return err
}

func run(fd int) error {
	host := os.NewFile(uintptr(fd), "host")
	if host == nil {
		return fmt.Errorf("invalid fd")
	}
	reader := bufio.NewReader(host)
	client := sdk.New(reader, host)

	request, err := readFrame(reader)
	if err != nil {
		return err
	}
	if request["fn"] != "hello" {
		return fmt.Errorf("expected hello, got %v", request["fn"])
	}
	if err := writeFrame(host, client.Dispatch(request)); err != nil {
		return err
	}
	handle, _, err := client.PointResolve("app.lang-go.value")
	if err != nil {
		return err
	}
	if handle != 7 {
		return fmt.Errorf("handle %d != 7", handle)
	}
	sample, err := client.PointRead(handle)
	if err != nil {
		return err
	}
	value, ok := sample.Value.(float64)
	if !ok || value != 220.5 || sample.Quality != "good" {
		return fmt.Errorf("read %+v", sample)
	}
	if err := client.PointPublish(handle, sdk.Sample{
		Value: value + 1.0, Quality: "good",
	}); err != nil {
		return err
	}
	return client.Log("info", "lang-go published 221.5")
}

func main() {
	fd := flag.Int("fd", 3, "inherited host socket fd")
	flag.Parse()
	if err := run(*fd); err != nil {
		fmt.Fprintln(os.Stderr, "lang-go:", err)
		os.Exit(1)
	}
}
