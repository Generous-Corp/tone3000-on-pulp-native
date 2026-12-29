#!/bin/sh
set -eu

binary=${1:?usage: $0 <macOS-binary> <pulp-sdk-prefix>}
sdk=${2:?usage: $0 <macOS-binary> <pulp-sdk-prefix>}

test -f "$binary"
test -f "$sdk/lib/cmake/Pulp/PulpTargets.cmake"
if otool -L "$binary" | grep -q 'libcurl'; then
  echo "FAIL: $binary still links libcurl" >&2
  exit 1
fi
if ! grep -q 'Pulp::mbedtls' "$sdk/lib/cmake/Pulp/PulpTargets.cmake"; then
  echo "FAIL: Pulp runtime target is missing its mbedTLS dependency" >&2
  exit 1
fi
if ! test -s "$sdk/lib/libmbedtls.a"; then
  echo "FAIL: Pulp mbedTLS archive is missing" >&2
  exit 1
fi
echo "PASS: $binary has no libcurl dependency and Pulp runtime keeps mbedTLS TLS support"
