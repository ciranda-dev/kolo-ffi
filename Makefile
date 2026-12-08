# The task runner of every language package: `make test` checks Go, C and JavaScript.
GO ?= go
# Go has no race detector on windows/arm64.
RACE ?= $(if $(filter windows/arm64,$(shell $(GO) env GOOS)/$(shell $(GO) env GOARCH)),,-race)

UNAME := $(shell uname)
ifeq ($(UNAME),Darwin)
SHARED = libkolo.dylib
# Go names the library by its bare file name; @rpath lets a program find it next to itself.
SHARED_LDFLAGS = -extldflags=-Wl,-install_name,@rpath/libkolo.dylib
else ifneq (,$(findstring _NT,$(UNAME))$(filter Windows_NT,$(OS)))
SHARED = libkolo.dll
# A program links the DLL through this import library; the path is absolute because the linker runs in a temporary folder.
SHARED_LDFLAGS = -extldflags=-Wl,--out-implib,$(CURDIR)/build/libkolo.dll.a
else
SHARED = libkolo.so
endif

.PHONY: test go lib js

test: go js

go:
	test -z "$$(gofmt -l .)"
	$(GO) vet ./...
	$(GO) test $(RACE) ./...

lib:
	$(GO) build -buildmode=c-archive -trimpath -o build/libkolo.a .
	$(GO) build -buildmode=c-shared -trimpath -ldflags="$(SHARED_LDFLAGS)" -o build/$(SHARED) .

js:
	cd js && npm ci && npm run build && npm test && npm run test:electron
