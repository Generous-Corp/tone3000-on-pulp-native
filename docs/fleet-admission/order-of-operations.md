# Admission order

1. The lead creates the dedicated `tone3000-pr-safe-build` group and verifies
   that both repositories are selected and that only the two TONE3000 workflow
   paths are allowed.
2. The bootstrap PR for `Generous-Corp/tone3000-on-pulp` is updated so both
   `ci.yml` and `review-verdict.yml` use the group `tone3000-pr-safe-build` and
   labels ending in `tone3000-gate`. The native repository's equivalent
   workflow PR receives the same routing change.
3. Run the macOS TartCI gate on the new label. Confirm that `ci-required` and
   `review-verdict` both post for a real pull request head.
4. Merge the bootstrap PR through Shipyard issue 2502's onboard apply path. The
   workflow that posts `review-verdict` must be on `main` before the ruleset
   requires it. The owner must not apply the ruleset first, because that would
   leave every head waiting for a check whose producer is absent from `main`.
5. After the bootstrap workflow is on `main`, apply the ruleset JSON for that
   repository and perform the read-back in `ruleset-operations.md`.
6. Repeat the workflow landing, then ruleset application and read-back for
   `Generous-Corp/tone3000-on-pulp-native`.

Shipyard issue 2502 is the intended first landing path for the approved,
green bootstrap PR. This lane does not arm, enqueue, approve, merge, or change
organization settings.

