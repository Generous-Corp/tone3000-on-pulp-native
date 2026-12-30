#!/bin/sh
set -eu

# Keep account/settings navigation side-effect free. Catalog authentication is
# started only when the user enters the catalog or explicitly chooses Login.
script_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
cd "$script_dir/.."
python3 - <<'PY'
from pathlib import Path

source = Path("native/src/LevelControls.hpp").read_text()
menu_start = source.index("  void showAccountMenu()")
menu_end = source.index("  void beginCatalogSignIn()", menu_start)
menu = source[menu_start:menu_end]
if "refreshCatalogAuth" in menu:
    raise SystemExit("showAccountMenu enqueues catalog auth work")

catalog_start = source.index("  void openCatalog(")
catalog_end = source.index("  void searchCatalog()", catalog_start)
catalog = source[catalog_start:catalog_end]
if "refreshCatalogAuth(CatalogActivity::catalogAction)" not in catalog:
    raise SystemExit("openCatalog no longer starts the explicit catalog auth refresh")

# Session tests use an in-memory store. Guard the macOS implementation too.
store = Path("native/src/CatalogKeychain.cpp").read_text()
hint_start = store.index("  Read savedSignInHint() const override")
hint = store[hint_start:store.index("  Read read(", hint_start)]
if any(key not in hint for key in ("kSecClassGenericPassword", "kSecAttrAccount", "kSecAttrService",
                                  "kSecUseAuthenticationUIFail", "SecItemCopyMatching(query, nullptr)")):
    raise SystemExit("account hint must be a scoped, non-interactive existence check")
if any(key in hint for key in ("SecKeychainFind", "kSecReturnData", "kSecValueData", "read(")):
    raise SystemExit("account hint must not request a password")

print("PASS: account menu does not enqueue catalog auth; catalog entry remains explicit")
PY
