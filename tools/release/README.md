# Release validation

Run on macOS after signing, notarizing and stapling the combined installer.
Supply the approved source and Pulp commits as full lowercase hashes, the SDK
version without a leading `v`, and the expected Apple Developer team ID.

```sh
tools/release/validate-v004.sh "$PKG" --source "$SOURCE_SHA" \
  --sdk "$SDK_VERSION" --pulp "$PULP_SHA" --team "$TEAM_ID"
```

The check inspects every component BOM and extracted bundle. It verifies the
five product identities and install paths, source and SDK provenance, binary
development markers, strict Developer ID signatures, PACE signature on AAX,
installer ticket, and Gatekeeper assessments of the package and standalone app.
It requires Apple command line tools, Python 3 and PACE Fusion's `wraptool`.
It does not install or publish. Independently verify the approved SDK archive
and Vellum version before building. Retain the accepted notarization receipt,
AAX Validator result and live host receipts separately.

Run `python3 -B tools/release/test_validate_v004.py` for synthetic regression
tests. These mock macOS tools and do not qualify a package for release.
