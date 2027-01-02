# Release validation

Run on macOS after signing, notarization and stapling. Use full lowercase commit hashes,
versions without `v`, and the expected Developer ID team. Retain both original archives.
Take approved SHA-256 values from the Pulp release record and its Vellum lock file.
Never derive them from the inputs under test.

For strict and preview releases, omit `T3K_PREVIEW_TEST_COMMIT` or leave exactly
one empty `T3K_PREVIEW_TEST_COMMIT:STRING=` entry. Use LF or CRLF cache lines.
Only staging reads the build cache. Both staging and installer validation reject the private `0.0.5 preview test` label in every product executable.

## Explicit 0.0.5 preview

Strict validation is the default. A missing class on an installer receipt means strict.
The preview requires `--release-version 0.0.5 --release-class preview` for staging,
installer validation and publication. Pass the same `--preview-manifest` and
`--preview-manifest-sha256` to each. Supply the manifest digest independently.

Use the reviewed `t3k.a2-preview-records.v1` manifest. Its only other fields are
`sdk_version`, `provider_build` and `records`, an array of objects containing
`filename` and `sha256`. The list in [preview_records.py](preview_records.py)
authorizes the exact file set in each of the five bundles. A record controls SDK
eligibility on the measured Mac model and OS build. It provides no release timing
approval.

Use a fresh preview build. Set `T3K_A2_PREVIEW_MANIFEST` (FILEPATH),
`T3K_A2_PREVIEW_MANIFEST_SHA256` and `T3K_A2_PREVIEW_PROVIDER_BUILD` (STRING).
Leave the five strict calibration and timing strings empty and the admission
renderer off. Staging checks each cache entry and the governed executable hashes.
Staging and installer validation both require one mapped
`__DATA_CONST,__t3k_a2_preview` section per image. It contains the compact,
sorted JSON identity with `schema`, `manifest_sha256`, `provider_build` and
`sdk_version` followed by one NUL. The preview runtime emits this identity.
Builds without that runtime fail closed.

Preview and strict approval macros are mutually exclusive. Each product image
must be free of both measured timing markers and the strict calibration marker,
including when a strict object was linked without any timing table. Rebuild all
objects from the reviewed source so the calibration consumer includes the marker.

All package, signature, PACE sign-only, Gatekeeper, staple and inventory checks
remain in force. The installer receipt records the preview class, manifest digest
and file pins. Use the same independently pinned installer receipt for both phases.
For the preview, replace the live collection arguments with `--host-receipt` and
`--host-receipt-sha256`. The host summary contains only the following metadata.

- `installer_sha256` is the SHA-256 of the installer **receipt**.
- `sign_in` is one of `pass`, `fail`, `not tested` for login, restore after reopening
  and explicit logout. Record the observation without account or Keychain data.
- Optional `playback` contains exactly `Logic`, `REAPER`, `Pro Tools` and
  `Standalone` with the same three possible outcomes for playback with GPU off
  and on. Report untested hosts explicitly. The verifier checks the summary
  against the notes. It cannot determine whether a tester ran the checks.

Use the title `TONE3000 0.0.5 preview` and leave asset labels empty. Use
`preview_v005.notes(host, delay=True)` for the exact body, passing the JSON
summary as `host` and setting `delay=False` if the control is absent. The closed
wording prevents additional qualification claims. Keep the release draft until
the evidence and wording are reviewed. The publication check reads the two
assets by ID and verifies size and SHA-256 against the stapled installer and
its canonical checksum file, in both draft and public phases. It never publishes.

The v0.0.4 build, staging, installer, live-host and publication checks use
the historical `APPROVED_SDK` entry. [Pulp 1.321.0](https://github.com/Generous-Corp/pulp/releases/tag/v1.321.0)
[locks Vellum 0.2.13](https://github.com/Generous-Corp/pulp/blob/235132f6f963a7aed8a2f1f8505a7eb780dca90f/pulp.lock).
Keep both the source and Dawn stamp checks and the full marker scan.
The SDK pin alone does not qualify realtime A2 on any host.

| Verified input | Bytes | SHA-256 |
| --- | ---: | --- |
| [Pulp arm64 SDK](https://github.com/Generous-Corp/pulp/releases/download/v1.321.0/pulp-sdk-darwin-arm64.tar.gz) | 197,282,009 | `6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624` |
| [Vellum arm64 SDK](https://github.com/Generous-Corp/vellum/releases/download/v0.2.13/vellum-sdk-0.2.13-darwin-arm64.tar.gz) | 75,520,545 | `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98` |
| Pulp GPU audio library | 1,670,648 | `644750a3ca9e618faa131a6153fd9f398b2d2980a0f2e1404663785028b1f080` |

The published SDK matches the tarball inside
[the arm64 workflow artifact](https://github.com/Generous-Corp/pulp/actions/runs/52243439851/artifacts/18029318778)
and the archive used for calibration. The annotated tag resolves to
[the Pulp source commit](https://github.com/Generous-Corp/pulp/commit/235132f6f963a7aed8a2f1f8505a7eb780dca90f).
Its Dawn stamp is `34b40be8613254ef6e726db2c1f856707f9fbfb5`.
The Vellum provider digest is
`8ec77457224ea5eaab4c15b063ab595116709523f3c260a67603831483b2576c`.
Use the release downloads as inputs. Keep any workflow copies separate
for comparison.

Before configuring the consumer build, [SDK preflight](verify_sdk_v004.py)
compares the extracted prefix with the frozen archive and runs the tagged
Pulp provenance verifier. It then checks the arm64 symbols in that prefix’s
`lib/libpulp-gpu-audio.a`. The clean source stamp must match `--pulp` and
the Dawn stamp must match `dawn.commit` in `share/pulp/runtime-pins.json`.
Both commits must be nonzero 40-digit hexadecimal IDs. The verifier compares
the library digest and reads the runtime pins from the same frozen SDK
tar. Apple `ar`, `nm` and `otool` inherit a descriptor for a single unlinked
copy of the verified library. Each symbol requires a unique member, complete
section metadata and a matching member and section dump. Preflight rechecks
the prefix against the same snapshot and checks for file replacements.
[Staging](stage_v004.py) repeats this verification before copying any bundles.

If the temporary preflight BOM contains AppleDouble paths (`._*`), rerun
staging from scratch on macOS with `/usr/bin/python3`. In one M3 comparison,
files created under Homebrew Python carried `com.apple.provenance` and produced
AppleDouble entries. Other metadata can also produce these entries. An empty
BOM is a separate failure. Keep all native checks and leave attributes intact.

**SDK eligibility for v0.0.4**

Public v0.0.4 requires an official SDK containing the A2 CPU reference program
and the A1 reduction fixes. Pulp `1.319.0` was the previous pin. Both
`1.319.0` and `1.320.0` are limited to diagnostic inspection. The validator also rejects
the recorded `1.319.0` archive digest
`345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac` and the
`1.320.0` archive digest
`fed648cea434423c072c1001e3a9b9f7bb7e38090e9ddc46fe4007a3ad9ec9a5` under a
different version. The supplied SDK audit records the latter as
`DIAGNOSTIC ONLY`.

The standalone SDK verifier accepts `--diagnostic-only` and the installer
validator accepts `--inspect-only`. In addition to the current approved pin,
these modes accept only the two verified historical combinations in
`DIAGNOSTIC_SDKS`. Each combines the exact Pulp tag commit, SDK archive and
Vellum release. Only these exact historical inputs may omit the stamp checks
under `--diagnostic-only`. An approved SDK still undergoes both checks in
diagnostic mode. Neither mode produces a release receipt. Staging for signing
always requires an approved pin. CI and draft artifacts remain ineligible.

**Held Pulp SDK versions**

1.309.0, 1.310.0, 1.311.0, 1.312.0, 1.313.0, 1.314.0, 1.314.1, 1.315.0, 1.316.0, 1.317.0, 1.318.0, 1.319.0, 1.320.0

Pulp 1.318.0 adds the [CPU A2 reference program](https://github.com/Generous-Corp/pulp/blob/27cac10bc3b2db6323a75b931d91a511b0e99b31/core/gpu_audio/src/detail/cpu_shared_io_provider.cpp#L508-L517).
Its [Dawn provider](https://github.com/Generous-Corp/pulp/blob/27cac10bc3b2db6323a75b931d91a511b0e99b31/core/gpu_audio/src/detail/dawn_shared_io_provider.hpp#L172-L179)
only exposes convolution and WaveNet program factories. It also predates
the [arena repair](https://github.com/Generous-Corp/pulp/commit/61fb90ee92020e699fc6c4f24136b39e788553ae)
and [A1 precision fix](https://github.com/Generous-Corp/pulp/commit/c33a810cfbfca1bbfcdee0ffd2680c5bbbd06ac7).
Reject both this version and its
[197,200,270-byte macOS arm64 archive](https://github.com/Generous-Corp/pulp/releases/download/v1.318.0/pulp-sdk-darwin-arm64.tar.gz)
even under a different name. The downloaded archive matched its
[published SHA-256](https://github.com/Generous-Corp/pulp/releases/download/v1.318.0/SHA256SUMS)
of `b5ec0380491de70abaebb54f9d39ad5b7c513cead557977d84467c77858830be`.

For v0.0.4, confirm CPU is selected by default with GPU support compiled in.
This version runs A2 on the CPU, which `A2_ON_CPU` in `validate_v004.py` states.
It ships no A2 calibration record or timing table. Verify A2 Lite and Full on
the CPU with GPU off and on, and record the displayed reason.

For v0.0.5, pass `--release-version 0.0.5` explicitly to the SDK preflight,
staging tool, installer validator, live preflight, live receipt verifier
and publication checker.
Keep the historical v0.0.4 setting and SDK pin unchanged. The successor requires
its own SDK approval, the ordered Lite/Full calibration pair, the measured
timing manifest, and all 90 live cells for each required collection. A private
diagnostic cannot qualify a configuration for release.

The [Pulp 1.317.0 source](https://github.com/Generous-Corp/pulp/commit/8b1b9422ff330b27eef47efd45978b03c2195ce4)
predates the [CPU A2 reference merge](https://github.com/Generous-Corp/pulp/commit/be3106b6dcdcb996bd847bd686e01db59e38f266).
The validator rejects the version and the
[197,195,252-byte macOS arm64 archive](https://github.com/Generous-Corp/pulp/releases/download/v1.317.0/pulp-sdk-darwin-arm64.tar.gz)
even if relabeled. Its [published SHA-256](https://github.com/Generous-Corp/pulp/releases/download/v1.317.0/SHA256SUMS)
is `1e0cb1621e52b3e331ce1e138ed558a8c07481e582a589500b1a8dfb5280a406`.

The [1.316.0 macOS arm64 SDK](../../docs/release-evidence/pulp-1.316.0-arm64.md)
predates both repairs. Its library marker scan passed,
but the inspected GPU archives lack the named A2 provider symbols. The release
validator rejects this version and the official archive digest even under a
different version. CI compatibility checks do not qualify it for distribution.

The [1.315.0 macOS arm64 SDK](../../docs/release-evidence/pulp-1.315.0-arm64.md)
also contains development reload markers in `libpulp-format-core.a`. The
official release asset and checksum were verified, then scanned with the
tagged Pulp `PulpReleaseArtifactScan.cmake` at source commit
`d1478eee1fe2e5ae0e811dd082ed7aeb89227c7f`. Keep it out of distribution.

The [1.314.1 macOS arm64 SDK](../../docs/release-evidence/pulp-1.314.1-arm64.md)
still contains three development reload markers in `libpulp-format-core.a`.
The validator rejects both the version and the archive digest, including a relabeled copy.

The 1.313.0 release and
[1.314.0 release](https://github.com/Generous-Corp/pulp/releases/tag/v1.314.0)
contain development reload markers. The 1.314.0 macOS arm64 SDK matches the
tarball inside [CI artifact 17909894270](https://github.com/Generous-Corp/pulp/actions/runs/51940361530/artifacts/17909894270)
byte for byte. The [download receipts](../../docs/release-evidence/pulp-1.314.0-arm64.md)
record separate SHA-256 values for the ZIP and tarball. The [validator](validate_v004.py)
also rejects the inspected archives by digest under any version.

The [1.312.0 lock](https://github.com/Generous-Corp/pulp/blob/dd72be54ebc01cf663e7e800e398f0de9c929684/pulp.lock#L2-L11)
still uses Vellum 0.2.12. Require Vellum 0.2.13 or newer and verify the provider
passes the [shipping scan](https://github.com/Generous-Corp/pulp/issues/14167).

**Verified macOS inputs for v0.0.5**

The [1.333.0 source](https://github.com/Generous-Corp/pulp/commit/ea830d94af0ac49c5d88d86804153b318785a8be)
contains the [HTTPS repair](https://github.com/Generous-Corp/pulp/commit/16fed7f2ddaf5bcabd67dcea30472857bf0cc19a).
The public SDK matched the [published checksum](https://github.com/Generous-Corp/pulp/releases/download/v1.333.0/SHA256SUMS)
and the tarball inside the CI ZIP byte for byte. Its [lock](https://github.com/Generous-Corp/pulp/blob/ea830d94af0ac49c5d88d86804153b318785a8be/pulp.lock)
selects [Vellum 0.2.16](https://github.com/Generous-Corp/vellum/commit/7e34218e2b8d48c04fedac31e7374fee9d87382c).

| Input | Bytes | SHA-256 |
| --- | ---: | --- |
| [Pulp macOS arm64 SDK](https://github.com/Generous-Corp/pulp/releases/download/v1.333.0/pulp-sdk-darwin-arm64.tar.gz) | 213,253,275 | `0727fa699459c67834e62dc4644e01f1c6a196af6c943f77989f1987258dedb2` |
| [CI ZIP](https://github.com/Generous-Corp/pulp/actions/runs/52964455228/artifacts/18330929147) | 212,092,028 | `80fcd6f4b70d02e7b37c552ec72ec3a49ec6692ffd44c4c9828bf55eb0233735` |
| [Vellum arm64 SDK](https://github.com/Generous-Corp/vellum/releases/download/v0.2.16/vellum-sdk-0.2.16-darwin-arm64.tar.gz) | 91,077,179 | `446ed864392c89651d533dcb76edd68bfee3b1ae9480d417003b9f45104de242` |
| [Vellum GPU runtime](https://github.com/Generous-Corp/vellum/releases/download/v0.2.16/vellum-gpu-runtime-0.2.16-darwin-arm64.tar.gz) | 11,191,395 | `a820f274e017794ee381b30657ed336f562dfee5c68e2e093ed4948f2e0663d3` |
| Embedded Skia/Dawn provider | 40,055,760 | `8f432d776a792df6b7cf531d880c59147ea20457cac13dbfe576fe0eb7a68f86` |
| Pulp GPU audio library | 1,672,272 | `8d443b7a7fd24da8f530a4a0a6118c2db9124b82a9212ec9221dda948cbeffc1` |

The tagged verifier accepted the official SDK provenance. The 128 Pulp,
38 Vellum and four GPU runtime libraries passed the forbidden-marker scans.
The embedded provider matches the Vellum archive. The GPU audio library
carries the Pulp source stamp above and Dawn revision
`34b40be8613254ef6e726db2c1f856707f9fbfb5`. The SDK declares a shared
provider and convolver with `exact_provider_proof=false`. Keep calibration,
timing and live host verification separate from this input check.

**Changing the approved SDK**

For v0.0.5 set `APPROVED_SDK_V005` in `validate_v004.py` only after independent
verification. Keep `APPROVED_SDK` for v0.0.4. Record one `ReleaseSDK` with the official
version, tagged source commit, macOS arm64 archive digest, locked Vellum
version and Vellum archive digest. Verify the capabilities against that
specific release, including its source and Dawn stamps. Record the independently
verified SDK version, Pulp commit and Dawn revision in
`APPROVED_SDK_STAMPS_V005` in [the publication checker](verify_v004_publication.py).
Update both approvals together. When calibration is enabled,
[CMake](../../native/cmake/A2CalibrationResources.cmake) passes
`T3K_BUILD_VERSION` to [the staging helper](stage_a2_calibration.py). It
checks the exact Pulp package version against the same installer approval
before generating resources. Direct calls to `stage_a2_calibration.py stage`
also require `--release-version`. The archive, source and Dawn checks still
run separately. Update the five expected fields in
`test_validate_v004.py`, add the verified archive evidence to this README, and
retain the historical 1.319.0 and 1.320.0 evidence. Do not authorize a later
version by changing test fixtures or by rehashing an input archive.

```sh
tools/release/validate-v004.sh "$PKG" --package-sha256 "$STAPLED_PACKAGE_SHA256" --source "$SOURCE_SHA" \
  --sdk "$PULP_SDK_VERSION" --sdk-archive "$PULP_SDK_ARCHIVE" \
  --sdk-archive-sha256 "$APPROVED_PULP_SDK_ARCHIVE_SHA256" \
  --vellum-version "$VELLUM_VERSION" --vellum-archive "$VELLUM_SDK_ARCHIVE" \
  --vellum-archive-sha256 "$APPROVED_VELLUM_ARCHIVE_SHA256" \
  --pulp "$PULP_SOURCE_SHA" --team "$APPLE_TEAM_ID"
```

Pin `STAPLED_PACKAGE_SHA256` after stapling. The validator hashes a private
read-only copy and uses it for all installer checks. On success stdout carries
one `tone3000.installer-validation.v2` receipt with the checked package SHA-256,
byte count, provenance and SHA-256 of the PACE-verified AAX bundle. Both the
live host and publication checks reject older receipts. The Pro Tools check
also compares the installed bundle to that exact signed payload.
Use an isolated release account. The validator ignores the process temp root for
installer checks and verifies the private directory and file identities around
each Apple installer command. It also compares the expanded tree’s file and
directory identities before and after every path-based inspection command.
Retain it. Revalidate the upload input and downloaded private draft with the
approved digest before publication, as described in the
[release checklist](../../docs/release-v0.0.4-checklist.md#publication-gate).

The [publication checker](verify_v004_publication.py) uses `ghread` for fresh
tag and release metadata. Run it under the release workflow’s exclusive writer
lock immediately before and after promotion. Pass the live-cell collection and
its digest as `--live-collection` and `--live-collection-sha256`; the checker
verifies every required cell before it reads GitHub. For v0.0.4 also pass the
report of the A2 CPU sound check, its digest and the approved digest of the check
itself as `--a2-cpu-report`, `--a2-cpu-report-sha256` and `--a2-cpu-check-sha256`.
The report must have passed all 36 settings for exactly the VST3, CLAP and AU
bundles in the installer receipt.

For a release with A2 on the GPU, supply the installer receipt,
five-format A2 staging receipt and timing manifest with their independent
digests. Reuse the SDK provider build ID and point `--a2-calibration-dir` at
one validated bundle’s absolute `A2Calibration` directory. Both phases check
the exact record bytes against the staging and timing pins, regenerate the
timing table and compare the eligible pair with the installer receipt. Each
tier must pass all 12 cells and have nine usable worker shapes on the same
hardware model and macOS build.

For v0.0.5, pass the ordinary collection and its digest as above. Also pass
`--a2-lite-collection`, `--a2-lite-collection-sha256`, `--a2-full-collection`
and `--a2-full-collection-sha256`. Supply independent pins for both collections.
Each collection must cover 90 cells on the same installer. The tier checks
also verify callback captures against the installed calibration and timing.
Run `python3 -B tools/release/verify_v004_publication.py --release-version 0.0.5 --help`
for the complete argument list. CPU sound reports cannot qualify this release.

Use the GitHub tag `v0.0.5-r1` for both the draft and the public release.
The existing annotated `v0.0.5` tag identifies an earlier test candidate.
Leave it untouched. Keep the release marked stable and set its target to
the full verified source commit. The product version stays `0.0.5`, so the
two assets are `TONE3000-0.0.5.pkg` and `TONE3000-0.0.5.pkg.sha256`.
Historical v0.0.4 verification still uses the `v0.0.4` tag.

The checker requires the release ID, both asset IDs and exact names
`TONE3000-<version>.pkg` and `TONE3000-<version>.pkg.sha256`.
The checksum must contain the lowercase package
digest, two spaces, the package name and one newline. A draft may lack a tag.
The published tag must point directly to the approved commit. This check never
uploads, edits, publishes or locks a release.

The validator checks both archive hashes against their pins and every build record.
It scans the hashed Pulp tarball for forbidden byte markers in all `.a`, `.dylib`,
`.o` and `.so` members, including unused objects in static libraries. The archive
must include the format core and GPU audio libraries. This byte check complements
the separate tagged Pulp scanner for demangled symbols and dependencies. Retain
the independent pre-build SDK provenance and scan receipts.

It checks all five identities, component BOMs, provenance, development markers,
strict Developer ID signatures, the installer ticket, and
Gatekeeper assessments of the package and app. Each bundle must declare exactly
one provider matching the approved darwin-arm64 Vellum archive. The validator
checks the Mach-O signature layout and size fields, compares the other bytes,
and verifies the provider’s Developer ID. Keep signed file hashes for host checks.

Each product and any nested PACE bundle must have a regular file named
`Contents/Info.plist`, with no differently cased copy. The validator checks
the same bytes with macOS `plutil` and a parser that rejects duplicate keys
in XML and binary plists. Bundle identity fields must have no platform or
device overrides. Product and nested provider metadata plists are limited to
64 KiB, 32 levels of nesting, 256 entries per dictionary, 256 items per array
and 8192 values. Non-finite real values are rejected.

Use the script-free arm64 Distribution emitted by Pulp’s combined installer.
Only its title, organization, options, flat outline, five choices, and exact
component and bundle references are accepted. Use five components containing only BOM, PackageInfo and
Payload. Each component upgrades its fixed bundle path. No scripts, relocation,
custom distribution resources or unrelated paths are allowed. Both Distribution
and PackageInfo reject DTDs, processing instructions and namespaces. Reject setuid
and setgid bits on the installer, payload files and directories. Each BOM must
specify root:wheel ownership. Keep the full `pkgbuild` BOM. A path-only
`mkbom -s` manifest lacks the required modes. Require 0755 for directories and 0555 or 0755
for each product and PACE executable. Other regular files may also use 0444 or
0644. These modes preserve access for ordinary users after root installation. Only the AAX
`Contents/Factory Presets` directory may be empty.

TONE3000 uses an AAX digital signature without Fusion copy protection. For
an internal Apple-only rehearsal, add `--inspect-only`. This checks the Apple
signature and all installer and payload requirements, including any declared
PACE envelope. It never emits a release receipt. The default command refuses
an Apple-only AAX before installation or publication. A missing signature
produced `EdenDsigDataMissing` and error `-7054` in retail Pro Tools, even
though macOS accepted the installer.

For PACE-signed AAX, the PACE v1 bundle `Contents/__Pace_Eden.bundle` must match
its Distribution record and pass strict verification with the same Developer ID team. The only
permitted link is `Contents/Resources/__Pace_Eden/Signatures/codesign.dsig`
to the regular signature file inside that signed bundle. Both entries must
appear in the BOM with matching modes, path spelling and link text. Regular
payload files cannot have extra hardlinks. PackageInfo, Distribution and
the embedded PACE plist must agree. The read-only vendor verifier must exit
successfully, confirm the digital signature and report “The binary was signed,
but not wrapped.” A missing, contradictory or unrecognized report stops
validation. The installer receipt binds `pace_verified: true` and
`copy_protected: false` to the verified AAX bundle digest. Both the live and
publication checks require those booleans, so earlier receipts need fresh
validation of the same installer. Only these PACE paths may use the
reserved names, including `Signatures`. Both subtrees have a fixed inventory. The nested bundle contains
only its Info.plist, executable, CodeResources and regular signature file.

Requires Apple command line tools and Python 3. Verification of the PACE
digital signature uses the vendor verifier. No protection configuration is required.
Validation never installs or publishes. Verify both SDKs before building and
retain the accepted notarization, AAX Validator and live host receipts separately.

Run `python3 -B tools/release/test_validate_v004.py` for synthetic tests.
Native macOS fixtures use unsigned installers and omit signature, ticket and host checks.
