# Standalone app updates

A macOS build can enable Sparkle 2.11.0 through the Pulp SDK by configuring
`T3K_SPARKLE_FEED_URL` with the appcast URL. Leave it empty for builds outside
the update channel. The appcast must use HTTPS in production. A local rehearsal
can use `http://127.0.0.1:8765/appcast.xml`. For offline builds, point
`PULP_SPARKLE_ARCHIVE` at the pinned Sparkle archive. CMake verifies its digest.

Increment `T3K_BUILD_VERSION` for every published update and use the standalone
bundle's `CFBundleVersion` as the appcast's `sparkle:version`. Use a stable feed
URL for the preview channel, independent of GitHub's latest-release redirect.

The Sparkle payload replaces the standalone app. Sign its nested code inside
out, sign and notarize the app, staple it, then archive and sign the final bytes
with Sparkle's release tools. The appcast must point to that exact archive and
include its EdDSA signature and byte length. The private key is backed up in the
Fleet Agents vault under `pulp/secrets/sparkle/tone3000_ed25519`. Keep it out of
source and build logs.

Before publishing, test an older signed app against a staging feed and verify
that it discovers, installs, and relaunches the new signed build. Repeat with
a modified payload to verify signature rejection. Check that the app preserves
catalog sign-in and rig state. Verify that the installed plugin bundles have
no Sparkle framework or update preferences. Publish the matching package for
users updating AU, VST3, and CLAP.

## Publishing from a local build host

The current GitHub Actions checks do not supply a registered catalog client.
For local distribution builds, obtain the public OAuth client ID from the
independent TONE3000 registration record. Set `T3K_CATALOG_CLIENT_ID` in the
build environment before configuring a fresh build directory with
`-DT3K_REQUIRE_CATALOG_SIGN_IN=ON`. An existing CMake cache can retain an old
value. Keep the secret key out of builds and logs.

The [staging check](../tools/release/stage_v004.py) rejects the known rehearsal
client in the cache or any of the five executables. It checks that each
executable contains the configured client. This check cannot establish service
registration. Verify the signed installer payload against the registration
record and test sign-in in each shipped format. Start signed out, complete
sign-in and load a catalog tone. Check AU in Logic even if the standalone
app is already signed in.

Use the managed GitHub App through `ghapp` for releases built and
qualified on local infrastructure. Spectr 1.0.14 used this path to
publish a notarized installer and signed appcast. [Published Spectr release](https://github.com/danielraffel/spectr/releases/tag/v1.0.14)

1. Record the landed source revision, SDK, package architecture and
   exact asset digests. Validate the notarized package, the signed
   standalone update archive, and the appcast from the build host.
2. Prepare the release notes and draft request. Set `tag_name`,
   `target_commitish` to the full landed revision, `draft` to true,
   and `prerelease` for preview-channel builds. Keep the notes scoped
   to the architectures covered by the verified assets.
3. Create the draft using `ghapp api --method POST repos/OWNER/REPO/releases
   --input draft.json`. On a retry, read the existing draft and verify its
   tag and target revision before using it.
4. Upload the exact files via `ghapp release upload TAG FILE... --repo
   OWNER/REPO`. Compare each reported asset digest and byte length to
   its local receipt before publishing.
5. Publish with the release API by patching the draft's release ID and
   setting `draft` to false. Preserve preview status and the stable
   channel's latest release. Fetch the public metadata and feed through
   their delivery URLs and repeat the digest and appcast checks.

A standalone update replaces the app. Plugin users install the matching
combined package manually. The preview feed stays on its channel URL.

For Windows, evaluate WinSparkle with the signed standalone installer once
native Windows builds ship. For Linux, use the package manager for repository
installations and document manual upgrades for portable distributions until
the supported distribution formats are settled.
