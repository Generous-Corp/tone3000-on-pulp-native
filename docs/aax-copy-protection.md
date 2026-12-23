# AAX signing and copy protection

The external Avid SDK is required to build AAX. PACE Fusion copy protection is
optional. An Apple-signed AAX bundle without a PACE signature can be inspected
and packaged, but Pro Tools load compatibility requires a separate host test.

Use a Developer ID Application identity to sign any embedded dylibs first and
the AAX bundle second. Run `codesign --verify --deep --strict` on the bundle.
For a PACE-signed build, use the authorized PACE workflow and preserve its
signature when staging. For an Apple-only test candidate, the Pulp combined
installer supports the explicit `--allow-unverified-aax-wrap` option when
using a Pulp revision with that packaging support.

Sign the resulting installer with Developer ID Installer. Wait for Apple
notarization to return Accepted, staple the ticket, and validate with
`xcrun stapler validate` and `spctl -a -vv --type install`. Generate the
checksum after stapling. Verify the packaged AAX in Pro Tools before claiming
host compatibility.
