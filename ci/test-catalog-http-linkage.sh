#!/bin/sh
set -eu

binary=${1:?usage: $0 <macOS-binary> <pulp-sdk-prefix>}
sdk=${2:?usage: $0 <macOS-binary> <pulp-sdk-prefix>}

test -f "$binary"
test -f "$sdk/lib/cmake/Pulp/PulpTargets.cmake"
otool_output=$(otool -L "$binary" 2>&1) || {
  echo "FAIL: otool could not inspect $binary" >&2
  printf '%s\n' "$otool_output" >&2
  exit 1
}
dependency_rows=$(printf '%s\n' "$otool_output" | tail -n +2)
if ! printf '%s\n' "$dependency_rows" | grep -Eq '^[[:space:]]+[^[:space:]].*\.dylib'; then
  echo "FAIL: otool produced no dependency rows for $binary" >&2
  printf '%s\n' "$otool_output" >&2
  exit 1
fi
if printf '%s\n' "$dependency_rows" | grep -q 'libcurl'; then
  echo "FAIL: $binary still links libcurl" >&2
  exit 1
fi
# The plug-in's own send() keeps a reset connection from ending the host.
imports=$(nm -u "$binary") || {
  echo "FAIL: nm could not inspect $binary" >&2
  exit 1
}
if printf '%s\n' "$imports" | grep -Eq '(^|[[:space:]])_send$'; then
  echo "FAIL: $binary imports the system send() for its network code" >&2
  exit 1
fi
exports=$(nm -gU "$binary") || {
  echo "FAIL: nm could not list the exports of $binary" >&2
  exit 1
}
if printf '%s\n' "$exports" | grep -Eq '[[:space:]]_send$'; then
  echo "FAIL: $binary exports its own send()" >&2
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
