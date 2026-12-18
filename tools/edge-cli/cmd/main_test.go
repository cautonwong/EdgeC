package main

import (
	"flag"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func captureStdout(t *testing.T, fn func() int) (int, string) {
	t.Helper()
	old := os.Stdout
	r, w, err := os.Pipe()
	if err != nil {
		t.Fatalf("pipe: %v", err)
	}
	os.Stdout = w
	defer func() { os.Stdout = old }()
	code := fn()
	if err := w.Close(); err != nil {
		t.Fatalf("close stdout pipe: %v", err)
	}
	out, err := io.ReadAll(r)
	r.Close()
	if err != nil {
		t.Fatalf("read stdout: %v", err)
	}
	return code, string(out)
}

func TestParseInterspersed(t *testing.T) {
	cases := []struct {
		name       string
		args       []string
		wantPos    []string
		wantBase   string
		wantStrict bool
	}{
		{
			name:     "space value after positional",
			args:     []string{"prod", "--base", "/tmp/base", "--strict"},
			wantPos:  []string{"prod"},
			wantBase: "/tmp/base", wantStrict: true,
		},
		{
			name:     "equals value after positional",
			args:     []string{"prod", "--base=/tmp/base"},
			wantPos:  []string{"prod"},
			wantBase: "/tmp/base",
		},
		{
			name:     "flags before positional",
			args:     []string{"--base", "/tmp/base", "prod", "--strict"},
			wantPos:  []string{"prod"},
			wantBase: "/tmp/base", wantStrict: true,
		},
		{
			name:       "bool flag does not consume next token",
			args:       []string{"--strict", "prod", "extra"},
			wantPos:    []string{"prod", "extra"},
			wantBase:   ".",
			wantStrict: true,
		},
		{
			name:     "double dash terminates flags",
			args:     []string{"--base", "/tmp/base", "--", "--strict"},
			wantPos:  []string{"--strict"},
			wantBase: "/tmp/base",
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			fs := flag.NewFlagSet("test", flag.ContinueOnError)
			fs.SetOutput(io.Discard)
			base := fs.String("base", ".", "base")
			strict := fs.Bool("strict", false, "strict")
			positional, err := parseInterspersed(fs, tc.args)
			if err != nil {
				t.Fatalf("parseInterspersed(%q): %v", tc.args, err)
			}
			if strings.Join(positional, ",") != strings.Join(tc.wantPos, ",") {
				t.Errorf("positional = %q, want %q", positional, tc.wantPos)
			}
			if *base != tc.wantBase {
				t.Errorf("base = %q, want %q", *base, tc.wantBase)
			}
			if *strict != tc.wantStrict {
				t.Errorf("strict = %v, want %v", *strict, tc.wantStrict)
			}
		})
	}

	fs := flag.NewFlagSet("missing", flag.ContinueOnError)
	fs.SetOutput(io.Discard)
	_ = fs.String("base", ".", "base")
	if _, err := parseInterspersed(fs, []string{"--base"}); err == nil {
		t.Error("expected missing flag value error")
	}
}

func TestCLISpaceSeparatedFlags(t *testing.T) {
	tmp := t.TempDir()

	code, _ := captureStdout(t, func() int {
		return run([]string{"edge-cli", "create-product", "space_prod", "--base", tmp})
	})
	if code != 0 {
		t.Fatalf("create-product --base <dir> returned %d", code)
	}
	for _, rel := range []string{
		"targets/space_prod/app/main.c",
		"contracts/products/space_prod.yaml",
	} {
		if _, err := os.Stat(filepath.Join(tmp, rel)); err != nil {
			t.Errorf("create-product did not create %s: %v", rel, err)
		}
	}

	code, _ = captureStdout(t, func() int {
		return run([]string{
			"edge-cli", "create-driver", "space_drv",
			"--type", "tcp", "--protocol", "modbus", "--base", tmp,
		})
	})
	if code != 0 {
		t.Fatalf("create-driver space flags returned %d", code)
	}
	header := filepath.Join(tmp, "modules/edge_io/include/drivers/space_drv_driver.h")
	if _, err := os.Stat(header); err != nil {
		t.Errorf("create-driver did not create header: %v", err)
	}
	src, err := os.ReadFile(filepath.Join(tmp, "modules/edge_io/src/drivers/space_drv_driver.c"))
	if err != nil {
		t.Fatalf("read generated driver source: %v", err)
	}
	if !strings.Contains(string(src), "EDGE_DRIVER_TYPE_TCP") {
		t.Error("generated driver did not receive --type tcp")
	}
	binding, err := os.ReadFile(filepath.Join(tmp, "contracts/bindings/modbus/space_drv.yaml"))
	if err != nil {
		t.Fatalf("read generated binding: %v", err)
	}
	if !strings.Contains(string(binding), `protocol: "modbus"`) {
		t.Error("generated binding did not receive --protocol modbus")
	}

	contract := filepath.Join(tmp, "demo.yaml")
	if err := os.WriteFile(contract, []byte(
		"product: \"demo\"\ntags:\n  - id: 1001\n    name: \"VOLTAGE_A\"\n    type: \"float32\"\n",
	), 0644); err != nil {
		t.Fatalf("write contract: %v", err)
	}
	code, out := captureStdout(t, func() int {
		return run([]string{
			"edge-cli", "lint-contract", contract, "--base", tmp, "--strict",
		})
	})
	if code != 0 {
		t.Fatalf("lint-contract space flags returned %d: %s", code, out)
	}
	if !strings.Contains(out, "Lint PASSED") {
		t.Errorf("lint-contract output missing pass line: %s", out)
	}

	if err := os.WriteFile(filepath.Join(tmp, "legacy.c"),
		[]byte("#include \"edgeos.h\"\nint main(void) { return 0; }\n"), 0644); err != nil {
		t.Fatalf("write legacy file: %v", err)
	}
	code, out = captureStdout(t, func() int {
		return run([]string{"edge-cli", "migrate", "--dir", tmp})
	})
	if code != 0 {
		t.Fatalf("migrate --dir <path> returned %d", code)
	}
	if !strings.Contains(out, "EdgeOS Migration Scanner Report") ||
		!strings.Contains(out, "legacy.c") {
		t.Errorf("migrate --dir did not scan target directory: %s", out)
	}

	code, out = captureStdout(t, func() int {
		return run([]string{"edge-cli", "dds", "discovery", "--format", "json"})
	})
	if code != 0 {
		t.Fatalf("dds discovery --format json returned %d", code)
	}
	if !strings.Contains(out, `"simulated": true`) || !strings.Contains(out, "SIMULATED") {
		t.Errorf("dds discovery JSON lacks simulated marker: %s", out)
	}

	pcapPath := filepath.Join(tmp, "trace.pcap")
	code, out = captureStdout(t, func() int {
		return run([]string{
			"edge-cli", "dds", "pcap", "--output", pcapPath, "--count", "3",
		})
	})
	if code != 0 {
		t.Fatalf("dds pcap space flags returned %d: %s", code, out)
	}
	if !strings.Contains(out, "SIMULATED") || !strings.Contains(out, "NOT LIVE") {
		t.Errorf("dds pcap output lacks simulated label: %s", out)
	}
	if _, err := os.Stat(pcapPath); err != nil {
		t.Errorf("dds pcap did not write %s: %v", pcapPath, err)
	}
}
