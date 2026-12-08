#!/bin/sh
set -eu
cd "$(dirname "$0")/../server"
mkdir -p ../build
CGO_ENABLED=0 go build -trimpath -ldflags='-s -w' -o ../build/share-relay .
