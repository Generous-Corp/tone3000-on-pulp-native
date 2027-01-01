"""Metadata and public wording for the explicitly selected 0.0.5 preview."""
import hashlib
import json
import subprocess
import tempfile

import live_a2_evidence as evidence
import preview_records
import validate_v004 as installer

# Exact paragraphs keep additional, contradictory claims out of titles and notes.
REQUIRED = (
    "TONE3000 starts on the CPU. We recommend keeping it on the CPU.",
    "A2 on the GPU is experimental and off by default. Its performance has not been fully tested or tuned. "
    "Audio can drop out on a busy computer.",
    "A2 on the GPU is available on M3 Ultra (Lite and Full) and M5 Max (Lite only), "
    "each on the macOS build it was measured on, at the buffer settings that passed for the selected delay. "
    "Everything else plays on the CPU. That includes A2 Full on M5 Max, "
    "where GPU results varied between tests.",
    "A2 on the GPU works only on Macs it was measured on. "
    "A macOS update turns it off until it is measured again.",
    "To try the GPU, use the GPU toggle on the main screen. Switch it off to return to the CPU.",
)
DELAY = ("In Settings, open Experimental GPU to change GPU delay. Safer is the default. "
         "Lower gives the GPU less time to finish each block. "
         "If a change is pending, stop playback and check the status before continuing.")
HOSTS = ("Logic", "REAPER", "Pro Tools", "Standalone")
RESULTS = ("pass", "fail", "not tested")
FIELDS = frozenset({
    "schema", "version", "source", "package_size", "package_sha256", "pulp", "sdk", "sdk_archive_sha256",
    "vellum_version", "vellum_archive_sha256", "team", "pace_verified_aax_sha256", "pace_verified",
    "copy_protected", "bundle_sha256_by_format", "release_class", "preview_manifest_sha256", "preview_records",
})


def check_host(args, receipt, require):
    require(set(receipt) == FIELDS and receipt["release_class"] == "preview",
            "unexpected preview installer evidence")
    pins = preview_records.manifest(args, True)
    require(receipt["preview_manifest_sha256"] == args.preview_manifest_sha256
            and receipt["preview_records"] == pins, "preview record pins differ from installer receipt")
    data = evidence.read_input(args.host_receipt, evidence.REPLAY_LIMIT, "preview host receipt")
    require(hashlib.sha256(data).hexdigest() == args.host_receipt_sha256, "preview host receipt SHA-256 mismatch")
    host = json.loads(evidence.json_text(data), object_pairs_hook=installer.unique_fields)
    # This is a summary supplied by the tester. Never access sign-in storage.
    require(isinstance(host, dict) and set(host) in ({"installer_sha256", "sign_in"},
                                                    {"installer_sha256", "sign_in", "playback"})
            and host["installer_sha256"] == args.receipt_sha256 and host["sign_in"] in RESULTS,
            "expected a sign-in result for this preview installer receipt")
    if "playback" in host:
        outcomes = host["playback"]
        require(isinstance(outcomes, dict) and set(outcomes) == set(HOSTS)
                and all(value in RESULTS for value in outcomes.values()), "invalid preview playback results")
    return host


def notes(host, delay):
    paragraphs = list(REQUIRED)
    if delay:
        paragraphs.append(DELAY)
    if "playback" in host:
        rows = [f"- {name} — {host['playback'][name]}" for name in HOSTS]
        paragraphs.append("Playback with GPU off and on\n\n" + "\n".join(rows))
    return "\n\n".join(paragraphs)


def verify_assets(release, expected, host, require):
    body = release.get("body")
    require(release.get("name") in (None, "", "TONE3000 0.0.5 preview", "v0.0.5-r1")
            and isinstance(body, str) and body.replace("\r\n", "\n").rstrip("\n")
            in (notes(host, False), notes(host, True)), "expected approved experimental GPU preview notes")
    # Verify both actual downloads, including the exact two spaces and LF of the checksum.
    for asset in release["assets"]:
        require(asset.get("label") in (None, "", asset["name"]), "unexpected preview asset label")
        _, size, digest = expected[asset["name"]]
        with tempfile.TemporaryFile() as output:
            subprocess.run(["ghread", "api", asset["url"], "-H", "Accept: application/octet-stream"],
                           stdout=output, stderr=subprocess.DEVNULL, check=True, timeout=300)
            require(output.tell() == size, "preview download size mismatch")
            output.seek(0)
            require(installer.stream_sha256(output) == digest, "preview download SHA-256 mismatch")
    return hashlib.sha256(body.encode("utf-8")).hexdigest()
