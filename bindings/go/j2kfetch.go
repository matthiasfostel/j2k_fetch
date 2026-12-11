// Package j2kfetch fetches a JPEG 2000 image at a discard level over HTTP
// Range requests, reading only the bytes that level needs, and transcodes it
// to HTJ2K.
//
//	img, err := j2kfetch.FetchURL("http://cdn.example/texture?id=...", j2kfetch.Discard(2))
//
// The calls block while they download and transcode; they are safe to call
// from several goroutines at once.
package j2kfetch

/*
#cgo CFLAGS: -I${SRCDIR}/../../include
#include <stdlib.h>
#include "j2k_fetch/j2k_fetch.h"

extern int64_t goJ2kfRead(void* user, uint64_t offset, uint64_t length, uint8_t* out,
                          uint64_t* total_size, char* err, size_t err_len);
static j2kf_result* fetch_go_reader(uintptr_t handle, const j2kf_options* o, char* err, size_t err_len) {
	return j2kf_fetch_callback(goJ2kfRead, (void*)handle, o, err, err_len);
}
*/
import "C"

import (
	"errors"
	"io"
	"runtime/cgo"
	"strings"
	"unsafe"
)

// Format is what Image.Data holds.
type Format uint32

const (
	HTJ2K Format = C.J2KF_FORMAT_HTJ2K // an HTJ2K codestream
	JPH   Format = C.J2KF_FORMAT_JPH   // HTJ2K in a JPH file
	Part1 Format = C.J2KF_FORMAT_PART1 // the reduced Part 1 codestream, not transcoded
)

// Options for a fetch. DefaultOptions gives the library's defaults.
type Options struct {
	Discard           uint32 // resolution levels to discard: 2^Discard times smaller
	Format            Format
	KeepLayers        bool   // keep the quality layers in the HTJ2K output
	Threads           uint32 // transcoder threads; 0 = all hardware threads
	WholeFile         bool   // always download the whole file
	Adaptive          bool   // size reads and switch strategy from measured timings
	ReadAhead         uint64 // bytes read past each packet header (the start, when adaptive)
	MaxReadAhead      uint64
	FirstRead         uint64 // size of the first read, for the main header
	WholeFileBelow    uint64 // download files up to this size whole
	MinDiscardForWalk uint32 // below this discard level, download the whole file
	MaxWalkRequests   uint32 // fetch the rest of a tile after this many walk requests
	// Progression order of the HTJ2K output: ProgressionInput (the input's), ProgressionLRCP
	// or ProgressionRLCP (resolutions first)
	Progression Progression
	// When the reduction can't handle the file (tile-part COD/COC/POC/PPT, PPM, POC, an order
	// other than LRCP / RLCP, ...), return it whole, at full size, instead of failing
	// (Image.Reduced is then false)
	UnreducedFallback bool
	// When the file's layers have the sizes the Second Life viewer gives them,
	// read the layers below the last one in one request (default true; the
	// output is the same)
	UseLayerLadder bool
	// Keep at most this many quality layers (0: all; fewer bytes, lower quality)
	MaxLayers uint32
	// For a file with the Second Life layer sizes, drop the top ceil(discard/2)
	// layers (fewer bytes, slightly lower quality than a full decode)
	Approximate bool
}

// Progression is the progression order of the HTJ2K output.
type Progression int32

const (
	ProgressionInput Progression = -1
	ProgressionLRCP  Progression = 0
	ProgressionRLCP  Progression = 1
)

func cDefaults() C.j2kf_options {
	var o C.j2kf_options
	C.j2kf_options_init(&o)
	return o
}

// DefaultOptions returns the library's defaults (discard 0, HTJ2K).
func DefaultOptions() Options {
	o := cDefaults()
	return Options{
		Discard: uint32(o.discard), Format: Format(o.format), KeepLayers: o.keep_layers != 0,
		Threads: uint32(o.threads), WholeFile: o.force_whole_file != 0, Adaptive: o.adaptive != 0,
		ReadAhead: uint64(o.read_ahead), MaxReadAhead: uint64(o.max_read_ahead), FirstRead: uint64(o.first_read),
		WholeFileBelow: uint64(o.whole_file_below), MinDiscardForWalk: uint32(o.min_discard_for_walk),
		MaxWalkRequests: uint32(o.max_walk_requests), Progression: Progression(o.progression),
		UnreducedFallback: o.unreduced_fallback != 0, UseLayerLadder: o.use_layer_ladder != 0,
		MaxLayers: uint32(o.max_layers), Approximate: o.approximate != 0,
	}
}

// Discard returns the defaults at a discard level.
func Discard(discard uint32) Options {
	o := DefaultOptions()
	o.Discard = discard
	return o
}

func b32(b bool) C.uint32_t {
	if b {
		return 1
	}
	return 0
}

func (opt Options) c() C.j2kf_options {
	o := cDefaults()
	o.discard = C.uint32_t(opt.Discard)
	o.format = C.uint32_t(opt.Format)
	o.keep_layers = b32(opt.KeepLayers)
	o.threads = C.uint32_t(opt.Threads)
	o.force_whole_file = b32(opt.WholeFile)
	o.adaptive = b32(opt.Adaptive)
	o.read_ahead = C.uint64_t(opt.ReadAhead)
	o.max_read_ahead = C.uint64_t(opt.MaxReadAhead)
	o.first_read = C.uint64_t(opt.FirstRead)
	o.whole_file_below = C.uint64_t(opt.WholeFileBelow)
	o.min_discard_for_walk = C.uint32_t(opt.MinDiscardForWalk)
	o.max_walk_requests = C.uint32_t(opt.MaxWalkRequests)
	o.progression = C.int32_t(opt.Progression)
	o.unreduced_fallback = b32(opt.UnreducedFallback)
	o.use_layer_ladder = b32(opt.UseLayerLadder)
	o.max_layers = C.uint32_t(opt.MaxLayers)
	o.approximate = b32(opt.Approximate)
	return o
}

// Image is a fetched image and what fetching it took.
type Image struct {
	Data         []byte // the output file, in the requested Format
	Width        uint32
	Height       uint32
	SourceSize   uint64 // size of the source file
	BytesRead    uint64 // bytes downloaded (or read)
	Requests     uint32
	Strategy     string  // "whole_file", "walk", "ladder", "walk+rest", "ladder+rest" or "whole_file_unreduced"
	Reduced      bool    // false: UnreducedFallback returned the whole file at full size
	RTTMillis    float64 // the link the walk measured (0 when not measured)
	Bandwidth    float64 // bytes per second (0 when not measured)
	ReadAhead    uint64  // the last read-ahead
	SwitchReason string  // why the walk fetched the rest of a tile ("" if it did not)
	Progression  string  // progression order of the source: "LRCP" or "RLCP"
	Layers       uint32  // quality layers in the source
	LevelsBefore uint32  // decomposition levels in the source
	LevelsAfter  uint32  // decomposition levels in the output
	Reason       string  // why the strategy was chosen
	LayersKept   uint32  // quality layers in the output (fewer when MaxLayers or Approximate dropped some)
	LayerLadder  bool    // the source had the Second Life viewer's layer sizes
}

// Error is an HTTP or read failure, a file the library cannot read, or an
// unsupported progression order.
type Error struct{ Message string }

func (e *Error) Error() string { return e.Message }

const errLen = 1024

func finish(r *C.j2kf_result, err []byte) (*Image, error) {
	if r == nil {
		msg := string(err)
		if i := strings.IndexByte(msg, 0); i >= 0 {
			msg = msg[:i]
		}
		if msg == "" {
			msg = "j2k_fetch failed"
		}
		return nil, &Error{msg}
	}
	defer C.j2kf_result_free(r)
	img := &Image{
		Width: uint32(C.j2kf_result_width(r)), Height: uint32(C.j2kf_result_height(r)),
		SourceSize: uint64(C.j2kf_result_source_size(r)), BytesRead: uint64(C.j2kf_result_bytes_read(r)),
		Requests: uint32(C.j2kf_result_requests(r)), Strategy: C.GoString(C.j2kf_result_strategy(r)),
		RTTMillis: float64(C.j2kf_result_rtt_ms(r)), Bandwidth: float64(C.j2kf_result_bandwidth(r)),
		ReadAhead: uint64(C.j2kf_result_read_ahead(r)), SwitchReason: C.GoString(C.j2kf_result_switch_reason(r)),
		Progression: C.GoString(C.j2kf_result_progression(r)), Layers: uint32(C.j2kf_result_layers(r)),
		LevelsBefore: uint32(C.j2kf_result_levels_before(r)), LevelsAfter: uint32(C.j2kf_result_levels_after(r)),
		Reason: C.GoString(C.j2kf_result_reason(r)), Reduced: C.j2kf_result_reduced(r) != 0,
		LayersKept: uint32(C.j2kf_result_layers_kept(r)), LayerLadder: C.j2kf_result_layer_ladder(r) != 0,
	}
	if size := C.j2kf_result_size(r); size > 0 {
		img.Data = C.GoBytes(unsafe.Pointer(C.j2kf_result_data(r)), C.int(size))
	}
	return img, nil
}

func errPtr(b []byte) *C.char { return (*C.char)(unsafe.Pointer(&b[0])) }

// FetchURL fetches an http:// or https:// URL with Range requests (libcurl).
func FetchURL(url string, opt Options) (*Image, error) {
	if strings.IndexByte(url, 0) >= 0 {
		return nil, &Error{"the URL contains a NUL byte"}
	}
	cs := C.CString(url)
	defer C.free(unsafe.Pointer(cs))
	o := opt.c()
	err := make([]byte, errLen)
	return finish(C.j2kf_fetch_url(cs, &o, errPtr(err), errLen), err)
}

// FetchFile reads a local file, only the parts the discard level needs.
func FetchFile(path string, opt Options) (*Image, error) {
	if strings.IndexByte(path, 0) >= 0 {
		return nil, &Error{"the path contains a NUL byte"}
	}
	cs := C.CString(path)
	defer C.free(unsafe.Pointer(cs))
	o := opt.c()
	err := make([]byte, errLen)
	return finish(C.j2kf_fetch_file(cs, &o, errPtr(err), errLen), err)
}

// FetchMemory reduces and transcodes a file already in memory.
func FetchMemory(data []byte, opt Options) (*Image, error) {
	o := opt.c()
	err := make([]byte, errLen)
	var p *C.uint8_t
	if len(data) > 0 {
		p = (*C.uint8_t)(C.CBytes(data))
		defer C.free(unsafe.Pointer(p))
	}
	return finish(C.j2kf_fetch_memory(p, C.size_t(len(data)), &o, errPtr(err), errLen), err)
}

// RangeReader is a source of byte ranges for FetchReader: your own HTTP
// client, a cache, an archive. ReadAt follows io.ReaderAt (io.EOF at the
// end); Size returns the resource's size, or -1 while it is unknown.
type RangeReader interface {
	io.ReaderAt
	Size() int64
}

type callback struct{ reader RangeReader }

func isEOF(err error) bool { return errors.Is(err, io.EOF) }

// FetchReader fetches through your own reader; an error it returns (other
// than io.EOF) ends the fetch with its message.
func FetchReader(reader RangeReader, opt Options) (*Image, error) {
	h := cgo.NewHandle(&callback{reader})
	defer h.Delete()
	o := opt.c()
	err := make([]byte, errLen)
	return finish(C.fetch_go_reader(C.uintptr_t(h), &o, errPtr(err), errLen), err)
}

// Fetch fetches a URL, a path or a file:// URL.
func Fetch(source string, opt Options) (*Image, error) {
	lower := strings.ToLower(source)
	switch {
	case strings.HasPrefix(lower, "http://"), strings.HasPrefix(lower, "https://"):
		return FetchURL(source, opt)
	case strings.HasPrefix(source, "file://"):
		return FetchFile(strings.TrimPrefix(source, "file://"), opt)
	}
	return FetchFile(source, opt)
}

// HasHTTP reports whether FetchURL is available (built with libcurl).
func HasHTTP() bool { return C.j2kf_has_http() != 0 }

// Version is the library's version.
func Version() string { return C.GoString(C.j2kf_version()) }
