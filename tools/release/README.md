# Release validation

This intermediate validator rejects PACE v1 nested metadata and compatibility
links. It cannot qualify a v0.0.4 shipment until that support lands.

Run on macOS after signing, notarizing and stapling the combined installer.
Supply the approved source and Pulp commits as full lowercase hashes, the SDK
and Vellum versions without a leading `v`, and the expected Apple Developer
team ID. Retain both original archives used for the build. Take the Pulp
SHA-256 from the approved release record and the Vellum SHA-256 from that
Pulp commit's lock file. Never derive the approved values from the files
under test or the package itself.

Pulp 1.309.0, 1.310.0, 1.311.0 and 1.312.0 are held.
The [1.312.0 lock](https://github.com/Generous-Corp/pulp/blob/dd72be54ebc01cf663e7e800e398f0de9c929684/pulp.lock#L2-L11)
still uses Vellum 0.2.12. Require Vellum 0.2.13 or newer and verify the provider
passes the [shipping scan](https://github.com/Generous-Corp/pulp/issues/14167).

```sh
tools/release/validate-v004.sh "$PKG" --source "$SOURCE_SHA" \
  --sdk "$PULP_SDK_VERSION" --sdk-archive "$PULP_SDK_ARCHIVE" \
  --sdk-archive-sha256 "$APPROVED_PULP_SDK_ARCHIVE_SHA256" \
  --vellum-version "$VELLUM_VERSION" --vellum-archive "$VELLUM_SDK_ARCHIVE" \
  --vellum-archive-sha256 "$APPROVED_VELLUM_ARCHIVE_SHA256" \
  --pulp "$PULP_SOURCE_SHA" --team "$APPLE_TEAM_ID"
```

The validator hashes each archive and compares the result to its approved
digest and to every bundle's build-info record. It checks every component BOM,
the five product identities and install paths, source provenance, binary
development markers, strict Developer ID signatures, PACE signature on AAX,
installer ticket, and Gatekeeper assessments of the package and standalone app.
Each bundle must declare and carry exactly one Vellum provider matching the
approved darwin-arm64 Vellum archive. Signing changes the Mach-O signature and
its size fields. The validator checks their layout, compares all other provider
bytes with the archive, and verifies the provider's Developer ID separately.
Keep the complete signed file hashes for host comparisons.

The v0.0.4 installer has one Distribution file and five components, each
with its own BOM, PackageInfo and Payload. This recipe has no installer
scripts or custom distribution resources. Each payload contains only the
directories needed to reach its own bundle and that bundle's contents.
The AAX target can include an empty `Contents/Factory Presets` directory.
The validator rejects other empty directories.

The validator requires Apple command line tools, Python 3 and PACE Fusion's `wraptool`.
It does not install or publish. Independently verify the approved SDK archive
and Vellum version before building. Retain the accepted notarization receipt,
AAX Validator result and live host receipts separately.

Run `python3 -B tools/release/test_validate_v004.py` for synthetic regression
tests. On macOS one test builds and expands an unsigned installer to check
Apple's generated manifest. Signature, ticket, and host checks are outside
the scope of these tests.
