# Pulp 1.315.0 macOS arm64 SDK

**Held for TONE3000 v0.0.4.** The official SDK is marker-contaminated. The
[tagged Pulp scanner](https://github.com/Generous-Corp/pulp/blob/d1478eee1fe2e5ae0e811dd082ed7aeb89227c7f/tools/cmake/PulpReleaseArtifactScan.cmake) reported these forbidden markers in
`lib/libpulp-format-core.a` under the official-release gates
`tracing-off`, `reload-ship`, `dev-env-off` and `bridge-exec-off`.

- `reload.watcher-loop` as the defined symbol `watcher_loop`
- `reload.watcher-armed-literal` as `PULP_RELOAD_DEV_WATCHER_ACTIVE`
- `devenv.reload-logic-path` as `PULP_RELOAD_LOGIC_PATH`

The [release](https://github.com/Generous-Corp/pulp/releases/tag/v1.315.0) is
immutable, release ID `499072293`, and its [arm64 SDK asset](https://github.com/Generous-Corp/pulp/releases/download/v1.315.0/pulp-sdk-darwin-arm64.tar.gz) is `949739548`.
The downloaded archive is 197,183,768 bytes with SHA-256
`a49b7645b0ebf109bb6705f8f8c0464b12b09167841e4f5a80410cbd5f62ed50`, matching
the `SHA256SUMS` line and GitHub asset digest. The 1,176-byte [SHA256SUMS](https://github.com/Generous-Corp/pulp/releases/download/v1.315.0/SHA256SUMS) file
has SHA-256
`6312e611c9636de6579e5e4967f411d97e582be953ceab6448abd26795883f8c`.

The archive provenance reports SDK `1.315.0`, profile `official-release`,
`distribution_eligible: true`, and source ref `v1.315.0` at commit
`d1478eee1fe2e5ae0e811dd082ed7aeb89227c7f`. The extracted
`lib/libpulp-format-core.a` is 4,028,536 bytes with SHA-256
`78e9e3d9ba99648b8d2634435b12c1e4eabf3bb9f0993819ab6d7a33d35bc5b0`.
The extracted `lib/libpulp-gpu-audio.a` is 1,380,736 bytes with SHA-256
`73c026c7fd2e1310a0fae37d0924186f92ce375a87189d6941d7f30d02be992a`.

## Receipts

The release team retained the archive, extracted SDK and these four receipts outside the repository.

- `tagged-sdk-marker-scan-rerun.log` is 10,343 bytes, SHA-256
  `7e14ba114db0ad493dce7dfbd444892a832a7be0cd265df19c9544004e405daf` and
  exits 1 on the three marker hits above.
- `tagged-sdk-diagnostic-controls-v2.log` is 1,980 bytes, SHA-256
  `d36b8c5cbc13b74ba133c072fe4281413830e2cef9fcb2e6d3a6fd9a761ee9b2`.
  Its JSON summary is 666 bytes, SHA-256
  `044204122143914aeafe2c8108d99e5f0d8d5956377e56134bbc8e986b827e50`.
  The contaminated archive positive control passed, the clean-library
  positive control failed as expected, and the clean-library forbid scan
  passed.
- `archive-identity.json` is 1,138 bytes, SHA-256
  `f745821c2eabc7a2da0d6aeb9a294bded61e9912cbaf9142f9915ac1b6fd2abc`.

This hold records SDK eligibility evidence only. It does not establish A2
realtime support, package eligibility, live-host behavior, signing,
notarization or publication.
