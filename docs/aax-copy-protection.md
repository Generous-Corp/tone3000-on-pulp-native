# AAX signing and copy protection

The external Avid SDK is required to build AAX. Retail Pro Tools distribution
requires a valid PACE signature. Fusion copy protection is a separate product
choice and TONE3000 ships without it. Apple Developer ID signing and installer
notarization cover macOS distribution.

Use the authorized PACE signing workflow. PACE can sign with the authorized
customer number and company name when the product uses no Fusion protection.
Sign embedded code first, then apply the PACE signature. Preserve that signature
when staging the bundle. Verify both `wraptool verify` and
`codesign --verify --deep --strict` before packaging and on the extracted
installer payload. The Apple-only package path is for internal inspection.

Sign the resulting installer with Developer ID Installer. Wait for Apple
notarization to return Accepted, staple the ticket, and validate with
`xcrun stapler validate` and `spctl -a -vv --type install`. Generate the
checksum after stapling. Verify the packaged AAX in Pro Tools before claiming
host compatibility.

### Avid validator results

Avid DTT can return exit code zero and print PASSED for an aborted test.
Run each test separately with the same absolute bundle path. Keep combined
stdout and stderr for each run as `TEST.txt` next to the matching
`TEST/run_all_tests_result/` directory, using names such as `parameters`.
Keep the captures in their original location. Run the [result check](../tools/release/verify_aax_results.py)
from the repository root.

```sh
python3 -B tools/release/verify_aax_results.py "$RECEIPTS" --bundle "$AAX_BUNDLE"
```

The check requires `describe_validation`, `load_unload` and `parameters`.
It checks `data_model` and `parameter_traversal.random.fast` when present.
Record bundle digests and signing evidence separately. Verify the custom
editor and audio in Pro Tools on the installed bytes.
