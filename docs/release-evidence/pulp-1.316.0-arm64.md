# Pulp 1.316.0 macOS arm64 SDK

The official Pulp v1.316.0 release was published at 2026-12-27 04:59:48 UTC.
It is an immutable non-draft, non-prerelease release. The Pulp source tag
annotated tag object `fe0ad0be241ac622ed8d3bf09444ce406e86c169` resolves to
source commit `8901153de77a1ccf6147fc9acc21c53150859517`, matching the
extracted SDK provenance. The SDK archive is the official asset
[`pulp-sdk-darwin-arm64.tar.gz`](https://github.com/Generous-Corp/pulp/releases/download/v1.316.0/pulp-sdk-darwin-arm64.tar.gz),
asset ID `RA_kwDOR7YGt844pcQv`, size 197,144,200 bytes, SHA-256
`7c5a5f2c3a2ff05ebe037586f76ac967ba5624e168456e5e8f1df4ea12ca3fdc`.
The release `SHA256SUMS` asset is 1,176 bytes with SHA-256
`1c506b247013457c5f4d9782cf8009016f3deb5f5b0b06ed1be503b97384f319`.
Independently inspectable release metadata is
`/Users/danielraffel/Library/Logs/tone3000-release/recovered-1227/sdk-v1316-release-metadata-0804/github-release-v1.316.0.json`,
26,127 bytes, SHA-256
`fca54865bddc8e64b7336040036ac892287a9afb23cdcd9ac3cf17d66284f05a`.
The downloaded `SHA256SUMS` bytes are retained at
`/Users/danielraffel/Library/Logs/tone3000-release/recovered-1227/sdk-v1316-release-metadata-0804/SHA256SUMS`,
1,176 bytes, SHA-256
`1c506b247013457c5f4d9782cf8009016f3deb5f5b0b06ed1be503b97384f319`.
The normalized archive/release reconciliation is
`/Users/danielraffel/Library/Logs/tone3000-release/recovered-1227/sdk-v1316-release-metadata-0804/release-evidence.json`,
864 bytes, SHA-256
`d65feb874108f93e43462de91f02e12423b70c073ff5032ce48322074f9d9e66`.

The extracted SDK provenance reports SDK `1.316.0`, platform `darwin-arm64`,
profile `official-release`, `distribution_eligible: true`, clean source, and
Vellum-backed UI. It records source ref `v1.316.0` at commit
`8901153de77a1ccf6147fc9acc21c53150859517`.

Pulp v1.316.0 locks Vellum `v0.2.13` with archive SHA-256
`9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98` and
manifest SHA-256
`79860fa1d7b0374f761690a20fd4faad02076189cec6d501306adaafa72dc788`. The
locked GPU runtime digest is
`1d31ac0693963019e8878b907331e9c6512ac274c50cdc0ee36c6749c1aa6122`.

## Marker and capability boundary

A relevant-library scan inspected `libpulp-format-core.a`, `libpulp-gpu-audio.a`
and `libpulp-gpu-device.a` for `watcher_loop`,
`PULP_RELOAD_DEV_WATCHER_ACTIVE` and `PULP_RELOAD_LOGIC_PATH`. It found no
matches in those libraries. The scan receipt is
`/Users/danielraffel/Library/Logs/tone3000-release/recovered-1227/sdk-v1316-marker-relevant-074703/marker-scan.log`,
465 bytes, SHA-256
`d0a3cfcbccef717d087758640b2994ae958a7de27776ba03ce43e8ccfeb5cba3`.

The SDK provenance says `shared_provider: true` and
`exact_provider_proof: false`. This clean-marker and capability record does
not establish an A2 provider, A2 realtime support, calibrated runtime receipts,
signed packaging, live-host verification or publication eligibility.

An exact demangled-symbol scan of the official GPU archives found no
`A2`, `A2Lite` or `A2Full` symbols. Its receipt is
`/Users/danielraffel/Library/Logs/tone3000-release/recovered-1227/sdk-v1316-symbol-a2-exact-075330/symbol-scan.log`,
434 bytes, with SHA-256
`e52d737788bfb3ff0116d88c52c139de8e0acc7b88ddcf31ab29f7cd52be125b`.
This is evidence that the inspected public SDK archives lack the named A2
provider symbols. Symbol absence is bounded to those archives and names. It
does not establish that no other provider implementation exists and does not
qualify A2 realtime support.

This evidence file records the official SDK identity and its bounded scan. It
must be paired with the corrected Pulp/A2 integration, exact package build,
signing, notarization, live Logic/REAPER/Pro Tools receipts and final review
before any release claim.
