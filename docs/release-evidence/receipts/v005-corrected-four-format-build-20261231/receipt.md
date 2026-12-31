# Corrected four-format diagnostic build receipt

- Source: `e01c67d3fafb1c953b8cf7a7327c3e78d75e5306`
- Pulp source: `ea830d94af0ac49c5d88d86804153b318785a8be`
- Pulp SDK: 1.333.0, archive SHA-256 `0727fa699459c67834e62dc4644e01f1c6a196af6c943f77989f1987258dedb2`
- Vellum SDK: 0.2.16, archive SHA-256 `446ed864392c89651d533dcb76edd68bfee3b1ae9480d417003b9f45104de242`
- Build: governed arm64 Release build of Standalone, AUv2, VST3 and CLAP
- Build log SHA-256: `f51c93ccdbd122822f370952788e2e9a11c73b25e26784de9b93aaf05906409`
- Control-shipping scan log SHA-256: `b80bcda4238099b79d65079210fe5e4ba585febfdd1c642f1119a6af4a1ea518`
- Focused test log SHA-256: `85ba7d3df8c41405a28e5dbb6df642f32694d9e682fcae12b8be05f702da84ff`
- Four-format manifest SHA-256: `e9ee25a77a8842d90ad1573a4a6ea10a42fe421ea73a320a093f067e6b89c7b2`

Executable SHA-256 values

| Format | Executable SHA-256 |
|---|---|
| Standalone | `aeb03ae62a44d3aa48a32d60dee33a1e4f82acabdb55dc0bce9d36273d2efb8e` |
| AUv2 | `014c690ac14b81255f192fd5f9559509dbf92ae6b873d435a5e48e672bfdd980` |
| VST3 | `eef4dcc864f9cd9c860738bbd7c02b40c46db0ea3ea89e927e8291c914070755` |
| CLAP | `d39b526bdb99e9d68078fc3db0aa95957c854ff746d22e3af3eaa67078ae38b3` |

This is unsigned diagnostic evidence. It has no AAX bundle, no A2 calibration
or timing approval, no live-host receipt, and no publication authority.
The control-shipping commands generated empty sidecar stamps while the bundles
passed the governed relocatability checks. This receipt must not be treated as
a signed or releasable package.
