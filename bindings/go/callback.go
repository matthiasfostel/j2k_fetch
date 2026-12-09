package j2kfetch

/*
#include <stdint.h>
#include <stddef.h>
*/
import "C"

import (
	"runtime/cgo"
	"unsafe"
)

//export goJ2kfRead
func goJ2kfRead(user unsafe.Pointer, offset C.uint64_t, length C.uint64_t, out *C.uint8_t,
	total *C.uint64_t, errBuf *C.char, errLen C.size_t) (n C.int64_t) {
	cb := cgo.Handle(uintptr(user)).Value().(*callback)
	defer func() {
		if r := recover(); r != nil {
			writeErr(errBuf, errLen, "the reader panicked")
			n = -1
		}
	}()
	var buf []byte
	if length > 0 {
		buf = unsafe.Slice((*byte)(unsafe.Pointer(out)), int(length))
	}
	got, err := cb.reader.ReadAt(buf, int64(offset))
	if got > 0 || err == nil || isEOF(err) {
		if size := cb.reader.Size(); size >= 0 {
			*total = C.uint64_t(size)
		}
		return C.int64_t(got)
	}
	writeErr(errBuf, errLen, err.Error())
	return -1
}

func writeErr(buf *C.char, size C.size_t, msg string) {
	if buf == nil || size == 0 {
		return
	}
	dst := unsafe.Slice((*byte)(unsafe.Pointer(buf)), int(size))
	n := copy(dst[:len(dst)-1], msg)
	dst[n] = 0
}
