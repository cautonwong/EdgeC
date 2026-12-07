// Command go-sidecar is the Go sidecar entry (profile B).
//
// It speaks the EdgeC app host ABI v1 over the inherited socket fd: a 4-byte
// big-endian length prefix followed by UTF-8 JSON.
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

const maxFrame = 1024 * 1024

func readFrame(r *bufio.Reader) (map[string]any, error) {
	var prefix [4]byte
	if _, err := io.ReadFull(r, prefix[:]); err != nil {
		return nil, err
	}
	size := binary.BigEndian.Uint32(prefix[:])
	if size > maxFrame {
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
	if len(body) > maxFrame {
		return fmt.Errorf("frame too large")
	}
	var prefix [4]byte
	binary.BigEndian.PutUint32(prefix[:], uint32(len(body)))
	_, err = w.Write(append(prefix[:], body...))
	return err
}

func main() {
	fd := flag.Int("fd", 3, "inherited host socket fd")
	flag.Parse()

	host := os.NewFile(uintptr(*fd), "host")
	if host == nil {
		fmt.Fprintln(os.Stderr, "go-sidecar: invalid fd")
		os.Exit(1)
	}
	reader := bufio.NewReader(host)
	client := sdk.New(reader, host)

	ticks := 0
	stopping := false
	client.SetExports(sdk.Exports{
		OnEvent: func(event json.RawMessage) {
			var ev struct {
				Kind string `json:"kind"`
			}
			if err := json.Unmarshal(event, &ev); err != nil {
				return
			}
			switch ev.Kind {
			case "tick":
				ticks++
				if ticks == 1 {
					handle, access, err := client.PointResolve("voltage")
					if err == nil {
						sample, readErr := client.PointRead(handle)
						if readErr == nil {
							_ = client.Log("info", fmt.Sprintf(
								"go resolve handle=%d access=%s read=%v quality=%s",
								handle, access, sample.Value, sample.Quality))
						}
					}
				}
				now, err := client.Now()
				if err != nil {
					return
				}
				_ = client.Log("info", fmt.Sprintf("go heartbeat tick=%d now_ms=%d", ticks, now))
			case "app_will_stop":
				_ = client.Log("info", "go stopping")
				stopping = true
			}
		},
	})

	for {
		request, err := readFrame(reader)
		if err != nil {
			if err == io.EOF {
				return
			}
			fmt.Fprintln(os.Stderr, "go-sidecar: read:", err)
			os.Exit(1)
		}
		switch request["fn"] {
		case "hello":
			if err := writeFrame(host, client.Dispatch(request)); err != nil {
				os.Exit(1)
			}
		case "app_on_event":
			client.Dispatch(request)
			if err := writeFrame(host, map[string]any{"id": request["id"]}); err != nil {
				os.Exit(1)
			}
			if stopping {
				return
			}
		default:
			if err := writeFrame(host, client.Dispatch(request)); err != nil {
				os.Exit(1)
			}
		}
	}
}
