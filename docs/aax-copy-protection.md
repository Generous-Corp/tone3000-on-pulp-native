# AAX copy protection

Pulp AAX builds do not require PACE Fusion copy protection. A product can build,
Apple-sign, package, and distribute an AAX bundle with the Avid SDK alone.

At first-run setup, the release workflow should detect whether Fusion tooling,
wrap configuration, customer authorization, and the expected iLok/keychain state
are available. If they are present, offer the optional PACE wrapping step. If
they are absent, report that copy protection is not configured and continue with
the ordinary Apple-signed AAX release. Missing Fusion setup must never block a
product that has chosen to distribute an unprotected AAX.

If copy protection is later desired, configure the PACE Fusion customer account,
wrap configuration, and keychain/iLok authorization on the build machine, then
wrap the already-built AAX bundle before the installer packaging step.
