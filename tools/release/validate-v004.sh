#!/usr/bin/env bash
set -euo pipefail

usage() { echo "usage: $0 <installer.pkg> [expected-source-sha]" >&2; exit 2; }
[[ $# -ge 1 && $# -le 2 ]] || usage
PKG=$1
EXPECTED_SOURCE=${2:-}
[[ -f "$PKG" ]] || { echo "FAIL: installer does not exist: $PKG" >&2; exit 1; }
command -v pkgutil >/dev/null || { echo "FAIL: pkgutil unavailable" >&2; exit 1; }
command -v xar >/dev/null || { echo "FAIL: xar unavailable" >&2; exit 1; }
TMP=$(mktemp -d "${TMPDIR:-/tmp}/tone3000-v004-validate.XXXXXX")
cleanup() { find "$TMP" -depth -delete 2>/dev/null || true; }
trap cleanup EXIT

fail=0
check() { if "$@"; then :; else fail=1; fi; }
require_payload_format() {
  local label=$1 pattern=$2
  if find "$TMP/payload" -type f -path "$pattern" -print -quit | grep -q .; then
    echo "PASS: $label payload present"
  else
    echo "FAIL: missing $label payload ($pattern)" >&2; fail=1
  fi
}

pkgutil --expand-full "$PKG" "$TMP/expanded" >/dev/null || { echo "FAIL: pkgutil could not expand package" >&2; exit 1; }
mkdir "$TMP/payload"
while IFS= read -r -d '' archive; do
  ditto -x -k "$archive" "$TMP/payload" 2>/dev/null || tar -xf "$archive" -C "$TMP/payload" 2>/dev/null || true
done < <(find "$TMP/expanded" -type f \( -name Payload -o -name '*.tar' -o -name '*.tar.gz' \) -print0)
# pkgutil may already expose a directory when the archive is named Payload.
find "$TMP/expanded" -type f -name Payload -exec sh -c 'tar -xf "$1" -C "$2" 2>/dev/null || ditto -x -k "$1" "$2" 2>/dev/null || true' _ {} "$TMP/payload" \;

require_payload_format "AUv2" '*/Contents/MacOS/*'
require_payload_format "AUv3" '*/PlugIns/*.appex/Contents/MacOS/*'
require_payload_format "VST3" '*.vst3/Contents/MacOS/*'
require_payload_format "CLAP" '*.clap/Contents/MacOS/*'
require_payload_format "AAX" '*.aaxplugin/Contents/MacOS/*'

if find "$TMP" -type f -name '._*' -print -quit | grep -q .; then
  echo "FAIL: AppleDouble members present" >&2; fail=1
else echo "PASS: no AppleDouble members"; fi
INFO=$(find "$TMP" -type f -name 'pulp-build-info.json' -print -quit || true)
if [[ -z "$INFO" ]]; then echo "FAIL: missing pulp-build-info.json" >&2; fail=1
else
  echo "PASS: pulp-build-info.json present"
  if [[ -n "$EXPECTED_SOURCE" ]] && ! grep -Fq "$EXPECTED_SOURCE" "$INFO"; then
    echo "FAIL: build-info does not contain expected source SHA $EXPECTED_SOURCE" >&2; fail=1
  fi
fi
if grep -RInaE 'register_platform_services_exec_api|execAsync|PULP_SKP_CAPTURE_DIR|PULP_TEST_POINTER_DRAG|PULP_PARTIAL_REPAINT' "$TMP" >/dev/null 2>&1; then
  echo "FAIL: forbidden development marker found in payload" >&2; fail=1
else echo "PASS: forbidden marker scan"; fi

while IFS= read -r -d '' bundle; do
  if command -v codesign >/dev/null; then codesign --verify --deep --strict "$bundle" >/dev/null || { echo "FAIL: codesign $bundle" >&2; fail=1; }; fi
done < <(find "$TMP/payload" -type d \( -name '*.component' -o -name '*.vst3' -o -name '*.clap' -o -name '*.aaxplugin' -o -name '*.appex' \) -print0)
if command -v codesign >/dev/null; then echo "PASS: codesign verification completed"; fi
if command -v stapler >/dev/null; then
  while IFS= read -r -d '' app; do stapler validate "$app" >/dev/null || { echo "FAIL: stapler validation $app" >&2; fail=1; }; done < <(find "$TMP/payload" -type d -name '*.app' -print0)
  echo "PASS: stapler validation completed"
fi
if command -v spctl >/dev/null; then
  while IFS= read -r -d '' app; do spctl --assess --type execute "$app" >/dev/null || { echo "FAIL: Gatekeeper assessment $app" >&2; fail=1; }; done < <(find "$TMP/payload" -type d -name '*.app' -print0)
  echo "PASS: Gatekeeper assessment completed"
fi
(( fail == 0 )) || exit 1
echo "PASS: v0.0.4 installer validation"
