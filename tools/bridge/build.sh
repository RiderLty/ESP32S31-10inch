#!/bin/sh
# Cross-build p4bridge for every target.  Pure Go (CGO_ENABLED=0), so this
# works from any host with Go installed; results land in dist/.
set -eu
cd "$(dirname "$0")"
mkdir -p dist

build() { # GOOS GOARCH OUTPUT [GOARM]
	echo "building $3"
	CGO_ENABLED=0 GOOS="$1" GOARCH="$2" GOARM="${4:-}" \
		go build -trimpath -ldflags "-s -w" -o "dist/$3" .
}

go vet ./...
go test ./...
build linux   amd64 p4bridge-linux-amd64
build linux   arm64 p4bridge-linux-arm64
build linux   arm   p4bridge-linux-armv7 7
build windows amd64 p4bridge-windows-amd64.exe
ls -l dist
