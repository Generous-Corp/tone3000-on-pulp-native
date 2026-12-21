# Bootstrap lane routing plan

The bootstrap lane currently names `pulp-trusted-build` and the Pulp PR-head
labels. That group is restricted to Pulp workflows, so the TONE3000 jobs remain
undispatched. Replace the `runs-on` block in both bootstrap workflows with:

```yaml
runs-on:
  group: tone3000-pr-safe-build
  labels:
    - self-hosted
    - macOS
    - ARM64
    - tone3000-build-vm
    - tone3000-gate
```

Keep the existing job names, triggers, permissions, and bounded timeouts. The
runner group must allow exactly the `ci.yml` and `review-verdict.yml` workflow
refs on `main`. This plan is a separate record because the bootstrap lane is
owned by another session; it does not edit that lane's branch.

