package main

import (
	"net"
	"os"
	"strings"
	"time"
)

// sdNotify sends one systemd notification datagram. No libsystemd dependency.
func sdNotify(state string) {
	path := os.Getenv("NOTIFY_SOCKET")
	if path == "" {
		return
	}
	name := path
	if strings.HasPrefix(path, "@") {
		name = "\x00" + path[1:]
	}
	conn, err := net.DialUnix("unixgram", nil, &net.UnixAddr{Name: name, Net: "unixgram"})
	if err != nil {
		return
	}
	defer conn.Close()
	_, _ = conn.Write([]byte(state))
}

// sdReadyLoop marks the unit ready, then feeds the watchdog from the live
// service until stop closes. The listener is already bound when this starts.
func sdReadyLoop(stop <-chan struct{}) {
	sdNotify("READY=1")
	ticker := time.NewTicker(5 * time.Second)
	defer ticker.Stop()
	for {
		select {
		case <-ticker.C:
			sdNotify("WATCHDOG=1")
		case <-stop:
			return
		}
	}
}
