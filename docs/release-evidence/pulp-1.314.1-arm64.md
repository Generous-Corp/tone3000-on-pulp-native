# Pulp 1.314.1 macOS arm64 SDK

**Held for TONE3000 v0.0.4.** On 2026-12-26 the release scanner found
`watcher_loop`, `PULP_RELOAD_DEV_WATCHER_ACTIVE` and `PULP_RELOAD_LOGIC_PATH`
in `pulp-sdk/lib/libpulp-format-core.a`. The library contained 4,028,536 bytes
with SHA-256 `2d9e758b9275bb87417ea7325d33112d9e26d4cf17dc02f0a537083d536a38a8`.

[Release asset 948001243](https://github.com/Generous-Corp/pulp/releases/download/v1.314.1/pulp-sdk-darwin-arm64.tar.gz)
contained 197,087,308 bytes. The digest below matched both GitHub and
[SHA256SUMS](https://github.com/Generous-Corp/pulp/releases/download/v1.314.1/SHA256SUMS).
The 1,176-byte checksum file had SHA-256
`9a1ceb7185ee94c9e291fa5fad7dab6328c3c6b472301b6df0d97e33440f5c6f`.
The [tagged source](https://github.com/Generous-Corp/pulp/commit/6b0f9bdacec5cb1eee6a6a2a9ff9511b2d8c0266)
matched the SDK scanner and marker rules.

```text
c04dbae12f9f8ef961101a8835a930eb056aee3ef7b924d7a1242ff79c8d9d2e  pulp-sdk-darwin-arm64.tar.gz
```

The four scan gates were `tracing-off`, `reload-ship`, `dev-env-off` and
`bridge-exec-off`. Of 117 library paths, 113 passed all 18 marker checks.
The format library failed. Three other libraries had five unchecked symbol
checks each. The embedded and standalone Vellum 0.2.13 providers matched and
passed all 18 checks in isolation. This scan cannot verify editor behavior in a host.

Track the [macOS shipping issue](https://github.com/Generous-Corp/pulp/issues/14167)
and [watcher repair](https://github.com/Generous-Corp/pulp/pull/14294).
Repeat the archive and provider checks against the replacement official SDK.
