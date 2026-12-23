Adds hosted Linux x64 and Windows x64 qualification for the TONE3000 processor and editor-free VST3 and CLAP formats.

- Downloads Pulp v1.305.5 SDK archives and verifies the published SHA-256 values.
- Builds `T3K_PROCESSOR_ONLY` and `T3K_FORMAT_TEST_ONLY` without the Vellum editor.
- Runs rig-state restoration and a finite, non-silent NAM plus IR render.
- Reports the peak difference against the macOS arm64 reference without gating on the cross-CPU residual.
- Records the host-only proof limits in \`NEEDS-LEAD.md\`.
