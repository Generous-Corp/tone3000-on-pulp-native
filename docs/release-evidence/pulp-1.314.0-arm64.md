# Pulp 1.314.0 macOS arm64 download receipts

**Held.** On 2026-12-26 UTC the two downloads below produced identical tarballs.
Both trace to [the Pulp release commit](https://github.com/Generous-Corp/pulp/commit/865fb491d98940bb41e4355e4dd17d107dbcc040).

## Official SDK

[Release asset 946400136](https://github.com/Generous-Corp/pulp/releases/download/v1.314.0/pulp-sdk-darwin-arm64.tar.gz)
contained 197,085,994 bytes. Its SHA-256 matched the asset digest and the entry
in [SHA256SUMS](https://github.com/Generous-Corp/pulp/releases/download/v1.314.0/SHA256SUMS).
The checksum file itself had SHA-256
`f68e8389c39bde06e27c5e70e17c4dff4471f967437bfbf03d3447393f8139e1`.

```text
e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9  pulp-sdk-darwin-arm64.tar.gz
```

## CI artifact

[Actions artifact 17909894270](https://github.com/Generous-Corp/pulp/actions/runs/51940361530/artifacts/17909894270)
contained 195,941,624 bytes. The ZIP SHA-256 matched the Actions artifact digest.
The sole member was a 197,085,994-byte tarball. A fresh decompression reproduced
the digest below and a bytewise comparison with the official SDK succeeded.

```text
77a806c92814960de02028c4baf679f8df19589683eda8af16090e99bcd64f44  sdk-17909894270.zip
e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9  pulp-sdk-darwin-arm64.tar.gz
```

## Why the archive is held

The static library `pulp-sdk/lib/libpulp-format-core.a` contained 4,028,536 bytes
with SHA-256 `691dc8776e6df12e8d74c870fa48753116f0f8d40a444610d43982a1a9fe32ef`.
The tagged release scan reported `watcher_loop`, `PULP_RELOAD_DEV_WATCHER_ACTIVE`
and `PULP_RELOAD_LOGIC_PATH`. See the
[macOS shipping issue](https://github.com/Generous-Corp/pulp/issues/14167).
