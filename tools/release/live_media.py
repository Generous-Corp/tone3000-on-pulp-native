"""Whether evidence bytes are a whole screenshot or a recording with audio in it.

A matching first few bytes is not enough: a truncated or empty file has them too.
These checks walk the container. They do not judge what the picture or the sound shows.
"""
from __future__ import annotations

import struct
import zlib

PNG_CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
JPEG_FRAMES = set(range(0xC0, 0xD0)) - {0xC4, 0xC8, 0xCC}


def _png(data):
    at, header, pixels = 8, None, b""
    while at + 12 <= len(data):
        length, kind = struct.unpack_from(">I4s", data, at)
        body = data[at + 8:at + 8 + length]
        if len(body) != length or at + 12 + length > len(data):
            return False
        if struct.unpack_from(">I", data, at + 8 + length)[0] != zlib.crc32(kind + body):
            return False
        if header is None:
            if kind != b"IHDR" or length != 13:
                return False
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            pixels += body
        at += 12 + length
        if kind == b"IEND":
            break
    else:
        return False
    width, height, depth, color, _, _, interlace = header
    if at != len(data) or not (width and height and pixels) or color not in PNG_CHANNELS or interlace > 1:
        return False
    stream = zlib.decompressobj()
    try:
        rows = stream.decompress(pixels, 1 << 30)
    except zlib.error:
        return False
    # Interlaced passes add filter bytes, so only the plain layout has an exact size.
    line = 1 + (width * PNG_CHANNELS[color] * depth + 7) // 8
    if interlace:
        return stream.eof and len(rows) >= height * line
    # Each line starts with one of the five filters the format defines.
    return stream.eof and len(rows) == height * line and max(rows[::line]) <= 4


def _jpeg(data):
    at, sized = 2, False
    while at + 4 <= len(data) and data[at] == 0xFF:
        if data[at + 1] == 0xFF:  # a fill byte before the marker
            at += 1
            continue
        marker, length = data[at + 1], struct.unpack_from(">H", data, at + 2)[0]
        if length < 2 or at + 2 + length > len(data):
            return False
        if marker in JPEG_FRAMES and length >= 8:
            height, width = struct.unpack_from(">HH", data, at + 5)
            sized = bool(height and width)
        at += 2 + length
        if marker == 0xDA:  # entropy-coded data follows and ends at the image's end marker
            return sized and data.endswith(b"\xff\xd9") and len(data) > at + 2
    return False


def is_image(data):
    if data.startswith(b"\x89PNG\r\n\x1a\n"):
        return _png(data)
    return data.startswith(b"\xff\xd8") and _jpeg(data)


def _chunks(data, start, end, layout):
    """The chunks of a RIFF or IFF file by name, or None if one runs past the end."""
    found, at = {}, start
    while at + 8 <= end:
        kind, length = struct.unpack_from(layout, data, at)
        if at + 8 + length > end:
            return None
        found[kind] = data[at + 8:at + 8 + length]
        at += 8 + length + length % 2
    return found


def _wav(data):
    end = 8 + struct.unpack_from("<I", data, 4)[0]
    found = _chunks(data, 12, end, "<4sI") if end <= len(data) else None
    if not found or len(found.get(b"fmt ", b"")) < 16:
        return False
    channels, rate, _, align = struct.unpack_from("<HIIH", found[b"fmt "], 2)
    sound = len(found.get(b"data", b""))
    return bool(channels and rate and align) and sound > 0 and sound % align == 0


def _aiff(data):
    end = 8 + struct.unpack_from(">I", data, 4)[0]
    found = _chunks(data, 12, end, ">4sI") if end <= len(data) else None
    if not found or len(found.get(b"COMM", b"")) < 18:
        return False
    channels, frames, bits = struct.unpack_from(">HIH", found[b"COMM"])
    chunk = found.get(b"SSND", b"")
    # The chunk opens with how far into itself the sound starts.
    sound = len(chunk) - 8 - struct.unpack_from(">I", chunk)[0] if len(chunk) > 8 else 0
    if not (channels and frames and bits) or sound <= 0:
        return False
    # AIFC may compress, so only plain AIFF has a size the header fixes.
    return data[8:12] == b"AIFC" or sound >= frames * channels * ((bits + 7) // 8)


def _caf(data):
    at, found = 8, {}
    while at + 12 <= len(data):
        kind, length = struct.unpack_from(">4sq", data, at)
        at += 12
        if kind == b"data" and length == -1:
            length = len(data) - at
        if length < 0 or at + length > len(data):
            return False
        found[kind] = data[at:at + length]
        at += length
    if len(found.get(b"desc", b"")) != 32:
        return False
    rate, _, _, packet, _, channels, _ = struct.unpack(">d4sIIIII", found[b"desc"])
    # The data chunk starts with a four-byte edit count. A fixed packet size divides the rest.
    sound = len(found.get(b"data", b"")) - 4
    return rate > 0 and channels > 0 and sound > 0 and (not packet or sound % packet == 0)


def is_recording(data):
    if len(data) < 12:
        return False
    if data.startswith(b"RIFF") and data[8:12] == b"WAVE":
        return _wav(data)
    if data.startswith(b"FORM") and data[8:12] in (b"AIFF", b"AIFC"):
        return _aiff(data)
    return data.startswith(b"caff") and _caf(data)
