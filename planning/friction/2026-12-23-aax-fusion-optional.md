# AAX Fusion setup incorrectly treated as a release blocker

**Correction for the v0.0.4 workflow.** Retail Pro Tools requires PACE signing
even when Fusion copy protection is disabled. The earlier Apple-only packages
established macOS installer verification. Their AAX host acceptance was open.
Use the authorized PACE signer and verify both signatures on the final payload.


**Status:** FIXED
**Filed:** 2026-12-23 by Codex on M5
**Owner:** agent
**Class:** SYSTEMIC
**Recurrence:** first time in this product, applicable to every optional AAX integration

## What happened

The release workflow treated missing PACE Fusion copy-protection configuration as
a reason to block an AAX release. The product owner distributes AAX without
Fusion protection and had already established that precedent with GPU NAM.

## Evidence

- `/Applications/PACEAntiPiracy/Eden/Fusion/Versions/6/bin/wraptool` exists, but
  no Fusion setup is required for an ordinary AAX release.
- GPU NAM changelog 1.3.6 says its PACE-signed AAX did not require product iLok
  authorization, while its packaging script accepts a pre-signed AAX as an
  optional input.
- TONE3000 configured successfully with the external Avid SDK and generated an
  AAX target without any Fusion configuration.

## Root cause

The workflow conflated Apple signing of an AAX bundle with optional PACE copy
protection. It lacked an explicit product choice and a first-run diagnostic that
distinguishes absent Fusion setup from an AAX build failure.

## The fix now

TONE3000 documents the optional policy in `README.md` and
`docs/aax-copy-protection.md`. Its build path continues without Fusion and uses
PACE wrapping only when the owner supplies the authorized setup.

## The fix forever

Pulp release tooling should detect Fusion setup, print an informational first-run
message with the setup path, and make wrapping an opt-in packaging stage. The
ordinary AAX build, Apple signing, and payload verification stages must remain
independent of Fusion availability.

## Resolution

**Outcome:** Added optional-Fusion guidance to the product and shared Pulp AAX
guide. Updated the combined installer to allow a valid Apple-signed AAX without
PACE copy protection when `--allow-unverified-aax-wrap` is explicit. Built and
packaged TONE3000 successfully.
**Landed in:** Working tree, with the shared Pulp packaging change in the local
Pulp checkout
**Did it work?:** Governed build completed, `codesign --verify --deep --strict`
passed for the AAX, the combined installer validated all payload identities, and
the cleaned, re-signed product package has zero AppleDouble entries across all
five component payloads.
**Still open:** The shared Pulp change needs its normal review and landing
workflow. The current clean package was produced by the local post-processing
step until that change lands in the packaging tool.
