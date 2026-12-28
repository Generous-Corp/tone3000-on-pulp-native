"""Verify the source and Dawn stamps in the macOS arm64 GPU audio SDK."""

import argparse
import hashlib
import os
import stat
import tempfile
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, Optional, Sequence, Tuple


SOURCE_SYMBOL = "_pulp_source_stamp_text"
DAWN_SYMBOL = "_pulp_dawn_revision_text"
SHA_RE = re.compile(r"[0-9a-fA-F]{40}\Z")
NM_LINE_RE = re.compile(
    r"^(?P<archive>.*):(?P<member>[^:]+):\s+"
    r"(?P<address>[0-9a-fA-F]+)\s+"
    r"\((?P<segment>[^,]+),(?P<section>[^)]+)\)\s+"
    r"(?P<kind>.+?)\s+(?P<name>\S+)\s*$"
)


class VerificationError(ValueError):
    """The archive does not contain the required verified stamps."""


@dataclass(frozen=True)
class Symbol:
    member: str
    address: int
    segment: str
    section: str
    kind: str


@dataclass(frozen=True)
class Verification:
    archive: Path
    source_member: str
    dawn_member: str
    source_sha: str
    dawn_sha: str


def _sha(value: str, label: str) -> str:
    if not isinstance(value, str) or not SHA_RE.fullmatch(value) or not set(value.lower()) - {"0"}:
        raise VerificationError(f"{label} must be a non-zero 40-hex SHA")
    return value.lower()


def _run(command: Sequence[str], fd: int) -> str:
    try:
        # On macOS, opening /dev/fd/N duplicates the same file description.
        # Reset its offset for each child, which inherits only this extra fd.
        os.lseek(fd, 0, os.SEEK_SET)
        result = subprocess.run(command, check=True, capture_output=True, text=True,
                                pass_fds=(fd,), timeout=60)
        if result.stderr.strip():
            raise VerificationError(f"Apple tool reported an archive problem: {result.stderr.strip()}")
    except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
        detail = getattr(error, "stderr", "") or str(error)
        raise VerificationError(f"Apple tool failed: {' '.join(command)}: {detail.strip()}") from error
    return result.stdout


def _parse_nm(output: str, archive: Path) -> Dict[str, Symbol]:
    found: Dict[str, Symbol] = {}
    for line in output.splitlines():
        # Darwin prints indirect definitions as "alias (for target)".
        # A reference to a stamp is not a definition, but an alias *named*
        # like a stamp must fail even beside a valid direct definition.
        if SOURCE_SYMBOL not in line and DAWN_SYMBOL not in line:
            continue
        definition = re.sub(r"[ \t]+\(for [^()\s]+\)[ \t]*$", "", line)
        names = [word for word in definition.split() if word in (SOURCE_SYMBOL, DAWN_SYMBOL)]
        if not names:
            continue
        match = NM_LINE_RE.match(line)
        if not match or names != [match.group("name")]:
            raise VerificationError(f"unrecognized stamp definition in {archive}")
        name = names[0]
        if name in found:
            raise VerificationError(f"duplicate {name} in {archive}")
        if match.group("archive") != str(archive) or not re.fullmatch(r"[A-Za-z0-9_.+-]+\.o", match.group("member")):
            raise VerificationError(f"unexpected archive member for {name}")
        kind = match.group("kind")
        if kind != "external":
            raise VerificationError(f"{name} is not a defined external symbol")
        found[name] = Symbol(
            member=match.group("member"),
            address=int(match.group("address"), 16),
            segment=match.group("segment"),
            section=match.group("section"),
            kind=kind,
        )
    return found


def _field(block: str, name: str) -> str:
    fields = [line.strip() for line in block.splitlines()
              if re.match(rf"{re.escape(name)}\b", line.lstrip())]
    if len(fields) == 1:
        match = re.fullmatch(rf"{re.escape(name)}[ \t]+(\S+)", fields[0])
        if match:
            return match[1]
    raise VerificationError(f"otool section requires one well-formed {name}")


def _const_section(load_commands: str, archive_member: str) -> Tuple[int, int]:
    objects = re.findall(r"(?m)^MH_MAGIC_64\s+ARM64\s+\S+\s+\S+\s+OBJECT\s+", load_commands)
    if (not load_commands.startswith(archive_member + ":\nMach header\n")
            or len(objects) != 1 or load_commands.count("Mach header") != 1
            or "LC_SEGMENT_64" not in load_commands):
        raise VerificationError(f"{archive_member} is not an arm64 Mach-O member")
    sections = []
    for block in re.split(r"(?m)^Section\s*$", load_commands)[1:]:
        section, segment = _field(block, "sectname"), _field(block, "segname")
        if (section, segment) != ("__const", "__TEXT"):
            continue
        address, size = (_field(block, field) for field in ("addr", "size"))
        if not all(re.fullmatch(r"0x[0-9a-fA-F]{16}", value) for value in (address, size)):
            raise VerificationError(f"{archive_member} has invalid __TEXT,__const metadata")
        sections.append((int(address, 16), int(size, 16)))
    if len(sections) != 1 or sections[0][1] == 0:
        raise VerificationError(f"{archive_member} must have one non-empty __TEXT,__const section")
    return sections[0]


def _otool_bytes(output: str, start_address: int, expected_size: int, archive_member: str) -> bytes:
    lines = output.splitlines()
    if lines[:2] != [archive_member + ":", "Contents of (__TEXT,__const) section"]:
        raise VerificationError(f"wrong __TEXT,__const dump for {archive_member}")
    data = bytearray()
    for line in lines[2:]:
        fields = line.split()
        if len(fields) < 2 or not re.fullmatch(r"[0-9a-fA-F]{16}", fields[0]):
            raise VerificationError(f"invalid __TEXT,__const row for {archive_member}")
        address, *words = fields
        if int(address, 16) != start_address + len(data):
            raise VerificationError(f"non-contiguous __TEXT,__const in {archive_member}")
        # Each row contains up to four little-endian words. Apple prints
        # a trailing partial word as individual bytes on the last row.
        remaining = min(16, expected_size - len(data))
        widths = [8] * (remaining // 4) + [2] * (remaining % 4)
        if [len(word) for word in words] != widths:
            raise VerificationError(f"invalid __TEXT,__const row length for {archive_member}")
        for word in words:
            if not re.fullmatch(r"[0-9a-fA-F]+", word):
                raise VerificationError(f"invalid __TEXT,__const bytes for {archive_member}")
            data.extend(bytes.fromhex(word)[::-1])
    if len(data) != expected_size:
        raise VerificationError(
            f"__TEXT,__const size mismatch for {archive_member}: {len(data)} != {expected_size}"
        )
    return bytes(data)


def _check_symbol(archive: Path, fd: int, symbol_name: str, symbol: Symbol, expected: bytes) -> None:
    if symbol.segment != "__TEXT" or symbol.section != "__const":
        raise VerificationError(f"{symbol_name} does not point to __TEXT,__const")
    member = f"{archive}({symbol.member})"
    load_commands = _run(("/usr/bin/otool", "-arch", "arm64", "-hvl", member), fd)
    section_address, section_size = _const_section(load_commands, member)
    offset = symbol.address - section_address
    if offset < 0 or offset >= section_size:
        raise VerificationError(f"{symbol_name} points outside __TEXT,__const in {member}")
    section = _otool_bytes(
        _run(("/usr/bin/otool", "-arch", "arm64", "-s", "__TEXT", "__const", member), fd),
        section_address,
        section_size,
        member,
    )
    end = section.find(b"\0", offset)
    if end < 0 or section[offset:end] != expected:
        raise VerificationError(f"{symbol_name} does not contain the expected clean stamp in {member}")


def _identity(info):
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns


def verify_archive(archive: Path, source_sha: str, dawn_sha: str, *,
                   expected_sha256: Optional[str] = None) -> Verification:
    """Read once. All tools inspect the same private copy of the verified bytes."""
    archive = Path(archive)
    source_sha = _sha(source_sha, "Pulp source SHA")
    dawn_sha = _sha(dawn_sha, "Dawn SHA")
    limit = 256 * 1024 * 1024
    try:
        with os.fdopen(os.open(archive, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), "rb") as fd:
            info = os.fstat(fd.fileno())
            if not stat.S_ISREG(info.st_mode) or info.st_size > limit:
                raise VerificationError(f"expected a regular GPU audio archive within size limit: {archive}")
            raw = fd.read(info.st_size + 1)
            if len(raw) != info.st_size or _identity(os.fstat(fd.fileno())) != _identity(info):
                raise VerificationError(f"archive changed during read: {archive}")
            if expected_sha256 is not None and hashlib.sha256(raw).hexdigest() != expected_sha256:
                raise VerificationError(f"GPU audio library differs from verified SDK archive: {archive}")
            # The tools must never resolve a name under the temporary root.
            # Keep the unlinked file alive until the last tool exits.
            with tempfile.TemporaryFile(buffering=0) as snapshot:
                number = snapshot.fileno()
                if os.fstat(number).st_nlink or snapshot.write(raw) != len(raw):
                    raise VerificationError("failed to create private archive snapshot")
                before = _identity(os.fstat(number))
                symbols = _inspect(number, raw, source_sha, dawn_sha)
                snapshot.seek(0)
                if before != _identity(os.fstat(number)) or snapshot.read(len(raw) + 1) != raw:
                    raise VerificationError("private archive changed during inspection")
            if _identity(archive.lstat()) != _identity(info):
                raise VerificationError(f"archive changed during inspection: {archive}")
    except OSError as exc:
        raise VerificationError(f"cannot inspect regular archive: {archive}") from exc
    return Verification(archive, symbols[SOURCE_SYMBOL].member, symbols[DAWN_SYMBOL].member,
                        source_sha, dawn_sha)


def _inspect(fd: int, raw: bytes, source_sha: str, dawn_sha: str) -> Dict[str, Symbol]:
    archive = Path(f"/dev/fd/{fd}")
    if not raw.startswith(b"!<arch>\n"):
        raise VerificationError(f"expected ar archive: {archive}")
    for marker in (b"pulp source stamp:", b"pulp dawn revision:"):
        if raw.count(marker) != 1:
            raise VerificationError(f"missing or ambiguous {marker.decode()} in {archive}")
    symbols = _parse_nm(
        _run(("/usr/bin/nm", "-arch", "arm64", "-gU", "-m", "-A", str(archive)), fd), archive
    )
    missing = [name for name in (SOURCE_SYMBOL, DAWN_SYMBOL) if name not in symbols]
    if missing:
        raise VerificationError(f"missing required symbol(s) in {archive}: {', '.join(missing)}")
    # Apple otool selects an archive member by name. A second object with
    # the same name need not export a stamp and would be invisible to nm -gU.
    members = _run(("/usr/bin/ar", "-t", str(archive)), fd).splitlines()
    for symbol in symbols.values():
        if members.count(symbol.member) != 1:
            raise VerificationError(f"missing or ambiguous archive member: {symbol.member}")
    _check_symbol(
        archive, fd,
        SOURCE_SYMBOL,
        symbols[SOURCE_SYMBOL],
        f"pulp source stamp: revision={source_sha} state=clean;".encode("ascii"),
    )
    _check_symbol(
        archive, fd,
        DAWN_SYMBOL,
        symbols[DAWN_SYMBOL],
        f"pulp dawn revision: {dawn_sha};".encode("ascii"),
    )
    return symbols


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("archive", type=Path, help="macOS arm64 libpulp-gpu-audio.a")
    parser.add_argument("--source-sha", required=True, help="expected Pulp source Git SHA")
    parser.add_argument("--dawn-sha", required=True, help="expected Dawn Git SHA")
    args = parser.parse_args(argv)
    try:
        result = verify_archive(args.archive, args.source_sha, args.dawn_sha)
    except VerificationError as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print(
        f"PASS: {result.archive} contains unique arm64 source and Dawn stamps "
        f"in {result.source_member} and {result.dawn_member}"
    )
    return 0


if __name__ == "__main__":
    sys.dont_write_bytecode = True
    raise SystemExit(main())
