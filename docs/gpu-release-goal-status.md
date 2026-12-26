# TONE3000 GPU release status

**v0.0.4 is on hold.** The [public release list](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases)
showed [v0.0.3](https://github.com/Generous-Corp/tone3000-on-pulp-native/releases/tag/v0.0.3) as latest, release ID 495037724, published 2026-12-23 18:25:53 UTC. The listed installer was 97,271,215 bytes, SHA-256 `9f145e62e5f84cc73be79da6a7707520fafc4f4474ed57e3234508c5b3ff63d3`. The last reconciliation was 2026-12-26 10:22 UTC.
This ledger records a snapshot. Check the linked PRs for subsequent heads,
CI and the standing review before using any source for a build.

## Persistent execution-loop update

At the 2026-12-26 09:59 UTC recovery pass, TONE PR 30 steward-merged at
`b1a025aaad2f40db65669e5c2bcfbeaa97eaa5bb`, carrying exact reviewed head
`6682d9434025cc1e14b658bf58dd37dcaddd1904`. It is now part of the public
mainline. The release remains on hold for the corrected SDK and downstream
package, signing, host and publication gates.

At the 2026-12-26 09:56 UTC recovery pass, v0.0.4 is still not public. The
standing steward had refused TONE PR 30 solely because open PR 32 carried
unapproved commits. PR 32 was closed at 09:56:19 UTC with its existing
supersession comment, so PR 30 can be admitted against its exact approved head
`6682d9434025cc1e14b658bf58dd37dcaddd1904`. PR 30 is merged and its steward merge commit is recorded above.

The prior PR 42 head `b9796d065e27cddff7fdc53659dd08e0a18d2a0f` was replaced by
one authorized fast-forward push to exact head
`3a8ce670bf487ad99744c4f689bb750c74a276f7`. PR 42 was draft and unarmed
during evidence collection. It is now ready for review after fresh Astra exact-head
review found no actionable defects. The
successor adds a hardware-only opt-out regression and passed 119/119
eligibility cases, 62 A1 deliveries, zero fallback, PDC 384 to 0, matched
16,384-sample CPU history and distinct bypass checks. The Astra receipt is
1,296 bytes, SHA-256
`b8227d5a612fb61dad31045c610b48cad9b2f4221615a560260d43e20c2711d1`. The
private proof log
`proof-0951.log` hashes to
`cb1cc308775ced46309f33090a34bdd84432f5f49a50bc2bec371e04391f4656`; the
governed acceptance log `proof-0953.log` hashes to
`1e258d281e1737cd63885b96e06e241ce7dd31e5b98105444017be276752000d`; the
binary index hashes to
`6090864879c7f7d74410884908c996d8607a4c7df854b7c06247828abb09ae2a`; and
the wired UI log hashes to
`a2c11989324969bb7c804e877453320b76715264d1f4c1a4943c311b2d763367`. These
are private, offscreen or governed acceptance evidence. They do not establish
release, live-host verification or A2 realtime support. The authorized push is
complete, while standing review and admission remain open.

Pulp PR 14187 is still draft and unarmed at exact head
`cda16503bc6cd23ae632490067fbc7072dc4c128`. Its Linux, macOS and Vellum-host
checks were still running at the last scan. A separate Pulp marker-removal
repair is draft PR 14294 at exact head
`2625746fb0041163b137dd0a3627eb754957ebf8`. Its governed release archive is
2,445,496 bytes, SHA-256
`8b1e9a8dd2d9fc59690c0901bd2349a336f9699059c34fc3360efc869bd6aab3`, with
`watcher_loop`, `PULP_RELOAD_DEV_WATCHER_ACTIVE` and
`PULP_RELOAD_LOGIC_PATH` absent. Astra review of PR 14294 found three
blocking defects: conflicting watcher definitions in the shipping fixture,
loss of reload behavior in the developer SDK profile, and a configure
assertion that does not fail closed or run in the release-reachable path. The
Astra receipt is 3,072 bytes, SHA-256
`36841b7fd98422f3452373bd3dbc5455058c50210f0b6c703733efb8d5ebcf98`. PR
14294 remains draft and held for those repairs. The archive is a proving
artifact, not an SDK release and not publication permission. The M5s Codex fallback is now TONE PR 43, ready for standing review, at exact repair head
`01dfdd93f87a8d3e6fa265c6ca0190b0202ef566`. Astra found no actionable issue
on the five-format repair. Its clean SSH run passed 137 tests with no skips.
The repair Astra receipt SHA-256 is
`1bc3774643423ff3f45aaf291d237708d1fa8f2329e28493ae6feca27e310656`; the
repair receipt index SHA-256 is
`e626ccedbf77589c93dfa6f122c702219cd07622fb2712ecc4294d30f2e6c213`. The
helper now enumerates Standalone, AUv2, VST3, CLAP and AAX in prepared-only
mode. Live editor reopen and complete host identity fields remain required.
No live-host receipt exists. PR 43 has all seven exact-head checks green. Its
23,454-byte check receipt hashes to
`e4148f912fcd05723fead03a4b4693bc5666c536f347359d41f2b4c2efa3fdb2` and it
has an exact-head `review-verdict` APPROVE from shipyard-local at
2026-12-26 10:35:03 UTC. It remains open for steward admission and merge. The
ledger branch validator rerun passed 68 tests with 2 skips
and hashes to `cf3f4cd2db80e8297b9fec6a02f50d99ee12c8d0bafadd6068b877b77b8bbe74`.
This exact ledger is carried by draft TONE PR 44 at current head
`86d0cc0a17b99d75df37eb6d77070f7d0af01915`. Its latest exact-head Astra
review is pending. The prior bookkeeping review receipt was
`7d4869a76b8b4b818f549df962808561e002b478c3ccbf45192f8d2cdf816d1d`.

PR 42 has all seven exact-head checks green, but the standing reviewer held it
because the workflow rule and GPU implementation were shipped together. Draft
PR 45 now carries only the macOS eligibility workflow at exact head
`bdefe8fd2979d010c381101e8f61a26df6861528`. Astra found no actionable issue.
Its 817-byte receipt hashes to
`a2114c7fbe4bd9adbd5304c411fedd0fa2440e1aa2f20c7330c94a625c9d2859`; the
3,488-byte governed M3 proof hashes to
`673b620ef2e980d47bdbfc6004453b1816a6275cb6be70f7f381cbefb343ed9e`. PR 45
remains draft while CI and standing review run. After it lands, PR 42 will
merge origin/main with rerere disabled and no rebase, verify zero workflow
diff, rerun the physical opt-out positive and negative cases, then request a
fresh exact-head Astra review. The PR42 check receipt is 23,434 bytes,
SHA-256 `b3dc05977fb0804f06abd974ab5457956fb997d4c96be05231f56de0017a2185`.
The post-CI Astra receipt is 362 bytes, SHA-256
`21d42ff3354d3f90e251b57b8da8ac67c020a5d4355297b39fea8e79b8901dbf`.

No merged A2 provider, corrected
SDK, clean five-format package, signing, notarization, live Logic/REAPER/Pro
Tools receipt or public v0.0.4 exists. The previously described M1 light-host
gate has no recoverable local worktree, process or durable receipt and is not
counted as evidence.

At the 2026-12-26 09:24 UTC recovery pass, v0.0.4 is still not public. TONE
PR 38 merged at `06845602e6c0625dbe639f9bf96343d4ee32dd1b` after exact-head
Astra approval. The generic SDK hold-list rule is now on main, while the held
archive digest remains separate data and remains excluded from publication.

TONE PR 30 is ready for review at
`6682d9434025cc1e14b658bf58dd37dcaddd1904`. Its Linux job was requeued after
transient SDK-download HTTP 503 responses. All required code checks are now
green, and the standing reviewer has posted an exact-head APPROVE. It remains
open and ready for steward admission, with the review-verdict workflow still
recovering from startup failures. Its 49-test Python matrix passed on Python
3.12.13, 3.14.6 and the default Python lane. Transcript SHA-256 values are
`29f8a3da58c27374f21f7d532979cf97760f3a18d7c3a5398bfef3359645e86f`,
`d71a9d16e00ef6aa0d7ab7a0e01f966ebddff3f48ede7d6ada99eddbed72c675`, and
`e599079c0279dc59f6afd6b3798748cc37394a31877f5373dd1712fb68738d27`.

TONE PR 42 is ready for review at exact head
`3a8ce670bf487ad99744c4f689bb750c74a276f7`. The recovered arm64 eligibility
suite passed 119/119 assertions, retry, restored uninterrupted CPU waveform,
CLAP and three editor checks. The expanded Vellum screenshot set passed with
maximum observed footer width 406.881/460 and the saved-empty case reduced to
385.523/460. Evidence hashes are `b8796d9bb18a92f234251155c0f104131de4066524283e15231313cb4b92ea87`,
`05d4bc3b395d9a13e8a9cc711f23c909a1e1575e30eaba0880bf86b3d7ef9c20`,
`be7317ec870b397e3db90a0c807457b7d5a0dce99882cadbba8713402ed3c9de`,
and montage `1b48c3085963ee7e77efaf5889ad0417c60948a276d9ac745f99ee4b18213853`.
The PR is ready for standing review after its current CI and exact-head review completed.

The private A2 ownership repair at Pulp commit
`0d5737cb9d73704d6b42605e058b63db1ec7e6f9` passed 9/9 lifecycle cases,
1,393/1,393 assertions, and zero skips in the independent M3 proof. Its exact
binary SHA-256 is
`9bdc370794d6ca9e68ee292ad3b9d167b2d1e7521709d597c6e34ad8afaf2e4d`.
This remains private diagnostic evidence. A2 realtime support stays disabled.

The replacement M5s Claude session is externally blocked. Its latest attempt
reported Subrouter Claude account exhaustion (HTTP 503, next account in about
2h46m) and a repeated remote-diverged Vellum lane at
`fa31cc5f0e14506e615c073bd5ebf03ae859dd94`. No live editor/grouped receipt
exists. The user-provided session identity is workspace `1000290000`, surface
`1000290001`. A Codex fallback was requested for a fresh isolated editor lane,
but no fallback head or receipt exists yet.

No eligible corrected official SDK, clean five-format package, signed or
notarized v0.0.4 artifact, live Logic/REAPER/Pro Tools receipt, or public
publication exists yet.

TONE PR 40 (status reconciliation) was steward-merged at
`aed3e90af87dd5620573b761142501f6c5b201e7`, carrying exact reviewed head
`be0e1ad5c26521c08dbcebc2ff5f3313453ae297`.

Packaging audit [TONE PR 41](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/41)
was steward-merged at `70c5ef82934b83437a5b13d5fedcd8b4fcdce1dd`, carrying exact
reviewed head `d37b5f3f31f9fce42da374cccccca1b71ab8694b`. The validator now rejects
the held Pulp 1.313.0 version and digest
`6c792063343954555111e64afd88d8c7199a11a7bbfe3447460746793eea7532`. The final pre-admission focused run executed 68 tests with 2 skips (66 passed)
on Python 3.15.2. Its transcript SHA-256 is
`c4ab4e4e80d1393b12a7c3702028fbb4879f89e6b66538add08dfcadb2de82ba`. This
validation predates the merge by 37 minutes and is not a post-merge product
verification.
This is a gate repair only and does not make the held SDK eligible for publication.

Fresh Astra review of the private A2 repair
`0d5737cb9d73704d6b42605e058b63db1ec7e6f9` found no actionable source defect.
The corroborated proof remains 36 ownership assertions, 1,056 fault assertions
and 1,393 randomized assertions, with binary SHA-256
`9bdc370794d6ca9e68ee292ad3b9d167b2d1e7521709d597c6e34ad8afaf2e4d`.
Astra did not execute the build, and this evidence establishes neither a
physical-device result nor A2 realtime support.

Host-rate and matrix work has an additional private repair at
`2e43d3ffd3842c4451bebfaefa96b0e8b1f51fad`. Its worker and matrix suites passed
30 matrix and 16 worker tests on Python 3.9.6, 3.12.13 and 3.14.6. A forced-
unavailable 44.1 kHz / 127-frame serial readmission mismatch remains under
isolation, so no release gate is promoted from this work.

The same repair received a fresh Astra matrix review with no actionable
findings. The review receipt SHA-256 is
`665e6503273198ecd42b119b9ac90938a334bded842c19891c8e510def0c8505`.

## Release plan

| Gate | Evidence | Remaining work |
| --- | --- | --- |
| Pulp A2 | [Provider contract](https://github.com/Generous-Corp/pulp/pull/14187) is open. Controlled synthetic Lite and Full tests delivered 22 of 22 GPU blocks each. Both paced runs delivered zero of 254. A2 stays off in the product. | Land the reviewed provider and verify model-specific equivalence, reset, isolation, fallback and deadlines. Blocking readback supplies no realtime evidence. |
| Eligibility and authentication | [Eligibility](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/16) and [authentication](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/15) merged. The M3 diagnostic passed 119 eligibility assertions. | Verify the actual control, reason text, explicit CPU selection, unavailable provider, persistence and logout in each live host. |
| Host rates | [Rate changes](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/17) merged. The [96 kHz converter repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/33) merged. The private headless run passed at all three rates. | Repeat impulse, tail, latency, fallback and restore on the release SDK and in the three hosts. |
| Independent matrix | [Harness](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/18) merged. [Receipt checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/24) [merged](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/73c1919c89101216a9116c808be82728907422c6). [Deadline and fixture checks](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/28) merged. All six cells passed on the private A1 build with scoped Mach scheduling. Earlier builds missed deadlines or substituted CPU audio. | Repeat on the release SDK with one and four independent instances at 32, 64 and 128 frames with CPU/GPU/GPU/CPU order. Require A/A agreement, per-lane residual at or below −95 dBFS, p95 callback duration within the buffer budget (0.667, 1.333 or 2.667 ms at 48 kHz, rounded here), zero deadline misses and zero unexpected fallbacks. |
| Editor and grouped execution | Vellum 0.2.13 includes [Dawn initialization](https://github.com/Generous-Corp/vellum/pull/1606) and [mixed-provider isolation](https://github.com/Generous-Corp/vellum/pull/1627). Neither proves the reported Logic warning has cleared. The Vellum owner retains the editor and grouped work. | Verify editor open, close, reopen and multi-instance behavior in Logic, REAPER and Pro Tools. Keep editor rendering separate from audio acceleration. |
| SDK | [Vellum 0.2.13](https://github.com/Generous-Corp/vellum/releases/tag/v0.2.13) is pinned by [Pulp's merged update](https://github.com/Generous-Corp/pulp/pull/14270). The [macOS shipping issue](https://github.com/Generous-Corp/pulp/issues/14167) is open. | Hold Pulp 1.309.0 through 1.313.0. The 1.313.0 provider is clean but the static format archive still contains development markers. Require an official release containing the reviewed A2 implementation. Verify the tag, source commit, lock, Pulp and Vellum archive digests, AAX identity and the actual headers, libraries and provider used. Repeat shipping scans on the complete SDK, provider and products. Exclude source installs. |
| Packaging | [Validator](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/20), [checklist](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/21), [PACE policy](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/25) and [bundle reads](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/29) merged. | The [arm64 validator](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/34) merged. Rebuild clean Standalone, AUv2, VST3, CLAP and AAX, verify all component bills of materials and bind executable and archive hashes. |
| Signing and live tests | No eligible signed package was verified in this snapshot. Prepared manifests are inventories only. | Verify PACE on AAX, strict Developer ID signatures, notarization acceptance, stapling and Gatekeeper. Match the installed bytes to the final payload and loaded modules. Collect separate Standalone, Logic AUv2, REAPER VST3, REAPER CLAP and Pro Tools AAX receipts. |
| Publication | No eligible release has passed the final review. | Obtain independent release review of the final source, package and receipts. Publish only those verified bytes and verify the public URL, SHA-256, source commit, SDK, Pulp and Vellum versions. |

## Recovery and next actions

The [verified main commit](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/1bde8c49050c85432572d8680e054ea0b808a5e2)
includes the [A2 importer](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/26),
the deadline harness and the 96 kHz converter. The [rate checker](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/30)
has its tests and calibration on the ready, open branch at exact head
`6682d9434025cc1e14b658bf58dd37dcaddd1904`. The [renderer restore change](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/35)
was already merged at `36d03f5a2a5ba878eb8ed0029857e354a373a5f6`. The renderer
passed all seven checks and exact-head Astra review. The [ownership plan](https://github.com/danielraffel/pulp-planning/blob/main/architecture/2026-12-24-tone3000-gpu-release-goal.md)
assigns the editor and grouped execution to M5s. The replacement session is
currently blocked by Claude account exhaustion and a repeated remote-diverged
lane. No live editor/grouped receipt exists. A Codex fallback is prepared at
`5c19cc93a0c7f12489657ce3209cbdfc8d1f9767` pending exact-head review.

### Official SDK investigation

- [Pulp 1.313.0](https://github.com/Generous-Corp/pulp/releases/tag/v1.313.0)
  matches the [tagged source](https://github.com/Generous-Corp/pulp/commit/d7d72625dba68845680594aa26109bf8af814ce5).
  The 197,058,147-byte arm64 SDK tarball from the release job matches
  the published asset digest `6c792063343954555111e64afd88d8c7199a11a7bbfe3447460746793eea7532`.
  The 75,520,545-byte Vellum 0.2.13 archive matches the lock and bundled
  record at `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`.
  The SDK preflight compared all 7,342 entries with the extracted tree.
  Its 467-byte log hashes to `64f583534f8a0ef5a2b9d50c060b5694bd24fba7090add02ebc78e76a2d8ca02`.
- The tagged scanner cleared all 18 markers for the Vellum provider,
  GPU audio archive and wgpu dylib. The 752-byte scan log SHA-256 is
  `a0aaa77293063adda9e38c6e2eaeaf28d7f6f7bcfe76fe47b001aa875d2c4ae3`.
  A broader scan found `watcher_loop`, `PULP_RELOAD_DEV_WATCHER_ACTIVE` and
  `PULP_RELOAD_LOGIC_PATH` in the 4,028,536-byte `libpulp-format-core.a`,
  SHA-256 `0677adf425d810bf7502a51c7d5cbb629cf1268d06b7bafa23f5aa6c6397c6fc`.
  All three hits came from `reloadable_editor_shell.cpp.o`. Of 95 primary libraries,
  91 cleared both checks. Two empty archives and one anchor library lacked
  conclusive symbol evidence. The 15,145-byte inventory has SHA-256
  `3660bfe9c7dea15dc59a9947caa63bcf89152f790e33acf7810789ba0ff520f9`.
  Keep 1.313.0 out of publication. The SDK also lacks the new A2 provider.
- The [SDK provenance PR](https://github.com/Generous-Corp/pulp/pull/14279)
  remains a draft. Local successor `c7a686966627b7fcfc01d593b7115d1497438510`
  returned zero from the M3 gates with 33 checks unavailable. The log hashes to
  `35cd4d96521ffee4a82f00cf902f258903724f3637fcfabd961ab93fea52aec3`.
  The next private commit `ad10012abf1eb694f6c2a998b37a15f97ab67fb3`
  passed both readers on the real release marker. Review still found different
  Vellum inventory requirements at package load and bundle attachment for source installs.
- At local packaging test commit `29dea715f36742d629d4b4d91d10b40b09be116d`,
  the clean macOS SSH run passed all 122 tests without skips. The 11,723-byte
  transcript hashes to `90740c97c78de5f72da908d1c56b33f57591bf5b0afa261856e7f595e1bc8766`.
  These tests use fixtures. No signed product was accepted.

### Held SDK link diagnostic

[Clean TONE3000 source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/e3e5515911d248cd495c6777af37df67ce1953dd)
linked all five formats with the held 1.313.0 SDK. All five executables and
their five bundled providers cleared the 18-marker scan. The provider SHA-256
was `8ec77457224ea5eaab4c15b063ab595116709523f3c260a67603831483b2576c`.
The 5,551-byte diagnostic inventory hashes to
`1a253f07b1694df0efa9d2222e90803ba7289d86b9906bb89cc151187e527303`.
No distribution signing, installation or live verification used these bytes.

| Diagnostic executable | Bytes | SHA-256 |
| --- | --- | --- |
| Standalone | 6,976,696 | `f85ccb0a10254640e892bb0a70d63b458ebef63d4974f219dba4a8a2b20270f7` |
| AU | 5,283,736 | `7e2c53e1f4f9232b47328ffb9834990bd1779ee0bef526e7753606d149f58431` |
| VST3 | 5,351,288 | `d7c4dd2bd8fd36c821c8761cbd7042d58ef1b3160b57834a8f9e1e01f42c363b` |
| CLAP | 5,344,856 | `df2ae5eaa2636954005d8f41bed6f3087fbce4ea665d0dfe4f79ded8f0886e2f` |
| AAX | 6,051,560 | `a14b4c49baacfb8272c9db09cc34b7ecb42d5e5c407e6fce2ce8b144589448d4` |

The local plist repair at `52b5751d0b08a6618f2967f97b3debad72e24696`
passed 65 macOS tests with no skips. The transcript hashes to
`d9a09dca63a0a44933851d54e4a8383c5e6076d91fafcc87936d301bc87e3d80`. Inventories
for Logic 13.0.1, REAPER 7.86.0_f6d0464u and Pro Tools 26.4.1.179 explicitly
set both live verification and A2 realtime claims to false.
[Prepared receipt handling](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/36)
was merged at `dd09872024505980940db8b2bc923396ee546411`. This inventory
covered AU, VST3 and AAX only. Standalone and a separate REAPER CLAP session
remain open as well. Follow the
[five-format checklist](https://github.com/Generous-Corp/tone3000-on-pulp-native/blob/main/docs/release-v0.0.4-checklist.md#live-host-receipts)
for sign-in, persistence, logout, editor, DSP, identity and all three rates.

### Private A1 rate and independent matrix results

The M3 run `a1-vellum-0637` used local TONE3000
`a8942a3b78f01a59638893c64f53fefff5402167` and a development SDK
with the GPU audio library and headers from Pulp
`465b4a6df1e647b8b962adf42ac997d1a6a93fbf` and Vellum 0.2.13.
The 1,391,848-byte GPU audio library hashes to
`334d3db019081b3d30d6c69eb153923b0fa6bee8c492b3034e633a7dce319334`.
The 265,976-byte rate receipt hashes to `3d7f7dc35f104a342fdea08f04214cbca13d3245f6d5b360a58e5954baa82fe4`.
The 8,248,440-byte renderer hashes to
`2898fe5d6c716abda4d98ae14f3813611e3c0c36d512f9af7a7e31dad5803d3e`.
At 44.1, 48 and 96 kHz, respectively, the impulse and tail comparisons
covered 88,200, 96,000 and 192,000 frames, peaked at −114.95, −128.75 and
−104.91 dBFS and reported 382, 384 and 844 frames of latency. Each delivered
748 GPU blocks without misses or fallbacks.

The matrix used the same model and input as the earlier matrix below and
the opt-in Mach scheduling policy for the benchmark thread. The 8,249,768-byte
paced renderer hashes to `8245f71a09543b7d24b742fdfcb2f0501386889a9feef5b186169662744e6a31`.
The 37,412-byte matrix receipt hashes to `75c44107df32f01c5c98e7a5397693fd038a62076e717fbea2cd57b28777527d`.
All 24 runs restored the thread policy. Independent rechecking covered
424,424 timing rows and 194 files across both runs. The 31,628-byte checksum
list hashes to `8722894bcd78777a19a9f3b7080a98b74f54040cb56846168fefa4276c71b8d1`.

| Instances | Frames | Callback p95 in µs, CPU / GPU / GPU / CPU |
| --- | --- | --- |
| 1 | 32 | 62.46 / 3.46 / 4.46 / 63.67 |
| 1 | 64 | 124.25 / 7.00 / 7.17 / 124.54 |
| 1 | 128 | 459.33 / 9.38 / 8.25 / 457.46 |
| 4 | 32 | 236.79 / 10.71 / 10.79 / 241.17 |
| 4 | 64 | 506.17 / 17.00 / 16.25 / 512.92 |
| 4 | 128 | 879.01 / 23.04 / 26.38 / 1009.00 |

All lanes matched their own repeat. Peak residuals were −100.85, −100.51,
−100.67 and −100.60 dBFS over 969,722 aligned frames. Each GPU lane delivered
7,576 blocks with 384 frames of latency. There were zero scheduled misses,
callback overruns and CPU substitutions. These results apply to this private
A1 source combination only. Repeat after the numerical fixes and on the official SDK.

An earlier scheduling run had zero scheduled misses but three substitutions
on the third lane in the second four-instance GPU run at 64 frames. It
failed A/A. Its 66,519-byte diagnostic hashes to
`f9432c25dc4e49ecc496263a2a730732341bdb531b5d0025a872023d63461e5a`.

### Earlier private M3 diagnostics

These runs used TONE3000 `395a14dfe471247e8e8cda123a2703b9c19afa8e`,
Pulp `c52ff8cf53c330a88c4da3a7a824140908c3db0e`, Vellum 0.2.13
and a non-distributable source build. The 8,248,296-byte renderer hashes to
`d19662d75f98902af1ac4bb7e51f937fddeb05cbff2c050b617790c7b11d0d21`.
The M3 receipt root is `$HOME/Library/Logs/tone3000-release/a1-telemetry-0616`.

The 265,655-byte headless rate receipt `rates/summary.json` hashes to
`916055b3a4e515b607f5adf2d768ae4098fe6b7c2656e9f7733785c3114976cd`.
The restored impulse and tail tests used 128-frame callbacks.

| Host rate (Hz) | Compared frames | Peak (dBFS) | Latency (frames) | GPU blocks | Misses | Fallbacks |
| --- | --- | --- | --- | --- | --- | --- |
| 44100 | 88200 | -114.95 | 382 | 748 | 0 | 0 |
| 48000 | 96000 | -128.75 | 384 | 748 | 0 | 0 |
| 96000 | 192000 | -104.91 | 844 | 748 | 0 | 0 |

The 56,240-byte independent matrix receipt `all-cells/diagnostic.json`
has SHA-256 `b563b163beb20097d2e7cf1790f722452526329e47e9a248b28b6d3375cdfcad`.
The model and input WAV hashes are
`ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1` and
`dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80`.
Columns use CPU, GPU, GPU, CPU order at 48 kHz.

| Instances | Frames | Callback p95 (µs) | Scheduled misses | Callback overruns |
| --- | --- | --- | --- | --- |
| 1 | 32 | 72.12 / 3.75 / 3.72 / 80.92 | 4 / 0 / 2 / 11 | 0 / 0 / 0 / 2 |
| 1 | 64 | 145.21 / 8.67 / 6.83 / 136.13 | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 |
| 1 | 128 | 501.92 / 10.71 / 8.25 / 500.64 | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 |
| 4 | 32 | 274.46 / 33.00 / 28.33 / 274.21 | 19 / 0 / 0 / 3 | 6 / 0 / 0 / 3 |
| 4 | 64 | 487.21 / 112.39 / 86.39 / 461.63 | 1 / 10 / 4 / 6 | 1 / 9 / 3 / 3 |
| 4 | 128 | 999.67 / 36.79 / 43.75 / 864.75 | 4 / 0 / 0 / 0 | 3 / 0 / 0 / 0 |

A/A matched on each lane. The peak residuals were −100.83, −100.52,
−100.67 and −100.60 dBFS over 969,722 aligned frames. Each GPU run
delivered 7,576 blocks per lane, with 384 frames of delay and no fallbacks.
**The matrix failed on deadlines.** Keep original raw scheduling and
callback timings when testing audio-thread policy. Rerun against the
approved SDK and independently verify live hosts.

### Open implementation findings

- Private Pulp format repair `332c1500e6e82c93ff80b04f36039070998e64f8`
  passed the four shipping scan gates on the 4,046,480-byte release-profile
  archive, SHA-256 `a7ff9cc7d65641cebbcc89d94ea83db4b8ff510b6313f9d6965308177e775d70`,
  and installed consumer. The development control failed as required.
  Reload checks passed 33 assertions in five cases. The build used the
  in-tree Pulp UI. The official Vellum-mode SDK gate stays open.
- Private TONE3000 `608f8a22784a2e029f62de98eb6c936ffd519f7a` compared
  the real A2 capture with SHA-256
  `2d2d744516dc0197737a2c5001010429692d4cb20d72b08264781de626fcf4ca`
  against a provider-disabled Pulp build based on
  `f3f46cf413e7bb3730f06e8d9122cf6fcd59f627`. Cold scalar peaks differed by
  0.0641502 (Lite) and 0.0601436 (Full). After 50 silent 128-frame blocks,
  the maximum difference over 16,384 samples per tier was 8.9407 × 10⁻⁸.
  The 8,011-byte report hashes to
  `cf3c9373616855e905f133e10e31f2dffbace41eb8e344c32de5e7ba0d80368a`.
  Verify matched prewarm on the actual GPU path.
- Private worker commit `9846aa37da4c249d81b48eafff6175d0732fb749`
  separated offline deliveries and passed the playback, bounce and return
  control without re-preparation. The 7,311-byte transcript hashes to
  `257d625554219eb209ab85a901b4d0c300a0bca0f9946d4b68bc0513b5d00053`.
  After the bounce the GPU remained fenced as required by this SDK.


- A2 adapter repair `86f3655bb407406cd12931147b0fa8e65a0c1057` addressed
  backend ownership and delivery accounting. The tests used synthetic temporal
  weights for both tiers and an off-callback wait for controlled publication.
  They establish no actual-capture GPU parity. Metal passed 36,023 assertions
  in 135 cases. GPU-disabled passed 31,686 in 121 cases. Each model delivered
  22 of 22 controlled blocks and 21 GPU plus one CPU block under forced
  underflow. Maximum absolute error was 3 × 10⁻⁸. At 48 kHz and 64 frames,
  each paced trial delivered zero GPU blocks after two priming callbacks.
  All 254 due blocks used CPU. The 2,054-byte timing summary hashes to
  `c7206535c94f5ecc80a376afba3bcdedf06288ff9c9eb763e62d64b246a7d051`.
  Parallelize the serial kernel and verify actual deadlines before considering opt-in.
- Worker test commit `9bbe01f8a89415d83fed3272dacb0969d915bf61` supplies
  an explicit realtime context to paced headless callbacks. The prior host
  overload rendered offline. On M3 each of 32, 64 and 128 frames delivered
  all 766 due GPU blocks. The intentional burst produced 30 double misses.
  The 5,845-byte transcript hashes to
  `98cd26918831535ff6a51f2c9de2e7c69b99f598ef701c0aa49ef5c6d59f148d`.
  Resolve converted block limits, deferred retirement and
  per-stage receipt validation before advancing the worker draft.

### Previous implementation checkpoints

- The private A2 contract successor `87338100c1df16271292c866aa2b84840c7b548c`
  fixes stale sequence and causal history after reprime. The regression
  failed before the change. The focused A2 suite passed 156 assertions
  in 10 cases afterward. Full gates and independent review are separate.
- The adapter at `206a1e5a815c161a88d860ee91eced5b3990ced7` fixed session
  creation. The direct provider passed 3,841 assertions in 12 cases.
  The factory test passed 17 assertions but delivered **zero GPU callbacks**.
  Review found that a non-owner could release a live backend. Require
  owner isolation, positive Lite and Full deliveries, causal equivalence
  under fallback, watchdog progress and a fresh GPU-disabled build.
  The 3,534-byte M3 summary hashes to
  `ba4e289699ac5c850e44da845df07001e3b10d85ca23e98674a135e893c8a704`.
- The [worker PR](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/27)
  is still a draft. Local `3163a727b14efabff1ff8bae7d861b72320d57ef` fixed
  CPU-only setup and silent miss accounting. The 6,265-byte M3 receipt
  hashes to `14e459ac80ce0187306ea7c9497d8ab72f5a3fc3acf0445dea4890d8f3bdf7f4`.
  Review requires offline and large-block safety, bypass teardown,
  accurate degraded status and deterministic rejection of silent misses.
- Renderer commit `0c7e0f9cc6b556f1020b5f1e926990d2652c81ad` rejects
  aliases of both restore inputs and collisions between outputs. The old
  renderer overwrote the test WAV. The repair passed 8,193-frame comparisons,
  the complete 1,200-frame fade and direct T3R2/T3R3 settings checks on M3.
  The 8,224,840-byte renderer hashes to
  `0dd95632cd8c1b5dd2f0c2b2d9886ae379335848709c13db093be18e4fb52e3b`.
  The 2,620-byte log hashes to `a8c3ff92476e7e1e0b0eb1c1e621a27d7aed1a5545c8aed621a03586d237e72f`.
  Restoring a GPU request does not prove GPU delivery.

### Earlier observations

- Local Pulp commit `0e7ac32cde399180281ceebaccd8c6714ffa5913` passed
  3,554 assertions in 73 transport cases and 61,110 assertions in the private
  GPU group (188 passed, one provider-disabled case skipped). The 95-target
  census passed. In the private M5 log directory
  `$HOME/Library/Logs/tone3000-release/recovered-0312`, the 6,212-byte
  `pulp14187-0e7ac32-focused-tests.log` has SHA-256
  `1e0b43318abe1f6fb30595447ff9b63dc958305d15fd6dede2339d45086afd14`.
  The 117-byte `pulp14187-0e7ac32-census.log` hashes to
  `c1890a1e755dce53c42357d50509c8b281c9e62749b66f7adffc5a78b269c11e`.
  These are focused tests on a local successor of the PR.
- Separate private A2 adapter commit `73f35ebb38e671483b68fb8d11f9e3c526880105`
  moved the session out of the creation result before checking that result.
  The success predicate then failed. Require direct GPU deliveries with the
  real Lite and Full paths, an independent CPU oracle, fault recovery and
  a Dawn-disabled link test. Keep A2 off in the product.
- The M3 generic A1 control used TONE3000 `837da15b6ef33c9f5828f5bd962512b2a865c855`,
  Pulp audio `b3d8a10b979d4664c005b90a97da8935d9299ad0` and Vellum 0.2.13
  from a private source build. The 8,224,104-byte renderer SHA-256 was
  `0f403104a8c28077a70175f0980f4d3ed73046e43fd5d8642aa374d73d77cc13`.
  Each restored 128-frame run covered two seconds. The peak residuals were
  −103.08, −117.14 and −96.94 dBFS at 44.1, 48 and 96 kHz respectively.
  GPU latency was 382, 384 and 844 host frames including conversion.
  Each GPU log reported 748 GPU blocks, zero fallback blocks and zero
  scheduled misses. The 3,242-byte M3 receipt
  `$HOME/Library/Logs/tone3000-release/a1-integrated-0549/rate-baseline/diagnostics.json`
  hashes to `715ef237137855ba706d326f39491ffbe9c56882afd48444b5cfa954b23deb0d`.
  The provider dropped the requested arithmetic mode during setup.
  Repeat this control with verified kernel selection, the full recording and
  a qualified SDK before drawing any release conclusion.
- The previous renderer rejected a valid T3R2 rig during preparation.
  Local tests at `a16f382f11836caac34f71dd4daaf38b52dc1476` restored
  T3R2 and T3R3 rigs and compared all 8,193 frames of the GPU-requested
  seed and restore with zero peak difference. A saved preference alone
  cannot establish GPU delivery. The M3 transcript
  `$HOME/Library/Logs/tone3000-release/restore-canonical-0607/compact.log`
  is 1,278 bytes, SHA-256
  `d85027d9b2b5f3ee37a449bd2e767ec23b661b41ece35c0b8c35290af0f2df0e`.
  This preceded the output checks above.

- The public v0.0.3 installer and checksum were downloaded again. The bytes
  matched the published hash. `pkgutil --check-signature` reported trusted
  notarization, `xcrun stapler validate` passed and Gatekeeper accepted the
  installer. Transcript SHA-256
  `3ecc230449976b7ac0c8e6c5e3d679a84445fcd5fda60cdf7c273eca17493bb2`.
  This is a recovery reference only. It lacks PACE wrapping.
- A short M3 worker-shadow diagnostic at 48 kHz reported 384 frames of
  latency, 30 GPU deliveries and no fallbacks. The GPU WAV SHA-256 was
  `20459cb07d8184ec5a73a524280c165fa7ac482dcb888adfcd358189422b38ee`.
  This 4,096-frame test does not qualify a full recording or a live host.

- The A2 importer rejected missing root weights and raw NUL suffixes after both
  defects reproduced. The CPU loader also rejected the trailing data after
  repair, with a byte-identical valid control. At local TONE3000 commit
  `c205d99635bc6644493607e89b57096813acf6d0` the importer passed 119 synthetic cases and
  ten checks each on 24 local Lite/Full pairs. They included 20 unique factory
  models from nine presets. Binary size 392,528 bytes, SHA-256
  `b3ecd75702d4f239e56405f578421078183f0122ff398451fc25f408f09c5b1d`.
  Local receipt SHA-256 `8b1b6612e19f9565f281ae174adccc5b8bc01bc0566f0860c50c1b7adb6ca230`.
  This tests model selection and weights only. A2 remains disabled for GPU audio.
- The local Pulp provider now rejects a mismatched token slot before encoding.
  Reversed buffer allocation is covered by a regression test. The locally
  modified 11,332,000-byte test binary has SHA-256
  `41a93c1602e046b8486c6f4a534d41d39bf840dcc96f3b2054f56c93f64c0c19`.
  These changes still require independent review and admission.
- The local host inventory tools passed 25 tests on each of two Python versions.
  Five earlier prepared manifests used four diagnostic bundles and one older
  installed AAX. The checksum list hashes to
  `80e94561b598d45ca66a70ffea45f5cebf1cd68b5594859f7c218abe522ede2f`.
  No live playback was tested. The release must use a single qualified build.
- The [installer validation repair](https://github.com/Generous-Corp/tone3000-on-pulp-native/pull/20#issuecomment-8084270220)
  passed 38 native tests. It rejects the PACE signature link and nested
  metadata in the expected AAX layout. A separate change must validate
  that layout. A [Pulp build-info repair](https://github.com/Generous-Corp/pulp/pull/14279)
  has a local successor at `34b30657f73835934cd3190ba42c68aa931395a1`.
  It rejected mismatched UI modes and non-boolean markers after the old code
  accepted a false marker with Vellum enabled. Four generated records passed. The original downloaded archive must
  be hashed externally, since its own digest cannot be embedded in it.
- The checklist repair separates the required independent build evidence
  from the later validation, host and publication steps. Configuration must
  still prove which imported libraries, headers and provider were used.

### M3 independent matrix, 48 kHz

This is historical, pre-change evidence from local builds, independent of
the status document's commit. The diagnostic used the pinned inputs below.
The renderer came from local TONE3000 commit
`05c290769885cfd94fbfb5630b404dba57eec26f`. The local diagnostic driver
(SHA-256 `6abc9c916a8dd326d945e4b8f23aaf1bf60b4ee6c229c13b0a994ced33ffdfa5`)
collected failures without producing a qualifying matrix summary. It used
the comparison and parity helpers from local TONE3000 commit
`c4e073f3765ed3180a3df6f3c52f3a62395b3909`. The non-distributable Pulp
source install recorded `fd38d5e0cc9c08c0d4eba7002eba9f2d1130338b` and
Vellum 0.2.13.
The 8,199,272-byte renderer has SHA-256
`bffe178c95eb1d604e4ac046e3d378e0150a2049bd4e2a070fd17f96bf47df52`.
The local provider has SHA-256
`8ec77457224ea5eaab4c15b063ab595116709523f3c260a67603831483b2576c`.
The 45,410-byte diagnostic record has SHA-256
`f0b5eb5573e8b109188a02e6d8720ef0dfc7f2fc657ff4dfb11f44dfb1464cfb`.
All 24 trials completed. Each column lists results in CPU, GPU, GPU, CPU order.
Times are rounded to the nearest microsecond.

| Instances | Frames | Callback p95 (µs) | Deadline misses |
| --- | --- | --- | --- |
| 1 | 32 | 326 / 1084 / 1019 / 316 | 2 / 7546 / 7242 / 27 |
| 1 | 64 | 580 / 1093 / 1086 / 580 | 3 / 5050 / 4151 / 0 |
| 1 | 128 | 1073 / 1099 / 663 / 1083 | 0 / 0 / 0 / 0 |
| 4 | 32 | 533 / 1899 / 1899 / 546 | 329 / 18958 / 19172 / 615 |
| 4 | 64 | 1324 / 1961 / 1953 / 1237 | 1947 / 6788 / 6964 / 969 |
| 4 | 128 | 2550 / 2066 / 2010 / 2510 | 763 / 102 / 40 / 308 |

The same-backend repeats were byte-identical on every lane. GPU runs
reported 7,576 delivered blocks for one instance or 30,304 in aggregate
for four, zero fallback blocks and 384 frames of latency. The aggregate
cannot establish equal delivery on each lane. Over 969,722 aligned frames the peak residuals were −90.70,
−90.19, −85.82 and −89.37 dBFS for lanes 1 through 4 at all buffer sizes.
Lane 1 also reached −90.70 dBFS alone. The four 64-frame lanes exceeded
the limit on 298, 408, 560 and 648 samples. Investigate model arithmetic and
callback cost separately. All six
cells failed the −95 dBFS criterion. None qualifies for release.

### Recheck or repeat the historical diagnostic

The M3 evidence directory is
`$HOME/Library/Logs/tone3000-release/matrix-pacer-0350`. Keep its audio private.
In that directory, verify the saved receipt and each driver, input, executable
and library it names. This checks the original evidence without launching a host.

```sh
set -eu
cd "$HOME/Library/Logs/tone3000-release/matrix-pacer-0350"
printf '%s  %s\n' f0b5eb5573e8b109188a02e6d8720ef0dfc7f2fc657ff4dfb11f44dfb1464cfb diagnostic/diagnostic-results.json | shasum -a 256 -c -
python3 - <<'PYTHON'
import hashlib, json, pathlib
p = pathlib.Path
record = json.loads(p("diagnostic/diagnostic-results.json").read_text())
for name, expected in record["inputs"].items():
    if hashlib.sha256(p(name).read_bytes()).hexdigest() != expected:
        raise SystemExit(f"Changed input {name}")
for cell in record["cells"]:
    runs = cell["trials"]
    print(cell["instances"], cell["block"], [round(t["p95_us"]) for t in runs],
          [t["misses"] for t in runs], [t["gpu_blocks"] for t in runs],
          [t["fallbacks"] for t in runs], [round(x["peak_db"], 2) for x in cell["lanes"]])
PYTHON
```

To rerun with reserved host capacity, start in the same verified directory.
The driver needs a fresh output directory. It launches the renderer in the
order shown above, records each argument vector and saves failed cells.
Keep the original receipt. Timings and absolute paths will change on a new run.

```sh
set -eu
run=$(mktemp -d "$HOME/Library/Logs/tone3000-release/repeat.XXXXXXXX")
cp tone3000-render-model libvellum-skia-dawn-provider-d7578929598a.dylib \
   wavenet_a1_standard.nam input.wav check-gpu-parity.py compare-hosted-gpu.py \
   diagnose-matrix.py "$run/"
cd "$run"
DYLD_LIBRARY_PATH="$PWD" python3 -B diagnose-matrix.py > run.log 2>&1
python3 - <<'PYTHON'
import json, pathlib
data = json.loads(pathlib.Path("diagnostic/diagnostic-results.json").read_text())
cells = data["cells"]
expected = [(n, b) for n in (1, 4) for b in (32, 64, 128)]
if (data["scope"] != "diagnostic_only" or data["frames"] != 970106 or
        [(c["instances"], c["block"]) for c in cells] != expected):
    raise SystemExit("Unexpected diagnostic matrix")
for cell in cells:
    runs, lanes = cell["trials"], cell["lanes"]
    count = cell["instances"]
    if ([(r["trial"], r["mode"]) for r in runs] !=
            list(enumerate(("cpu", "gpu", "gpu", "cpu"), 1)) or
            [x["lane"] for x in lanes] != list(range(1, count + 1)) or
            any("error" in row for row in [cell, *runs, *lanes])):
        raise SystemExit("Missing or failed trials or lanes")
    for r in runs:
        if (r["returncode"] != 0 or len(r["waves"]) != count or
                r["callbacks"] != (data["frames"] + cell["block"] - 1) // cell["block"]):
            raise SystemExit("Incomplete renderer evidence")
        print(r["mode"], r["p95_us"], r["misses"], r["gpu_blocks"], r["fallbacks"])
    for lane in lanes:
        if lane["compared_frames"] != 969722:
            raise SystemExit("Incomplete waveform comparison")
        print(lane["lane"], lane["cpu_AA"], lane["gpu_AA"],
              lane["peak_db"], lane["above_threshold"])
PYTHON
shasum -a 256 diagnostic/diagnostic-results.json
```

### Isolating the waveform error

A separate CPU replay reproduced all 3,862,544 history-valid captured
samples byte for byte. Against a double-precision reference, the CPU
peak error was −98.634 dBFS and the GPU peak was −86.877 dBFS. The CPU
was closer on all 960 frames where CPU and GPU differed by more than
−95 dBFS. The replay report SHA-256 was
`d54d603ae5a58c86dec66e634a8f0ed7819d649af93822920229ee1f96365670`.
Compare accumulation order and activation accuracy on device before
changing the provider. Host arithmetic alone cannot qualify a GPU kernel.

A separate four-instance diagnostic at 128 frames compared the aligned CPU
shadow and GPU signals before output filtering. All four rendered files
matched the earlier GPU WAV hashes. The worst raw peak was −85.85 dBFS
on lane 3 at frame 845,113. There were 27 missed deadlines and zero fallback
blocks. The error is already present at the model output. Measure activation
and accumulation precision independently using those exact model inputs.

The local TONE3000 diagnostic commit was
`1dc0c9e26b45ecbaae1848374a051ee589eacd4c`. The instrumented renderer was
8,200,312 bytes, SHA-256
`64185667f39906d695e7d7a11823893b9db58f6876c614db782128d308be5365`.
The private 47,529,216-byte capture had SHA-256
`abe92107d3fa4596201d05b8c2e96a009704440a29b29863dd15be82b054783d`.
The alignment record had SHA-256
`832ed3a8eca34c3122fe5ba79c49a5ae45451977f462c11a1fe53146dcfa2375`.

## Diagnostic runs and remaining work

Both runs used one A1 instance, 128-frame callbacks and an impulse followed by
silence for a full second. The CPU reference delayed the model by 384 samples.
The source installation is for diagnostics only. Matching samples cannot
override a deadline miss or fallback.

| Machine | Host rate (kHz) | CPU / GPU deadline misses | GPU fallback blocks | Added latency (frames) |
| --- | --- | --- | --- | --- |
| M3 | 44.1 | 1 / 1 | 1 | 353 |
| M3 | 48 | 0 / 0 | 0 | 384 |
| M3 | 96 | 1 / 278 | 0 | 768 |
| M5 | 44.1 | 2 / 1 | 1 | 353 |
| M5 | 48 | 0 / 5 | 14 | 384 |
| M5 | 96 | 7 / 17 | 7 | 768 |

The M3 peak residuals were −117.14 dBFS at 48 kHz and −114.29 dBFS at 96 kHz.
The M5 recorded the same peak frame in each reference and candidate pair.
The next test separates late callback starts from long processing times
while retaining the original sample clock. Both runs require repetition
on an approved SDK. M3 transcript SHA-256
`9e14f6267e303ab9bdb61b14867eb74b2006a1a9b8614028423a976eee52e123`.
M5 transcript SHA-256
`12b814bcb2a160df895b7bb161f8fa3c5885e8678fe9ea01328e0ce7aec58ef9`.
The M5 renderer was 8,182,696 bytes, SHA-256
`b914e1e9bd530daca0b14b7077ccd3f6072ebaabf3629a35897eb08c9030af78`.
The separate state test retained the GPU request at 48, 44.1, 88.2, 96 and
48 kHz. It reported three prepared GPU stages at the supported rates and
zero at 88.2 kHz. Transcript SHA-256
`11dededf40f20f36ebc2fcc72aa4f370654e190057cf75d8a2a912cf7dc5ea96`.

## Evidence from the recovery cycle

- The [merged Pulp pin](https://github.com/Generous-Corp/pulp/commit/9795f48ee766c8bda14f3ef3ec4489d59e279f19) names Vellum source `b3a316e926cab262e3c41890e8393b795f0bad4d`. The 75,520,545-byte arm64 Vellum SDK hashes to `9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98`. It matches the lock.
- The [Pulp 1.312.0 SDK](https://github.com/Generous-Corp/pulp/releases/tag/v1.312.0) is 197,048,178 bytes, SHA-256 `2f99c4e7dd2e22116c62648f025b4a8b05a644b88c92ad9b8662f2f2193ed026`. It contains the older 0.2.12 provider with forbidden development markers. [Pulp's build-info change](https://github.com/Generous-Corp/pulp/pull/14279) still requires admission.
- The earlier candidate SHA-256 `eeb9feb7402ff0c58599d315669caa4e4e481f38fe28f2f818e8b7e5de78331c` is rejected. Its 181 AppleDouble members, dirty source, SDK 1.305.2, provider markers and missing AAX PACE signature preclude reuse.
- The [diagnostic source](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/3a769676b6d37bec53b1a4a00239e68b49b71107) produced a 280,768-byte eligibility test binary, SHA-256 `689d1d546a2fa73f0aff9b77c7e53390b55804f4ebff6c039b918f17a8f5af37`. It reported `GPU eligibility: 8 cases passed` against a non-distributable source install.
- The matrix inputs are the 407,452-byte A1 model, SHA-256 `ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1`, and 3,880,502-byte stereo WAV, SHA-256 `dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80`.
- The [validator update](https://github.com/Generous-Corp/tone3000-on-pulp-native/commit/426043c6847ba1c34448da037130bac8617f6284) passed 37 tests in a clean macOS shell, transcript SHA-256 `72573eeb332c259ca6f6c3830514f5e7e74b51222f7764259bda19d29a05225b`. This includes synthetic component checks. A signed installer still needs separate verification.
- The local A2 Metal session proof at Pulp commit `f2ebbfeb3d96db773991ff542f442d8cd0c8fd1f` passed 3,330 assertions in five cases. Binary SHA-256 `43545f980871a6d7ae07ed63a11b39032a9ef31cb25545a0cc305c0bfc05585b`. The 20,146-byte receipt has SHA-256 `e3c03a3ebad6781d7479a8c80cc76dcaec39cc7f2f3381490141a52d6b19e7fe`. The integration build at Pulp commit `7d79fd3b8d9c275bc99241778efca1443e5e4f7b` produced an 11,309,792-byte test executable, SHA-256 `6f0b84f83b2384e998d257414fdc41fdbe558871c4d458890ec7bc5b163776d5`. CI and review remain separate gates.

### Reproduce the pinned stereo input

Run the block from the root of an authorized local DAWbench DSP 2026
44.1 kHz library containing
`Audio/Silky Road-Guitar-1-44.1K-24Bit.wav` (5,347,784 bytes, SHA-256
`72169a0552d0a9cfc6d97644330306c8619c3586748fca5b6c657cf01d102972`).
With FFmpeg 8.0 and libavformat 62.3.100 this produced the same 970,106
stereo frames and exact WAV hash above. The release gate requires the
matching output digest. Keep source audio and renders out of Git.

```sh
set -eu
DAWBENCH_AUDIO="$PWD/Audio"
WORK=$(mktemp -d)
INPUT="$WORK/matrix-input.wav"
SOURCE_WAV="$DAWBENCH_AUDIO/Silky Road-Guitar-1-44.1K-24Bit.wav"
printf '%s  %s\n' 72169a0552d0a9cfc6d97644330306c8619c3586748fca5b6c657cf01d102972 "$SOURCE_WAV" | shasum -a 256 -c -
ffmpeg -nostdin -n -i "$SOURCE_WAV" -ar 48000 -ac 2 -c:a pcm_s16le "$INPUT"
printf '%s  %s\n' dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80 "$INPUT" | shasum -a 256 -c -
python3 - "$INPUT" <<'PYTHON'
import sys, wave
with wave.open(sys.argv[1], "rb") as wav:
    if wav.getparams()[:4] != (2, 2, 48000, 970106):
        raise SystemExit("Unexpected matrix input")
PYTHON
```

## How to resume

1. Check current worktrees, upstream commits, draft and ready PRs, required checks, SDK issues, release assets and ownership.
2. Repair review holds and red checks first. Run focused tests on each repaired commit, request adversarial review and use the independent review and admission process. Verify the merge commit.
3. Pursue independent provider, matrix, rate and packaging work during bounded external waits. Recheck the SDK and editor handoff before the next build.
4. Update the evidence on each meaningful change. Keep diagnostic runs, live-host observations and signed release receipts distinct.
