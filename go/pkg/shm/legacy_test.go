package shm

import (
	"fmt"
	"os"
	"testing"
	"unsafe"
)

func TestOpenLegacyHeaderlessShadow(t *testing.T) {
	name := fmt.Sprintf("go_legacy_%d", os.Getpid())
	path := "/dev/shm/edgeos_shadow_" + name
	os.Remove(path)
	f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		t.Fatal(err)
	}
	if err := f.Truncate(int64(4 * PipeMsgSize)); err != nil {
		f.Close()
		t.Fatal(err)
	}
	f.Close()

	m, err := OpenShadowMatrix(name, 4)
	if err != nil {
		t.Fatal(err)
	}
	if err := m.WriteTag(1, 123.5, 1000); err != nil {
		t.Fatal(err)
	}
	got, err := m.ReadTag(1)
	if err != nil {
		t.Fatal(err)
	}
	if v, _ := got.Scalar(); v != 123.5 {
		t.Fatalf("value = %v, want 123.5", v)
	}
	m.Close()
	os.Remove(path)
}

func TestOpenLegacyV1HeaderShadow(t *testing.T) {
	name := fmt.Sprintf("go_legacy_v1_%d", os.Getpid())
	path := "/dev/shm/edgeos_shadow_" + name
	os.Remove(path)
	buf := make([]byte, legacyHeaderV1Size+2*PipeMsgSize)
	h := (*legacyHeaderV1)(unsafe.Pointer(&buf[0]))
	h.Magic = ShmMagic
	h.ABIVersion = 1
	h.HeaderSize = legacyHeaderV1Size
	h.Capacity = 2
	h.RecordSize = PipeMsgSize
	h.DataOffset = legacyHeaderV1Size
	if err := os.WriteFile(path, buf, 0600); err != nil {
		t.Fatal(err)
	}
	defer os.Remove(path)

	m, err := OpenShadowMatrix(name, 2)
	if err != nil {
		t.Fatal(err)
	}
	defer m.Close()
	if err := m.WriteTag(1, 7.5, 99); err != nil {
		t.Fatal(err)
	}
	got, err := m.ReadTag(1)
	if err != nil {
		t.Fatal(err)
	}
	if v, ts := got.Scalar(); v != 7.5 || got.Timestamp != 99 || ts != 0 {
		t.Fatalf("legacy ABI 1 roundtrip = (%v, ts %d, i %d), want (7.5, 99, 0)", v, got.Timestamp, ts)
	}
}
