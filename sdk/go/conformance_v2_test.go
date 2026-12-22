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
	roots := []string{}
	if root := os.Getenv("EDGEC_SOURCE_DIR"); root != "" {
		roots = append(roots, root)
	}
	roots = append(roots, "", "../", "../../")
	for _, prefix := range roots {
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

func u32Arg(value any) uint32 {
	v, _ := value.(float64)
	return uint32(v)
}

func u64Arg(value any) uint64 {
	v, _ := value.(float64)
	return uint64(v)
}

func mapArg(value any) map[string]any {
	v, _ := value.(map[string]any)
	return v
}

func mapsArg(value any) []map[string]any {
	raw, _ := json.Marshal(value)
	var out []map[string]any
	_ = json.Unmarshal(raw, &out)
	return out
}

func decodeWireValue(value any) any {
	encoded := mapArg(value)
	if v, ok := encoded["float"].(float64); ok {
		return v
	}
	if v, ok := encoded["integer"].(float64); ok {
		return int64(v)
	}
	if v, ok := encoded["boolean"].(bool); ok {
		return v
	}
	if v, ok := encoded["text"].(string); ok {
		return v
	}
	return nil
}

func roundTripJSON(value any) (any, error) {
	raw, err := json.Marshal(value)
	if err != nil {
		return nil, err
	}
	var out any
	if err := json.Unmarshal(raw, &out); err != nil {
		return nil, err
	}
	return out, nil
}

func callV2Typed(client *sdk.Client, s step) (any, error) {
	switch s.Fn {
	case "point_publish_batch":
		count, err := client.PointPublishBatch(mapsArg(s.Args["items"]))
		if err != nil {
			return nil, err
		}
		return map[string]any{"count": count}, nil
	case "health_report":
		var detail *string
		if value, ok := s.Args["detail"].(string); ok {
			detail = &value
		}
		status, _ := s.Args["status"].(string)
		return map[string]any{}, client.HealthReport(status, u32Arg(s.Args["error_count"]), detail)
	case "command_ack":
		return map[string]any{}, client.CommandAck(mapArg(s.Args["ack"]))
	case "command_submit":
		reqID, err := client.CommandSubmit(
			u32Arg(s.Args["handle"]),
			decodeWireValue(s.Args["value"]),
			s.Args["req_id"].(string),
		)
		if err != nil {
			return nil, err
		}
		return map[string]any{"req_id": reqID}, nil
	case "stream_pull":
		records, err := client.StreamPull(u64Arg(s.Args["after_cursor"]), u32Arg(s.Args["limit"]))
		if err != nil {
			return nil, err
		}
		return map[string]any{"records": records}, nil
	case "stream_ack":
		return map[string]any{}, client.StreamAck(u64Arg(s.Args["cursor"]))
	case "secret_get":
		key, _ := s.Args["key"].(string)
		value, err := client.SecretGet(key)
		if err != nil {
			return nil, err
		}
		return map[string]any{"value": value}, nil
	case "alarm_raise":
		code, _ := s.Args["code"].(string)
		severity, _ := s.Args["severity"].(string)
		detail, _ := s.Args["detail"].(string)
		return map[string]any{}, client.AlarmRaise(code, severity, detail)
	case "alarm_clear":
		code, _ := s.Args["code"].(string)
		return map[string]any{}, client.AlarmClear(code)
	case "point_history_query":
		rows, err := client.PointHistoryQuery(
			u32Arg(s.Args["handle"]),
			u64Arg(s.Args["start_ms"]),
			u64Arg(s.Args["end_ms"]),
			u32Arg(s.Args["max_rows"]),
		)
		if err != nil {
			return nil, err
		}
		return map[string]any{"rows": rows}, nil
	case "action_ack":
		return map[string]any{}, client.ActionAck(mapArg(s.Args["ack"]))
	default:
		return nil, json.Unmarshal([]byte("{}"), &struct{}{})
	}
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
				result, err := callV2Typed(client, s)
				if !s.Expect.OK {
					if expectErr := expectError(s, err); expectErr != nil {
						t.Fatalf("step %d: %v", index, expectErr)
					}
					continue
				}
				if err != nil {
					t.Fatalf("step %d %s unexpectedly failed: %v", index, s.Fn, err)
				}
				normalized, err := roundTripJSON(result)
				if err != nil {
					t.Fatalf("step %d %s normalize: %v", index, s.Fn, err)
				}
				if !reflect.DeepEqual(normalized, s.Expect.Result) {
					t.Fatalf("step %d %s result got %#v want %#v", index, s.Fn, normalized, s.Expect.Result)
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
