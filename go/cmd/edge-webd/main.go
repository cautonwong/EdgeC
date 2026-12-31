package main

import (
	"crypto/tls"
	"errors"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"strings"
	"syscall"
	"time"
)

const productVersion = "1.0.0"

type config struct {
	uds              string
	listen           string
	tlsCert          string
	tlsKey           string
	www              string
	authStore        string
	auditLog         string
	appPubkeyPath    string
	insecureLoopback bool
}

func main() {
	var cfg config
	flag.StringVar(&cfg.uds, "uds", "", "C product management UDS path (required)")
	flag.StringVar(&cfg.listen, "listen", ":8443", "HTTP(S) listen address")
	flag.StringVar(&cfg.tlsCert, "tls-cert", "", "TLS certificate file")
	flag.StringVar(&cfg.tlsKey, "tls-key", "", "TLS private key file")
	flag.StringVar(&cfg.www, "www", "", "static WebUI directory")
	flag.StringVar(&cfg.authStore, "auth-store", "", "hashed credential store path")
	flag.StringVar(&cfg.auditLog, "audit-log", "",
		"append-only console audit log path (optional; audit stays in memory when empty)")
	flag.BoolVar(&cfg.insecureLoopback, "insecure-loopback", false,
		"allow plaintext HTTP bound to a loopback address")
	flag.StringVar(&cfg.appPubkeyPath, "app-pubkey", os.Getenv("EDGEC_APP_PUBKEY_PATH"),
		"app signing Ed25519 public key file (raw 32 bytes or 64 hex chars)")
	flag.Parse()

	if cfg.uds == "" {
		log.Fatal("edge-webd: --uds is required")
	}
	if cfg.authStore == "" {
		log.Fatal("edge-webd: --auth-store is required")
	}
	if err := validateListen(cfg.listen, cfg.insecureLoopback, cfg.tlsCert, cfg.tlsKey); err != nil {
		log.Fatalf("edge-webd: %v", err)
	}
	store, err := loadAuthStore(cfg.authStore)
	if err != nil {
		log.Fatalf("edge-webd: auth store: %v", err)
	}
	if !cfg.insecureLoopback && (cfg.tlsCert == "" || cfg.tlsKey == "") {
		log.Fatal("edge-webd: TLS requires --tls-cert and --tls-key")
	}

	webd, err := newWebd(cfg, store)
	if err != nil {
		log.Fatalf("edge-webd: %v", err)
	}

	ln, err := net.Listen("tcp", cfg.listen)
	if err != nil {
		log.Fatalf("edge-webd: listen %s: %v", cfg.listen, err)
	}
	// ReadTimeout still allows an 8 MiB proxy body on a slow link; login and
	// WebSocket frames enforce their own shorter read deadlines.
	server := &http.Server{
		Handler:           webd,
		ReadHeaderTimeout: 10 * time.Second,
		ReadTimeout:       2 * time.Minute,
		IdleTimeout:       2 * time.Minute,
	}
	if cfg.insecureLoopback {
		log.Printf("edge-webd: plaintext loopback %s (UDS %s)", cfg.listen, cfg.uds)
	} else {
		cert, err := tls.LoadX509KeyPair(cfg.tlsCert, cfg.tlsKey)
		if err != nil {
			log.Fatalf("edge-webd: tls: %v", err)
		}
		server.TLSConfig = &tls.Config{
			MinVersion:   tls.VersionTLS12,
			Certificates: []tls.Certificate{cert},
			CipherSuites: []uint16{
				tls.TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
				tls.TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
				tls.TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
				tls.TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
				tls.TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305,
				tls.TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305,
			},
		}
		ln = tls.NewListener(ln, server.TLSConfig)
		log.Printf("edge-webd: TLS %s (UDS %s)", cfg.listen, cfg.uds)
	}

	stop := make(chan os.Signal, 1)
	signal.Notify(stop, syscall.SIGINT, syscall.SIGTERM)
	notifyStop := make(chan struct{})
	go sdReadyLoop(notifyStop)
	go func() {
		if err := server.Serve(ln); err != nil && !errors.Is(err, http.ErrServerClosed) {
			log.Printf("edge-webd: serve: %v", err)
		}
	}()
	<-stop
	close(notifyStop)
	_ = server.Close()
}

// validateListen enforces the plaintext rule: HTTP is only accepted when the
// operator opted in and the address is provably loopback. Everything else
// must present a certificate.
func validateListen(addr string, insecure bool, cert, key string) error {
	host, _, err := net.SplitHostPort(addr)
	if err != nil {
		return fmt.Errorf("invalid --listen %q: %w", addr, err)
	}
	tlsConfigured := cert != "" && key != ""
	if !insecure {
		if !tlsConfigured {
			return fmt.Errorf("--listen %s without TLS requires --insecure-loopback", addr)
		}
		return nil
	}
	if !isLoopbackHost(host) {
		return fmt.Errorf("--insecure-loopback refuses non-loopback host %q", host)
	}
	return nil
}

func isLoopbackHost(host string) bool {
	host = strings.Trim(host, "[]")
	return host == "127.0.0.1" || host == "::1"
}
