#!/bin/sh
set -eu

# Keep account/settings navigation side-effect free. Catalog authentication is
# started only when the user enters the catalog or explicitly chooses Login.
script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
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

print("PASS: account menu does not enqueue catalog auth; catalog entry remains explicit")
PY
