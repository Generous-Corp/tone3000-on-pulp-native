#!/usr/bin/env python3
"""Write the stereo input for the desktop engine comparison."""

import struct
import sys
import wave


with wave.open(sys.argv[1], "wb") as output:
    output.setparams((2, 2, 48000, 0, "NONE", ""))
    for frame in range(4096):
        left = (frame % 257 - 128) * 18
        right = (frame % 113 - 56) * 46
        output.writeframesraw(struct.pack("<hh", left, right) if frame < 2048 else bytes(4))
