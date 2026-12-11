package j2kfetch

// Compares the Go binding's output with the native j2k_fetch tool's, for
// files, memory, a custom reader and HTTP (tests/range_server.py), and checks
// goroutines and errors. J2K_FETCH_TOOL names the native tool (default:
// ../../build/j2k_fetch).

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"testing"
)

var root, _ = filepath.Abs(filepath.Join("..", ".."))

func data(name string) string { return filepath.Join(root, "tests", "data", name) }

func native(t *testing.T, name string, discard uint32, f Format) []byte {
	t.Helper()
	tool := os.Getenv("J2K_FETCH_TOOL")
	if tool == "" {
		tool = filepath.Join(root, "build", "j2k_fetch")
	}
	out := filepath.Join(t.TempDir(), "out.j2c")
	if f == JPH {
		out = filepath.Join(t.TempDir(), "out.jph")
	}
	args := []string{data(name), "-d", fmt.Sprint(discard), "-o", out, "--whole-below", "0", "--fixed"}
	if f == Part1 {
		args = append(args, "--part1")
	}
	if b, err := exec.Command(tool, args...).CombinedOutput(); err != nil {
		t.Fatalf("native j2k_fetch: %v\n%s", err, b)
	}
	b, err := os.ReadFile(out)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func fixed(discard uint32, f Format) Options {
	o := Discard(discard)
	o.Format = f
	o.WholeFileBelow = 0
	o.Adaptive = false
	return o
}

func startServer(t *testing.T) string {
	t.Helper()
	cmd := exec.Command("python3", filepath.Join(root, "tests", "range_server.py"), filepath.Join(root, "tests", "data"), "0")
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { cmd.Process.Kill(); cmd.Wait() })
	line, err := bufio.NewReader(stdout).ReadString('\n')
	if err != nil {
		t.Fatal(err)
	}
	m := regexp.MustCompile(`127\.0\.0\.1:(\d+)`).FindStringSubmatch(line)
	if m == nil {
		t.Fatalf("range_server: %q", line)
	}
	return "http://127.0.0.1:" + m[1]
}

type bytesReader struct {
	*bytes.Reader
	calls int
}

func (r *bytesReader) ReadAt(p []byte, off int64) (int, error) {
	r.calls++
	return r.Reader.ReadAt(p, off)
}

var cases = []struct {
	name    string
	discard uint32
	format  Format
}{
	{"lrcp_7layers_512.j2k", 2, HTJ2K}, {"lrcp_7layers_512.j2k", 4, Part1}, {"lrcp_7layers_512.j2k", 1, JPH},
	{"rgba_lrcp.j2k", 3, HTJ2K}, {"opj_lrcp_tiles_plt.j2k", 2, HTJ2K}, {"lrcp_sop_eph.j2k", 3, Part1},
	{"rlcp_layers.j2k", 2, HTJ2K}, {"lrcp_tiles.jp2", 1, HTJ2K},
}

func TestIdenticalToNative(t *testing.T) {
	if !HasHTTP() || Version() == "" {
		t.Fatal("no HTTP support or version")
	}
	base := startServer(t)
	for _, c := range cases {
		want := native(t, c.name, c.discard, c.format)
		raw, _ := os.ReadFile(data(c.name))
		o := fixed(c.discard, c.format)
		reader := &bytesReader{Reader: bytes.NewReader(raw)}
		sources := []struct {
			label string
			run   func() (*Image, error)
		}{
			{"file", func() (*Image, error) { return FetchFile(data(c.name), o) }},
			{"memory", func() (*Image, error) { return FetchMemory(raw, o) }},
			{"reader", func() (*Image, error) { return FetchReader(reader, o) }},
			{"http", func() (*Image, error) { return FetchURL(base+"/range/"+c.name, o) }},
			{"Fetch(file URL)", func() (*Image, error) { return Fetch("file://"+data(c.name), o) }},
		}
		for _, s := range sources {
			img, err := s.run()
			if err != nil {
				t.Fatalf("%s %s: %v", c.name, s.label, err)
			}
			if !bytes.Equal(img.Data, want) {
				t.Errorf("%s d=%d %d %s: differs from native", c.name, c.discard, c.format, s.label)
			}
			wantOrder := "LRCP"
			if strings.HasPrefix(c.name, "rlcp") {
				wantOrder = "RLCP"
			}
			if img.Progression != wantOrder || img.Layers == 0 || img.LevelsBefore-img.LevelsAfter != c.discard || img.Reason == "" {
				t.Errorf("%s %s: progression %q, %d layers, levels %d -> %d, reason %q", c.name, s.label,
					img.Progression, img.Layers, img.LevelsBefore, img.LevelsAfter, img.Reason)
			}
			if img.Width == 0 || img.Height == 0 {
				t.Errorf("%s %s: no size", c.name, s.label)
			}
			if s.label == "reader" && int(img.Requests) != reader.calls {
				t.Errorf("%s: %d requests reported, %d made", c.name, img.Requests, reader.calls)
			}
		}
	}
}

func TestAdaptiveWalkReadsLess(t *testing.T) {
	base := startServer(t)
	img, err := FetchURL(base+"/range/lrcp_7layers_512.j2k", Discard(3))
	if err != nil {
		t.Fatal(err)
	}
	if img.BytesRead >= img.SourceSize || img.Strategy == "" {
		t.Errorf("read %d of %d (%s)", img.BytesRead, img.SourceSize, img.Strategy)
	}
}

func TestGoroutines(t *testing.T) {
	base := startServer(t)
	want := native(t, "lrcp_7layers_512.j2k", 2, HTJ2K)
	var wg sync.WaitGroup
	errs := make(chan error, 8)
	for k := 0; k < 8; k++ {
		wg.Add(1)
		go func(k int) {
			defer wg.Done()
			src := data("lrcp_7layers_512.j2k")
			if k%2 == 1 {
				src = base + "/range/lrcp_7layers_512.j2k"
			}
			img, err := Fetch(src, fixed(2, HTJ2K))
			if err == nil && !bytes.Equal(img.Data, want) {
				err = fmt.Errorf("fetch %d differs", k)
			}
			errs <- err
		}(k)
	}
	wg.Wait()
	close(errs)
	for err := range errs {
		if err != nil {
			t.Error(err)
		}
	}
}

type failingReader struct{}

func (failingReader) ReadAt([]byte, int64) (int, error) { return 0, errors.New("network down") }
func (failingReader) Size() int64                       { return -1 }

type panickingReader struct{}

func (panickingReader) ReadAt([]byte, int64) (int, error) { panic("boom") }
func (panickingReader) Size() int64                       { return -1 }

func TestUnreducedFallback(t *testing.T) {
	o := Discard(1)
	if _, err := FetchFile(data("tilepart_cod.j2k"), o); err == nil || !strings.Contains(err.Error(), "tile-part") {
		t.Errorf("tile-part COD without the fallback: %v", err)
	}
	o.UnreducedFallback = true
	o.Progression = ProgressionRLCP
	img, err := FetchFile(data("tilepart_cod.j2k"), o)
	if err != nil || img.Reduced || img.Strategy != "whole_file_unreduced" || img.Width != 256 {
		t.Errorf("tile-part COD with the fallback: %v %+v", err, img)
	}
	if img, err := FetchFile(data("lrcp_layers.j2k"), o); err != nil || !img.Reduced || img.Width != 128 {
		t.Errorf("a supported file is still reduced: %v", err)
	}
}

func TestLayerLadder(t *testing.T) {
	o := Discard(2)
	o.Format = Part1
	o.WholeFileBelow = 0
	exact, err := FetchFile(data("sl_ladder_512.j2k"), o)
	if err != nil || !exact.LayerLadder || exact.Strategy != "ladder" || exact.LayersKept != 5 {
		t.Fatalf("ladder: %v %+v", err, exact)
	}
	o.UseLayerLadder = false
	walked, err := FetchFile(data("sl_ladder_512.j2k"), o)
	if err != nil || walked.Strategy != "walk" || !bytes.Equal(walked.Data, exact.Data) {
		t.Errorf("walk: %v %s", err, walked.Strategy)
	}
	o.UseLayerLadder = true
	o.Approximate = true
	approx, err := FetchFile(data("sl_ladder_512.j2k"), o)
	if err != nil || approx.LayersKept != 4 || approx.BytesRead >= exact.BytesRead {
		t.Errorf("approximate: %v %+v", err, approx)
	}
	o.Approximate = false
	o.MaxLayers = 2
	if img, err := FetchFile(data("sl_ladder_512.j2k"), o); err != nil || img.LayersKept != 2 {
		t.Errorf("MaxLayers: %v", err)
	}
}

func TestErrors(t *testing.T) {
	base := startServer(t)
	o := Discard(1)
	check := func(label, want string, img *Image, err error) {
		t.Helper()
		var e *Error
		if err == nil || img != nil || !errors.As(err, &e) {
			t.Errorf("%s: expected an *Error, got %v", label, err)
		} else if !regexp.MustCompile(want).MatchString(e.Message) {
			t.Errorf("%s: unexpected message %q", label, e.Message)
		}
	}
	img, err := FetchMemory(make([]byte, 100), o)
	check("junk", "JPEG 2000", img, err)
	img, err = FetchFile("/nonexistent/nope.j2k", o)
	check("missing file", `nope\.j2k`, img, err)
	img, err = FetchURL(base+"/range/nope.j2k", o)
	check("404", "404", img, err)
	img, err = FetchFile(data("opj_rpcl.j2k"), o)
	check("RPCL", "RPCL|progression", img, err)
	img, err = FetchReader(failingReader{}, o)
	check("reader error", "network down", img, err)
	img, err = FetchReader(panickingReader{}, o)
	check("reader panic", "panicked", img, err)
	img, err = FetchURL("http://a\x00b", o)
	check("NUL", "NUL", img, err)
}
