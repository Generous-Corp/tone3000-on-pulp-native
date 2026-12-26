# TONE3000 GPU release status

**v0.0.4 is on hold.** The [public release list](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases)
still ends at v0.0.3. The last reconciliation was 2026-12-26 03:15 UTC.
This ledger records a snapshot. Check the linked PRs for subsequent heads,
CI and the standing review before using any source for a build.

## Release plan

| Gate | Evidence | Remaining work |
| --- | --- | --- |
| Pulp A2 | [Provider contract](https://github.com/Generous-Corp/pulp/pull/14187) is open. Local Metal session tests passed 3,330 assertions in five cases. | Land the reviewed provider and verify model-specific equivalence, reset, isolation, fallback and deadlines. The private blocking probe supplies no realtime evidence. |
| Eligibility and authentication | [Eligibility](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/16) and [authentication](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/15) merged. Eight eligibility cases passed on the diagnostic build. | Verify the actual control, reason text, explicit CPU selection, unavailable provider, persistence and logout in each live host. |
| Host rates | [Rate changes](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/17) merged. | Record impulse alignment, full tail, measured and reported latency, CPU fallback and state restore at 44.1, 48 and 96 kHz. |
| Independent matrix | [Harness](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/18) merged. [Receipt checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/24) entered standing review. The earlier 32-frame single-instance CPU diagnostic missed five scheduled deadlines. | Run one and four independent instances at 32, 64 and 128 frames with CPU/GPU/GPU/CPU order. Require A/A agreement, per-lane residual at or below −95 dBFS, p95 times, zero deadline misses and zero unexpected fallbacks. |
| Editor and grouped execution | The Vellum owner has the Logic GPU-host warning and grouped work. A fresh handoff is unconfirmed. | Obtain the exact fix and verify editor open, close, reopen and multi-instance behavior in Logic, REAPER and Pro Tools. Keep editor rendering separate from audio acceleration. |
| SDK | [Vellum 0.2.13](https://github.com/Generous-Corp/vellum/releases/tag/v0.2.13) is pinned by [Pulp's merged update](https://github.com/Generous-Corp/pulp/pull/14270). The [macOS shipping issue](https://github.com/Generous-Corp/pulp/issues/14167) is open. | Verify the next official arm64 SDK, tag, source, lock, provider, release provenance and shipping scan. Reject Pulp 1.309.0 through 1.312.0. A source install cannot qualify. |
| Packaging | [Validator](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/20) is in draft. [Checklist](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/21) and [host preparation](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/19) received review holds. | Repair holds, admit reviewed changes, rebuild clean Standalone, AUv2, VST3, CLAP and AAX, verify all component bills of materials and bind executable and archive hashes. |
| Signing and live tests | No eligible signed package exists. Prepared manifests are inventories only. | Verify PACE on AAX, strict Developer ID signatures, notarization acceptance, stapling and Gatekeeper. Match the installed bytes to the final payload and loaded modules in all three hosts. |
| Publication | No eligible release has passed the final review. | Obtain Astra review of the final source, package and receipts. Publish only those verified bytes and verify the public URL, SHA-256, source commit, SDK, Pulp and Vellum versions. |

## Evidence from the recovery cycle

- The [merged Pulp pin](https://github.com/Generous-Corp/pulp/commit/9795f48ee766c8bda14f3ef3ec4489d59e279f19) names Vellum source `b3a316e926cab262e3c41890e8393b795f0bad4d`. The 75,520,545-byte arm64 Vellum SDK hashes to `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`. It matches the lock.
- The [Pulp 1.312.0 SDK](https://github.com/Generous-Corp/pulp/releases/tag/v1.312.0) is 197,048,178 bytes, SHA-256 `2f99c4e7dd2e22116c62648f025b4a8b05a644b88c92ad9b8662f2f2193ed026`. It contains the older 0.2.12 provider with forbidden development markers. [Pulp's build-info change](https://github.com/Generous-Corp/pulp/pull/14279) still requires admission.
- The earlier candidate SHA-256 `eeb9feb7402ff0c58599d315669caa4e4e481f38fe28f2f818e8b7e5de78331c` is rejected. Its 181 AppleDouble members, dirty source, SDK 1.305.2, provider markers and missing AAX PACE signature preclude reuse.
- The [diagnostic source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3a769676b6d37bec53b1a4a00239e68b49b71107) produced a 280,768-byte eligibility test binary, SHA-256 `689d1d546a2fa73f0aff9b77c7e53390b55804f4ebff6c039b918f17a8f5af37`. It reported `GPU eligibility: 8 cases passed` against a non-distributable source install.
- The matrix inputs are the 407,452-byte A1 model, SHA-256 `ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1`, and 3,880,502-byte stereo WAV, SHA-256 `dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80`.
- The [matrix head](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/9e5b33a7983ecc1dc6b5d57bc508b9898d22e6cd) passed seven synthetic tests, transcript SHA-256 `fa129d3b97dde5bc908e09229aed609fbb820f2c2778b1092b370a7687d965b0`. The [validator repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/2a9a9e73b41662fe7be5444760ab5c00076de619) passed 31 tests, transcript SHA-256 `165e4d57c6873b475cdb5e8343a62cc25be44f2578fa93925aac08f4f49126dc`.
- The local A2 session proof at Pulp commit `f2ebbfeb3d96db773991ff542f442d8cd0c8fd1f` has a 20,146-byte receipt, SHA-256 `e3c03a3ebad6781d7479a8c80cc76dcaec39cc7f2f3381490141a52d6b19e7fe`. A changed integration head needs its own build, tests, CI and review.

## How to resume

1. Check current worktrees, upstream commits, draft and ready PRs, required checks, SDK issues, release assets and ownership.
2. Repair review holds and red checks first. Run focused tests on each repaired commit, request adversarial review and let the standing reviewer and steward handle admission. Verify the merge commit.
3. Pursue independent provider, matrix, rate and packaging work during bounded external waits. Recheck the SDK and editor handoff before the next build.
4. Update the evidence on each meaningful change. Keep diagnostic runs, live-host observations and signed release receipts distinct.
