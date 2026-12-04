package shm

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
)

// cHelperSource is compiled against the real C ABI: datahub_shm.h supplies
// DATAHUB_SHM_MAGIC/ABI_VERSION/HEADER_SIZE, datahub_shm_header_t and
// pipe_msg_t, so the helper and the tests cannot drift from the writer side.
const cHelperSource = `
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "datahub_shm.h"

#define SEG_PREFIX "/edgeos_shadow_"

static int seg_path(const char *name, char *out, size_t out_size) {
    int n = snprintf(out, out_size, SEG_PREFIX "%s", name);
    return (n < 0 || (size_t)n >= out_size) ? -1 : 0;
}

static int map_segment(const char *name, int *fd_out, void **map_out, size_t *size_out) {
    char path[256];
    if (seg_path(name, path, sizeof(path)) != 0) return 2;
    int fd = shm_open(path, O_RDWR, 0666);
    if (fd < 0) return 3;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0) {
        close(fd);
        return 3;
    }
    void *mapping = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapping == MAP_FAILED) {
        close(fd);
        return 3;
    }
    *fd_out = fd;
    *map_out = mapping;
    *size_out = (size_t)st.st_size;
    return 0;
}

/* Same acceptance conditions as datahub_attach() in datahub_shm.c. */
static int header_valid(const datahub_shm_header_t *h, size_t size) {
    return h->magic == DATAHUB_SHM_MAGIC &&
           h->abi_version == DATAHUB_SHM_ABI_VERSION &&
           h->header_size == DATAHUB_SHM_HEADER_SIZE &&
           h->record_size == sizeof(pipe_msg_t) &&
           h->capacity != 0 &&
           h->data_offset == DATAHUB_SHM_HEADER_SIZE &&
           h->generation != 0 &&
           (size_t)h->data_offset + (size_t)h->capacity * sizeof(pipe_msg_t) == size;
}

static int cmd_create(const char *name, uint32_t capacity, uint32_t tag, double value, uint64_t ts) {
    char path[256];
    if (capacity == 0 || seg_path(name, path, sizeof(path)) != 0) return 2;
    shm_unlink(path); /* test helper: names are unique, drop any stale segment */
    int fd = shm_open(path, O_RDWR | O_CREAT | O_EXCL, 0666);
    if (fd < 0) return 3;
    size_t total = DATAHUB_SHM_HEADER_SIZE + (size_t)capacity * sizeof(pipe_msg_t);
    if (ftruncate(fd, (off_t)total) < 0) {
        close(fd);
        shm_unlink(path);
        return 3;
    }
    void *mapping = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapping == MAP_FAILED) {
        close(fd);
        shm_unlink(path);
        return 3;
    }
    datahub_shm_header_t *h = (datahub_shm_header_t *)mapping;
    memset(mapping, 0, total);
    h->magic = DATAHUB_SHM_MAGIC;
    h->abi_version = DATAHUB_SHM_ABI_VERSION;
    h->header_size = DATAHUB_SHM_HEADER_SIZE;
    h->capacity = capacity;
    h->record_size = (uint32_t)sizeof(pipe_msg_t);
    h->sequence = 0;
    h->data_offset = DATAHUB_SHM_HEADER_SIZE;
    h->generation = (uint64_t)time(NULL);
    if (h->generation == 0) h->generation = 1;

    pipe_msg_t *slots = (pipe_msg_t *)((uint8_t *)mapping + h->data_offset);
    slots[0].ts = ts;
    slots[0].tag_id = tag;
    slots[0].device_id = 9;
    slots[0].type = PIPEMSG_TYPE_SCALAR;
    slots[0].state = 3;
    slots[0].quality = 2;
    slots[0].attr.priority = 4;
    slots[0].attr.source_id = 5;
    slots[0].payload.val.f = value;
    slots[0].payload.val.i = -7;

    printf("CREATED abi=%u header_size=%u capacity=%u generation=%llu\n",
           h->abi_version, h->header_size, h->capacity, (unsigned long long)h->generation);

    munmap(mapping, total);
    close(fd);
    return 0;
}

static int cmd_verify(const char *name, uint32_t want_tag, double want_value, uint64_t want_ts) {
    int fd = -1;
    void *mapping = NULL;
    size_t size = 0;
    int rc = map_segment(name, &fd, &mapping, &size);
    if (rc != 0) return rc;
    const datahub_shm_header_t *h = (const datahub_shm_header_t *)mapping;
    if (!header_valid(h, size)) {
        fprintf(stderr, "header rejected: magic=%#x abi=%u header_size=%u capacity=%u record_size=%u data_offset=%llu generation=%llu size=%zu\n",
                h->magic, h->abi_version, h->header_size, h->capacity, h->record_size,
                (unsigned long long)h->data_offset, (unsigned long long)h->generation, size);
        munmap(mapping, size);
        close(fd);
        return 4;
    }
    const pipe_msg_t *slots = (const pipe_msg_t *)((const uint8_t *)mapping + h->data_offset);
    if (slots[0].tag_id != want_tag || slots[0].payload.val.f != want_value || slots[0].ts != want_ts) {
        munmap(mapping, size);
        close(fd);
        return 5;
    }
    printf("OK abi=%u header_size=%u capacity=%u generation=%llu tag=%u value=%.3f ts=%llu\n",
           h->abi_version, h->header_size, h->capacity, (unsigned long long)h->generation,
           slots[0].tag_id, slots[0].payload.val.f, (unsigned long long)slots[0].ts);
    munmap(mapping, size);
    close(fd);
    return 0;
}

static int cmd_corrupt(const char *name, const char *field) {
    int fd = -1;
    void *mapping = NULL;
    size_t size = 0;
    int rc = map_segment(name, &fd, &mapping, &size);
    if (rc != 0) return rc;
    datahub_shm_header_t *h = (datahub_shm_header_t *)mapping;
    if (strcmp(field, "abi") == 0) {
        h->abi_version = DATAHUB_SHM_ABI_VERSION + 1;
    } else if (strcmp(field, "header_size") == 0) {
        h->header_size = DATAHUB_SHM_HEADER_SIZE + 8;
    } else if (strcmp(field, "capacity") == 0) {
        h->capacity += 1;
    } else if (strcmp(field, "generation") == 0) {
        h->generation = 0;
    } else if (strcmp(field, "record_size") == 0) {
        h->record_size = (uint32_t)sizeof(pipe_msg_t) + 8;
    } else {
        munmap(mapping, size);
        close(fd);
        return 2;
    }
    munmap(mapping, size);
    close(fd);
    return 0;
}

static int cmd_write(const char *name, int iterations) {
    int fd = -1;
    void *mapping = NULL;
    size_t size = 0;
    int rc = map_segment(name, &fd, &mapping, &size);
    if (rc != 0) return rc;
    datahub_shm_header_t *h = (datahub_shm_header_t *)mapping;
    if (!header_valid(h, size)) {
        munmap(mapping, size);
        close(fd);
        return 4;
    }
    double *value = &((pipe_msg_t *)((uint8_t *)mapping + h->data_offset))[0].payload.val.f;
    for (int i = 0; i < iterations; i++) {
        flock(fd, LOCK_EX);
        __atomic_fetch_add(&h->sequence, 1, __ATOMIC_ACQ_REL);
        *value = (i & 1) ? 2.0 : 1.0;
        __atomic_fetch_add(&h->sequence, 1, __ATOMIC_RELEASE);
        flock(fd, LOCK_UN);
    }
    munmap(mapping, size);
    close(fd);
    return 0;
}

static int cmd_read(const char *name, int iterations) {
    int fd = -1;
    void *mapping = NULL;
    size_t size = 0;
    int rc = map_segment(name, &fd, &mapping, &size);
    if (rc != 0) return rc;
    datahub_shm_header_t *h = (datahub_shm_header_t *)mapping;
    if (!header_valid(h, size)) {
        munmap(mapping, size);
        close(fd);
        return 4;
    }
    double *value = &((pipe_msg_t *)((uint8_t *)mapping + h->data_offset))[0].payload.val.f;
    for (int i = 0; i < iterations; i++) {
        int consistent = 0;
        for (int retry = 0; retry < 8; retry++) {
            flock(fd, LOCK_SH);
            uint64_t before = __atomic_load_n(&h->sequence, __ATOMIC_ACQUIRE);
            if (before & 1) {
                flock(fd, LOCK_UN);
                continue;
            }
            double v = *value;
            uint64_t after = __atomic_load_n(&h->sequence, __ATOMIC_ACQUIRE);
            flock(fd, LOCK_UN);
            if (before == after) {
                if (v != 1.0 && v != 2.0) return 5;
                consistent = 1;
                break;
            }
        }
        if (!consistent) return 6;
    }
    munmap(mapping, size);
    close(fd);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (strcmp(argv[1], "create") == 0 && argc == 7) {
        return cmd_create(argv[2], (uint32_t)strtoul(argv[3], NULL, 10),
                          (uint32_t)strtoul(argv[4], NULL, 10), strtod(argv[5], NULL),
                          (uint64_t)strtoull(argv[6], NULL, 10));
    }
    if (strcmp(argv[1], "verify") == 0 && argc == 6) {
        return cmd_verify(argv[2], (uint32_t)strtoul(argv[3], NULL, 10), strtod(argv[4], NULL),
                          (uint64_t)strtoull(argv[5], NULL, 10));
    }
    if (strcmp(argv[1], "corrupt") == 0 && argc == 4) return cmd_corrupt(argv[2], argv[3]);
    if (strcmp(argv[1], "write") == 0 && argc == 4) return cmd_write(argv[2], atoi(argv[3]));
    if (strcmp(argv[1], "read") == 0 && argc == 4) return cmd_read(argv[2], atoi(argv[3]));
    return 2;
}
`

func repoRoot(t *testing.T) string {
	t.Helper()
	root, err := filepath.Abs(filepath.Join("..", "..", ".."))
	if err != nil {
		t.Fatal(err)
	}
	return root
}

// buildCrossLanguageHelper compiles the peer against the repository's real
// datahub_shm.h. The header includes <uv.h>, so the repo-local libuv prefix is
// added to the include path; the helper never calls libuv, so nothing is linked.
func buildCrossLanguageHelper(t *testing.T) string {
	t.Helper()
	if _, err := exec.LookPath("cc"); err != nil {
		t.Skip("cc not available")
	}
	root := repoRoot(t)
	// W1-02c deleted the C POSIX SHM shadow; the C-side ABI this helper checks
	// no longer exists. W1-03 retires go/pkg/shm.
	if _, err := os.Stat(filepath.Join(root, "modules", "edge_core", "include", "datahub_shm.h")); err != nil {
		t.Skip("C SHM shadow header removed by W1-02c; go/pkg/shm retires in W1-03")
	}
	uvHeaders, err := filepath.Glob(filepath.Join(root, ".local", "linux-*", "include", "uv.h"))
	if err != nil || len(uvHeaders) == 0 {
		t.Skip("libuv headers not found under .local/linux-*/include")
	}
	uvInclude := filepath.Dir(uvHeaders[0])
	// Prefer the host architecture's prefix when the repo carries several.
	hostArch := map[string]string{"amd64": "x86_64", "arm64": "aarch64"}[runtime.GOARCH]
	for _, uvHeader := range uvHeaders {
		if hostArch != "" && strings.Contains(uvHeader, string(filepath.Separator)+"linux-"+hostArch+string(filepath.Separator)) {
			uvInclude = filepath.Dir(uvHeader)
			break
		}
	}
	dir := t.TempDir()
	src := filepath.Join(dir, "shm_peer.c")
	bin := filepath.Join(dir, "shm_peer")
	if err := os.WriteFile(src, []byte(cHelperSource), 0o600); err != nil {
		t.Fatal(err)
	}
	args := []string{
		"-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
		"-I", filepath.Join(root, "modules", "edge_core", "include"),
		"-I", filepath.Join(root, "foundation", "include"),
		"-I", uvInclude,
		"-o", bin, src,
	}
	if out, err := exec.Command("cc", args...).CombinedOutput(); err != nil {
		t.Fatalf("build helper (cc %s): %v\n%s", strings.Join(args, " "), err, out)
	}
	t.Logf("helper built: cc %s", strings.Join(args, " "))
	return bin
}

func shmTestName(t *testing.T) string {
	t.Helper()
	return fmt.Sprintf("go_xlang_%d_%d", os.Getpid(), time.Now().UnixNano())
}

func removeShm(t *testing.T, name string) {
	t.Cleanup(func() { os.Remove("/dev/shm/edgeos_shadow_" + name) })
}

func runHelper(t *testing.T, bin string, args ...string) string {
	t.Helper()
	out, err := exec.Command(bin, args...).CombinedOutput()
	if err != nil {
		t.Fatalf("helper %s: %v\n%s", strings.Join(args, " "), err, out)
	}
	return strings.TrimSpace(string(out))
}

// TestGoReadsCWrittenSegment proves the Go reader attaches to a segment whose
// header and pipe_msg_t slot were written by C using the real header.
func TestGoReadsCWrittenSegment(t *testing.T) {
	helper := buildCrossLanguageHelper(t)
	// Capacity 0 accepts the segment's recorded capacity, which is what
	// consumers of the real DataHub must do (IEMS creates 135168 slots).
	for _, capacity := range []uint32{8, 4096} {
		t.Run(fmt.Sprintf("capacity_%d", capacity), func(t *testing.T) {
			name := shmTestName(t)
			removeShm(t, name)
			out := runHelper(t, helper, "create", name, fmt.Sprint(capacity), "7", "42.5", "424242")
			t.Logf("C create: %s", out)

			m, err := OpenShadowMatrix(name, 0)
			if err != nil {
				t.Fatalf("Go attach to C segment: %v", err)
			}
			defer m.Close()
			if m.header.Capacity != capacity || uint32(len(m.data)) != capacity {
				t.Fatalf("attached capacity = header %d / data %d, want %d",
					m.header.Capacity, len(m.data), capacity)
			}

			msg, err := m.ReadTag(0)
			if err != nil {
				t.Fatal(err)
			}
			if msg.TagID != 7 || msg.DeviceID != 9 || msg.Quality != 2 || msg.Timestamp != 424242 {
				t.Fatalf("C header fields = tag %d device %d quality %d ts %d, want 7/9/2/424242",
					msg.TagID, msg.DeviceID, msg.Quality, msg.Timestamp)
			}
			if f, i := msg.Scalar(); f != 42.5 || i != -7 {
				t.Fatalf("C payload = (%v, %v), want (42.5, -7)", f, i)
			}
			if m.header.ABIVersion != ShmABIVersion || m.header.Generation == 0 {
				t.Fatalf("attached header = %+v, want ABI %d with nonzero generation", m.header, ShmABIVersion)
			}
		})
	}
}

// TestCReadsGoCreatedSegment proves a Go-created ABI 2 segment passes the C
// attach conditions and that C reads the Go-written pipe_msg_t payload.
func TestCReadsGoCreatedSegment(t *testing.T) {
	helper := buildCrossLanguageHelper(t)
	name := shmTestName(t)
	removeShm(t, name)

	m, err := CreateOrOpenShadowMatrix(name, 8)
	if err != nil {
		t.Fatal(err)
	}
	defer m.Close()
	if err := m.WriteTag(0, 42.5, 4242); err != nil {
		t.Fatal(err)
	}
	out := runHelper(t, helper, "verify", name, "0", "42.5", "4242")
	t.Logf("C verify: %s", out)
}

// TestAttachRejectsInvalidABI2Header corrupts one header field through the C
// helper and proves Go rejects the segment instead of treating it as legacy.
func TestAttachRejectsInvalidABI2Header(t *testing.T) {
	helper := buildCrossLanguageHelper(t)
	cases := []struct {
		field    string
		capacity uint32
		wantErr  string
	}{
		{"abi", 8, "abi_version"},
		{"header_size", 8, "header_size"},
		{"capacity", 0, "size"}, // capacity+1 breaks data_offset + capacity*record_size == size
		{"generation", 8, "generation"},
		{"record_size", 8, "record_size"},
	}
	for _, tc := range cases {
		t.Run(tc.field, func(t *testing.T) {
			name := shmTestName(t)
			removeShm(t, name)
			runHelper(t, helper, "create", name, "8", "7", "42.5", "424242")
			runHelper(t, helper, "corrupt", name, tc.field)

			m, err := OpenShadowMatrix(name, tc.capacity)
			if err == nil {
				m.Close()
				t.Fatalf("OpenShadowMatrix accepted a segment with corrupt %s", tc.field)
			}
			if !strings.Contains(err.Error(), tc.wantErr) {
				t.Fatalf("error %q does not name the failed %s check", err, tc.wantErr)
			}
			t.Logf("rejected corrupt %s: %v", tc.field, err)
			if strings.Contains(err.Error(), "legacy") {
				t.Fatalf("ABI %d segment was reinterpreted as legacy: %v", ShmABIVersion, err)
			}
		})
	}
}

func TestCrossLanguageConcurrentSeqlock(t *testing.T) {
	helper := buildCrossLanguageHelper(t)
	name := shmTestName(t)
	removeShm(t, name)
	matrix, err := CreateOrOpenShadowMatrix(name, 4)
	if err != nil {
		t.Fatal(err)
	}
	defer matrix.Close()
	if err := matrix.WriteTag(0, 1.0, 0); err != nil {
		t.Fatal(err)
	}

	writer := exec.Command(helper, "write", name, "200000")
	if err := writer.Start(); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 200000; i++ {
		msg, err := matrix.ReadTag(0)
		if err != nil {
			t.Fatalf("read while C writes: %v", err)
		}
		v, _ := msg.Scalar()
		if v != 1.0 && v != 2.0 {
			t.Fatalf("torn read from C writer: %v", v)
		}
	}
	if err := writer.Wait(); err != nil {
		t.Fatalf("C writer: %v", err)
	}

	reader := exec.Command(helper, "read", name, "200000")
	if err := reader.Start(); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 200000; i++ {
		v := 1.0
		if i&1 != 0 {
			v = 2.0
		}
		if err := matrix.WriteTag(0, v, uint64(i)); err != nil {
			t.Fatalf("write while C reads: %v", err)
		}
	}
	if err := reader.Wait(); err != nil {
		t.Fatalf("C reader: %v", err)
	}
}
