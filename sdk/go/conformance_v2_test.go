package edgeappsdk_test

import (
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"testing"
	"time"

	sdk "edgeos/sdk/go"
)

func loadSuiteV2(t *testing.T) suite {
	t.Helper()
	for _, prefix := range []string{"", "../", "../../"} {
		path := filepath.Join(prefix, "sdk/conformance/vectors_v2.json")
		data, err := os.ReadFile(path)
		if err != nil {
			continue
		}
		var parsed suite
		if err := json.Unmarshal(data, &parsed); err != nil {
			t.Fatalf("%s: %v", path, err)
		}
		return parsed
	}
	t.Fatal("cannot find sdk/conformance/vectors_v2.json")
	return suite{}
}

func TestV2ConformanceVectors(t *testing.T) {
	parsed := loadSuiteV2(t)
	if len(parsed.Vectors) == 0 {
		t.Fatal("no v2 vectors found")
	}
	for _, v := range parsed.Vectors {
		v := v
		t.Run(v.Name, func(t *testing.T) {
			appFile, hostFile := socketpair(t)
			defer appFile.Close()
			defer hostFile.Close()

			logs := []string{}
			done := serve(hostFile, v.Steps, &logs)
			client := sdk.New(appFile, appFile)

			for index, s := range v.Steps {
				result, err := client.Call(s.Fn, s.Args)
				if !s.Expect.OK {
					if expectErr := expectError(s, err); expectErr != nil {
						t.Fatalf("step %d: %v", index, expectErr)
					}
					continue
				}
				if err != nil {
					t.Fatalf("step %d %s unexpectedly failed: %v", index, s.Fn, err)
				}
				if !reflect.DeepEqual(result, s.Expect.Result) {
					t.Fatalf("step %d %s result got %#v want %#v", index, s.Fn, result, s.Expect.Result)
				}
			}

			select {
			case err := <-done:
				if err != nil {
					t.Fatal(err)
				}
			case <-time.After(3 * time.Second):
				t.Fatal("fake host did not finish")
			}
		})
	}
}
