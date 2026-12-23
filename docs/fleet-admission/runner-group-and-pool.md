# TONE3000 runner group and TartCI pool

The TONE3000 workflows need a dedicated organization runner group. The existing
`pulp-trusted-build` group is restricted to Pulp workflows, so it cannot dispatch
these jobs. Forge uses the same GitHub API shape with group 11,
`forge-pr-safe-build`, and a workflow allowlist.

Run these commands with the owner-authorized `ghapp` identity. They are writes to
organization runner settings and are intentionally recorded here for the lead;
this lane did not run them.

```sh
ORG=Generous-Corp
NATIVE_REPO_ID=1503611686
SOURCE_REPO_ID=1502597418
GROUP_NAME=tone3000-pr-safe-build
WORKFLOW_CI=Generous-Corp/tone3000-on-pulp/.github/workflows/ci.yml@refs/heads/main
WORKFLOW_VERDICT=Generous-Corp/tone3000-on-pulp/.github/workflows/review-verdict.yml@refs/heads/main

ghapp api orgs/$ORG/actions/runner-groups \
  -X POST \
  --input - <<JSON
{"name":"$GROUP_NAME","visibility":"selected","allows_public_repositories":false,"restricted_to_workflows":true,"selected_workflows":["$WORKFLOW_CI","$WORKFLOW_VERDICT"],"selected_repository_ids":[$SOURCE_REPO_ID,$NATIVE_REPO_ID]}
JSON
```

If the group already exists, read its numeric ID and reconcile it instead of
creating a second group:

```sh
GROUP_ID=OWNER_SUPPLIES_ID
ghapp api orgs/$ORG/actions/runner-groups/$GROUP_ID \
  -X PATCH --input - <<JSON
{"name":"$GROUP_NAME","visibility":"selected","allows_public_repositories":false,"restricted_to_workflows":true,"selected_workflows":["$WORKFLOW_CI","$WORKFLOW_VERDICT"]}
JSON
ghapp api orgs/$ORG/actions/runner-groups/$GROUP_ID/repositories/$SOURCE_REPO_ID -X PUT
ghapp api orgs/$ORG/actions/runner-groups/$GROUP_ID/repositories/$NATIVE_REPO_ID -X PUT
```

The workflows use the `tone3000-gate` capability label. On each approved TartCI
host, the serving command is:

```sh
TARTCI_GH_CLI=ghapp ~/.local/bin/tartci serve macos --loop \
  --repo Generous-Corp/tone3000-on-pulp \
  --labels self-hosted,macOS,ARM64,tone3000-build-vm,tone3000-gate
```

The native repository uses the same group and labels. After the host profile is
installed, verify admission with:

```sh
~/.local/bin/tartci pool on
~/.local/bin/tartci pool status --require-ready
~/.local/bin/tartci pool supply --repo Generous-Corp/tone3000-on-pulp --class tone3000-gate --json
```

The organization group and selected repositories are the trust boundary. Verify
them before minting a JIT runner:

```sh
ghapp api orgs/$ORG/actions/runner-groups/$GROUP_ID
ghapp api orgs/$ORG/actions/runner-groups/$GROUP_ID/repositories
ghapp api orgs/$ORG/actions/runner-groups/$GROUP_ID/runners
```

