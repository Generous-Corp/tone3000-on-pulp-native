"""Whether evidence bytes are a whole screenshot or a recording with audio in it.

Only layouts that can be checked completely are accepted: a plain PNG, which a
macOS screen capture writes, and a PCM or float WAV, which every host can bounce.
These checks do not judge what the picture or the sound shows.
"""
from __future__ import annotations

import struct
import zlib

# Color type: channels and the bit depths the format allows. Palettes are not accepted.
PNG_COLORS = {0: (1, {1, 2, 4, 8, 16}), 2: (3, {8, 16}), 4: (2, {8, 16}), 6: (4, {8, 16})}


def is_image(data):
    """A PNG whose chunks, checksums and every scan line are intact."""
    if not data.startswith(b"\x89PNG\r\n\x1a\n"):
        return False
    at, kinds, header, pixels = 8, [], None, b""
    while at + 12 <= len(data) and kinds[-1:] != [b"IEND"]:
        length, kind = struct.unpack_from(">I4s", data, at)
        end = at + 8 + length
        if end + 4 > len(data) or struct.unpack_from(">I", data, end)[0] != zlib.crc32(data[at + 4:end]):
            return False
        if kind == b"IHDR" and length == 13 and not kinds:
            header = struct.unpack(">IIBBBBB", data[at + 8:end])
        elif kind == b"IDAT" and (b"IDAT" not in kinds or kinds[-1] == b"IDAT"):
            pixels += data[at + 8:end]
        elif not (kind == b"IEND" and not length) and not kind[:1].islower():
            return False  # a second or misplaced critical chunk
        kinds.append(kind)
        at = end + 4
    if at != len(data) or kinds[-1:] != [b"IEND"] or header is None:
        return False
    width, height, depth, color, compression, filtering, interlace = header
    channels, depths = PNG_COLORS.get(color, (0, ()))
    if not (width and height) or depth not in depths or compression or filtering or interlace:
        return False
    line = 1 + (width * channels * depth + 7) // 8
    stream = zlib.decompressobj()
    try:
        rows = stream.decompress(pixels, line * height + 1)
    except zlib.error:
        return False
    # Each line starts with one of the five filters the format defines.
    return (stream.eof and not stream.unused_data and len(rows) == line * height
            and max(rows[::line]) <= 4)


# The fixed tail of the PCM and float subtype identifiers in an extensible WAV.
SUBTYPE = bytes.fromhex("000010008000 00aa00389b71".replace(" ", ""))


def lacks_padding(data):
    """Whether a WAV is whole but for the padding byte after its odd-sized last chunk."""
    if len(data) % 2 == 0 or len(data) < 12 or struct.unpack_from("<I", data, 4)[0] != len(data) - 8:
        return False
    return is_recording(data[:4] + struct.pack("<I", len(data) - 7) + data[8:] + b"\0")


def is_recording(data):
    """A PCM or float WAV whose chunks fill the file and whose audio is whole frames."""
    if len(data) < 12 or data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        return False
    end = 8 + struct.unpack_from("<I", data, 4)[0]
    if end != len(data):
        return False
    at, found = 12, {}
    while at + 8 <= end:
        kind, length = struct.unpack_from("<4sI", data, at)
        # Metadata chunks such as LIST may repeat. The format and the audio may not.
        if at + 8 + length > end or (kind in found and kind in (b"fmt ", b"data")):
            return False
        found[kind] = data[at + 8:at + 8 + length]
        at += 8 + length + length % 2
    layout = found.get(b"fmt ", b"")
    # An odd-sized chunk is followed by its padding byte, the last one included.
    if at != end or len(layout) < 16:
        return False
    tag, channels, rate, per_second, align, bits = struct.unpack_from("<HHIIHH", layout)
    # The format chunk has three accepted forms: plain, plain with an empty extension,
    # and extensible, which names the coding in its subtype. Refuse every other one.
    if tag in (1, 3):
        if layout[16:] not in (b"", b"\0\0"):
            return False
    elif tag == 0xFFFE and len(layout) == 40 and layout[16:18] == b"\x16\0" and layout[28:] == SUBTYPE:
        tag = struct.unpack_from("<I", layout, 24)[0]
    else:
        return False
    if bits not in {1: (8, 16, 24, 32), 3: (32, 64)}.get(tag, ()) or not (channels and rate):
        return False
    sound = len(found.get(b"data", b""))
    return align == channels * bits // 8 and per_second == rate * align and sound > 0 and not sound % align
