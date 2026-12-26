"""Extract a verified arm64 SDK in a fresh directory before CMake runs."""

import hashlib
import io
import json
import re
import shutil
import sys
import tarfile
from pathlib import Path


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def unique(pairs):
    result = dict(pairs)
    require(len(pairs) == len(result), "duplicate JSON field")
    return result


def record(path):
    require(path.is_file() and not path.is_symlink(), f"expected regular record {path}")
    obj = json.loads(path.read_bytes(), object_pairs_hook=unique,
                     parse_constant=lambda value: sys.exit(f"invalid JSON number {value}"))
    require(type(obj) is dict, f"expected one object in {path}")
    return obj


def release(value, minimum):
    require(re.fullmatch(r"(?:0|[1-9][0-9]*)(?:[.](?:0|[1-9][0-9]*)){2}", value)
            and tuple(map(int, value.split("."))) >= minimum, f"held or invalid version {value}")


def prepare(root, archive, expected, vellum, digest, source, sha, sdk, version):
    release(sdk, (1, 313, 0))
    release(version, (0, 2, 13))
    for path in (archive, vellum):
        require(Path(path).is_file(), "expected a regular archive")
    snapshot = Path(archive).read_bytes()
    require(snapshot and hashlib.sha256(snapshot).hexdigest() == expected, "wrong Pulp archive")
    require(Path(vellum).stat().st_size and hashlib.sha256(Path(vellum).read_bytes()).hexdigest() == digest,
            "wrong Vellum archive")
    print("Pulp SDK SHA-256", expected, "Vellum SHA-256", digest)
    root = Path(root)
    require(not root.is_symlink() and root.is_dir() and not any(root.iterdir()), "expected fresh directory")
    root = root.resolve(strict=True)
    with tarfile.open(fileobj=io.BytesIO(snapshot), mode="r:gz") as package:
        # These SDKs ship as directories and regular files. Reject link redirection
        # before writing any entry, including alternate CMake dependency paths.
        seen = set()
        for member in package:
            name = member.name.split("/")
            require(name[0] == "pulp-sdk" and not {"", ".", ".."}.intersection(name)
                    and (member.isdir() or member.isfile()) and member.mode & ~0o777 == 0
                    and member.name not in seen, f"unexpected SDK member {member.name}")
            seen.add(member.name)
        # Retain approved file modes for the full tree comparison at staging.
        for member in package.getmembers():
            path = root / member.name
            if member.isdir():
                path.mkdir()
            else:
                with package.extractfile(member) as src, path.open("xb") as dst:
                    shutil.copyfileobj(src, dst)
            path.chmod(member.mode)
    prefix = root / "pulp-sdk"
    require(list(root.iterdir()) == [prefix] and prefix.is_dir() and not prefix.is_symlink(),
            "unexpected SDK root")
    for item in prefix.rglob("*"):
        require(item.resolve(strict=True).is_relative_to(prefix), f"external SDK input {item}")
    for rel in ("lib", "lib/cmake", "lib/cmake/Pulp", "share", "share/pulp", "share/pulp/vellum-sdk"):
        path = prefix / rel
        require(path.is_dir() and not path.is_symlink(), f"unexpected directory {rel}")
    config = prefix / "lib/cmake/Pulp/PulpConfig.cmake"
    require(config.is_file() and not config.is_symlink(), "invalid Pulp config")
    m = record(prefix / "sdk-provenance.json")
    require(m["schema"] == "pulp.sdk-provenance.v1" and m["kind"] == "release"
            and m["sdk_version"] == sdk and m["source_git_ref"] == "v" + sdk
            and m["source_git_sha"] == sha and m["source_git_dirty"] is False
            and m["distribution_eligible"] is True and m["ui_from_vellum"] is True
            and m["profile"] == "official-release" and m["build_profile"] == "release"
            and m["platform"] == "darwin-arm64" and m.get("archive_sha256") in (None, expected)
            and all(m["features"][k] is False for k in ("audio_probes", "bridge_exec", "tracing")),
            "wrong release SDK provenance")
    parent = prefix / "share/pulp/vellum-sdk"
    directory = parent / version
    require(list(parent.iterdir()) == [directory] and directory.is_dir() and not directory.is_symlink(),
            "expected exactly one regular Vellum version directory")
    v = record(directory / "pulp-vellum-provenance.json")
    lock = record(Path(source) / "pulp.lock")["vellum"]
    pin = lock["sdk"]["darwin-arm64"]
    require(v["schema"] == "pulp.vellum-sdk-provenance.v1" and v["source"] == "pinned-release"
            and v["verified"] is True and v["tag"] == lock["tag"] == "v" + version
            and v["version"] == version and v["archive_sha256"] == pin["digest"] == digest
            and v["manifest_sha256"] == pin["manifest_digest"]
            and re.fullmatch("[0-9a-f]{64}", v["manifest_sha256"]), "wrong Vellum provenance")


if __name__ == "__main__":
    if len(sys.argv) != 10:
        sys.exit("expected ROOT PULP_TAR PULP_SHA256 VELLUM_TAR VELLUM_SHA256 SOURCE COMMIT SDK VERSION")
    try:
        prepare(*sys.argv[1:])
    except (OSError, KeyError, ValueError, TypeError, tarfile.TarError) as error:
        sys.exit(f"SDK preflight failed: {error}")
