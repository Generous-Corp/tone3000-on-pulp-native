# Ruleset application and read-back

The lead applies each JSON file after its repository has the workflows on
`main`. If no `main-required-checks` ruleset exists, create it:

```sh
R=Generous-Corp/tone3000-on-pulp-native
ghapp api repos/$R/rulesets -X POST \
  --input docs/fleet-admission/ruleset-tone3000-on-pulp-native.json

R=Generous-Corp/tone3000-on-pulp
ghapp api repos/$R/rulesets -X POST \
  --input docs/fleet-admission/ruleset-tone3000-on-pulp.json
```

If the ruleset already exists, use its ID and replace the complete definition:

```sh
R=OWNER/REPO
RULESET_ID=OWNER_SUPPLIES_ID
ghapp api repos/$R/rulesets/$RULESET_ID -X PUT \
  --input docs/fleet-admission/ruleset-tone3000-on-pulp-native.json
```

Use `ruleset-tone3000-on-pulp.json` for `Generous-Corp/tone3000-on-pulp`.

Read back the detail and require both checks to be bound to the GitHub Actions
integration:

```sh
ghread api repos/$R/rulesets --jq '.[] | select(.name=="main-required-checks") | .id'
ghread api repos/$R/rulesets/$RULESET_ID \
  --jq '{name,enforcement,target,conditions,rules}'
```

The read-back must show `enforcement: active`, the default branch condition, and
`required_status_checks` entries with contexts `ci-required` and
`review-verdict`, each with `integration_id: 15368`. A missing integration ID or
an unreadable detail response is not admissible evidence.

