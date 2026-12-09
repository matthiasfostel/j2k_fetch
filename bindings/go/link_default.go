//go:build !j2kfetch_external

package j2kfetch

// Links the static libraries of a CMake build in the repository's build
// folder (cmake -B build). Build with -tags j2kfetch_external and set
// CGO_LDFLAGS to link a build somewhere else.

/*
#cgo LDFLAGS: -L${SRCDIR}/../../build -L${SRCDIR}/../../build/third_party/OpenHTJ2K
#cgo LDFLAGS: -lj2kfetch_c_static -lj2kfetch -lj2k_fetch_http -lj2k_fetch_core -lopenhtj2k -lcurl
#cgo linux LDFLAGS: -lstdc++ -lpthread -lm
#cgo darwin LDFLAGS: -lc++
*/
import "C"
