# AAX signing and copy protection

The external Avid SDK is required to build AAX. Retail Pro Tools distribution
requires a valid PACE signature on the AAX bundle. TONE3000 v0.0.4 does not use
Fusion copy protection. Fusion is an optional product decision and must not be
introduced as a release prerequisite.

## Default TONE3000 path

Use the authorized PACE signing workflow with the provisioned customer number
and company identity. This signs the AAX for retail Pro Tools without enabling
Fusion or product iLok copy protection. Do not invoke Fusion setup or a wrapping
operation to create a copy-protection envelope for the default product
configuration.

Sign embedded code with Developer ID Application first, then apply the PACE
signature to the AAX bundle. Preserve the PACE signature while staging and
packaging. The release validator runs the vendor's read-only
`wraptool verify --in "$AAX_BUNDLE"` check on the PACE envelope. This verifies
an existing signature and does not create Fusion protection. Also retain the
authorized PACE signing receipt, AAX Validator result, and
`codesign --verify --deep --strict --verbose=2` output. Keep the PACE-verified
AAX digest in the installer receipt. The expected no-Fusion state
is `pace_verified: true`, `copy_protected: false`, and a verifier status that
may say `signed, but not wrapped`. “Not wrapped” means Fusion is absent. It is
not a failed PACE signature.

An Apple-only AAX is useful for internal package inspection only. It must use
the release validator's `--inspect-only` mode, produces no retail release
receipt, and cannot establish Pro Tools compatibility. Apple Developer ID
signing and installer notarization still apply to the macOS package as a whole.

## Explicit Fusion opt-in

Only enable Fusion when the product owner has explicitly selected copy
protection and supplied the authorized Fusion configuration. In that separate
path, record the Fusion tool version and configuration identity, preserve the
wrapped signature without stripping or re-signing it, and retain the vendor's
wrapped-bundle verification before packaging and on the expanded installer
payload. A Fusion-wrapped receipt is not required for the default TONE3000
product.

## Installer and host verification

Sign the resulting installer with Developer ID Installer. Wait for Apple
notarization to return `Accepted`, staple the ticket, and validate it with
`xcrun stapler validate` and `spctl -a -vv --type install`. Generate the package
checksum after stapling. Verify the exact PACE-signed AAX bytes in Pro Tools
before claiming host compatibility. The installed bundle digest must match the
PACE-verified digest in the installer receipt.

### Avid validator results

Avid DTT can return exit code zero and print PASSED for an aborted test. Run
each test separately with the same absolute bundle path. Keep combined stdout
and stderr for each run as `TEST.txt` next to the matching
`TEST/run_all_tests_result/` directory, using names such as `parameters`. Keep
the captures in their original location. Run the [result check](../tools/release/verify_aax_results.py)
from the repository root.

```sh
python3 -B tools/release/verify_aax_results.py "$RECEIPTS" --bundle "$AAX_BUNDLE"
```

The check requires `describe_validation`, `load_unload` and `parameters`. It
checks `data_model` and `parameter_traversal.random.fast` when present. Record
bundle digests and signing evidence separately. Verify the custom editor and
audio in Pro Tools on the installed bytes.
