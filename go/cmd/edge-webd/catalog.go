package main

import (
	"crypto/ed25519"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"io"
	"net/http"
	"os"
	"regexp"
	"strings"
)

const (
	maxCatalogBytes = 512 << 10
	maxCatalogApps  = 256
)

var catalogAppIDPattern = regexp.MustCompile(`^[a-z][a-z0-9-]{0,62}$`)

type catalogEnvelope struct {
	Payload   string `json:"payload"`
	Signature string `json:"signature"`
}

type catalogApp struct {
	ID          string `json:"id"`
	Name        string `json:"name,omitempty"`
	Version     string `json:"version,omitempty"`
	Author      string `json:"author,omitempty"`
	Description string `json:"description,omitempty"`
	VersionTag  string `json:"versionTag,omitempty"`
}

type catalogPayload struct {
	Apps []catalogApp `json:"apps"`
}

func (w *webd) catalogPubkeyPath() string {
	if w.cfg.appPubkeyPath != "" {
		return w.cfg.appPubkeyPath
	}
	return os.Getenv("EDGEC_APP_PUBKEY_PATH")
}

func loadCatalogPublicKey(path string) (ed25519.PublicKey, bool) {
	if path == "" {
		return nil, false
	}
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, false
	}
	if len(raw) == ed25519.PublicKeySize {
		return ed25519.PublicKey(raw), true
	}
	text := strings.TrimSpace(string(raw))
	if len(text) != ed25519.PublicKeySize*2 {
		return nil, false
	}
	decoded, err := hex.DecodeString(text)
	if err != nil || len(decoded) != ed25519.PublicKeySize {
		return nil, false
	}
	return ed25519.PublicKey(decoded), true
}

func decodeCatalogSignature(text string) ([]byte, bool) {
	text = strings.TrimSpace(text)
	if len(text) == ed25519.SignatureSize*2 {
		decoded, err := hex.DecodeString(text)
		if err == nil && len(decoded) == ed25519.SignatureSize {
			return decoded, true
		}
	}
	for _, enc := range []*base64.Encoding{base64.StdEncoding, base64.RawStdEncoding} {
		decoded, err := enc.DecodeString(text)
		if err == nil && len(decoded) == ed25519.SignatureSize {
			return decoded, true
		}
	}
	return nil, false
}

func validateCatalogPayload(payload string) ([]catalogApp, bool) {
	var parsed catalogPayload
	if err := json.Unmarshal([]byte(payload), &parsed); err != nil ||
		parsed.Apps == nil || len(parsed.Apps) > maxCatalogApps {
		return nil, false
	}
	seen := make(map[string]bool, len(parsed.Apps))
	apps := make([]catalogApp, 0, len(parsed.Apps))
	for _, app := range parsed.Apps {
		if !catalogAppIDPattern.MatchString(app.ID) || seen[app.ID] ||
			len(app.Name) > 128 || len(app.Version) > 32 || len(app.Author) > 64 ||
			len(app.Description) > 1024 || len(app.VersionTag) > 64 {
			return nil, false
		}
		seen[app.ID] = true
		apps = append(apps, app)
	}
	return apps, true
}

func (w *webd) handleCatalogVerify(rw http.ResponseWriter, r *http.Request) {
	body, err := io.ReadAll(io.LimitReader(r.Body, maxCatalogBytes+1))
	if err != nil {
		writeError(rw, r, http.StatusBadRequest, "CATALOG_INVALID",
			"catalog body could not be read")
		return
	}
	if len(body) > maxCatalogBytes {
		writeError(rw, r, http.StatusRequestEntityTooLarge, "CATALOG_TOO_LARGE",
			"catalog.json exceeds 512 KiB")
		return
	}
	pubkey, ok := loadCatalogPublicKey(w.catalogPubkeyPath())
	if !ok {
		writeError(rw, r, http.StatusServiceUnavailable, "CATALOG_PUBKEY_UNAVAILABLE",
			"trusted app signing public key is not configured")
		return
	}
	var env catalogEnvelope
	if err := json.Unmarshal(body, &env); err != nil {
		writeError(rw, r, http.StatusBadRequest, "CATALOG_INVALID",
			"catalog must be a signed payload envelope")
		return
	}
	if env.Payload == "" || env.Signature == "" {
		writeError(rw, r, http.StatusForbidden, "CATALOG_SIGNATURE_MISSING",
			"catalog payload and signature are required")
		return
	}
	sig, ok := decodeCatalogSignature(env.Signature)
	if !ok || !ed25519.Verify(pubkey, []byte(env.Payload), sig) {
		writeError(rw, r, http.StatusForbidden, "CATALOG_SIGNATURE_INVALID",
			"catalog signature verification failed")
		return
	}
	apps, ok := validateCatalogPayload(env.Payload)
	if !ok {
		writeError(rw, r, http.StatusBadRequest, "CATALOG_INVALID",
			"catalog payload is not a valid app list")
		return
	}
	writeOK(rw, r, map[string]interface{}{
		"verified": true,
		"apps":     apps,
	})
}
