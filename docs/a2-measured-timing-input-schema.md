# A2 measured timing generator input

`tools/release/a2_measured_timing.py` accepts a separately approved UTF-8 JSON
manifest and the exact staged record bytes. `measured_header` also receives the
release `sdk_version`, `provider_build`, a `pins` mapping from canonical record
filename to lowercase SHA-256, and a `records` mapping from the same filename
to its bytes.

The manifest has exactly these members.

```json
{
  "sdk_version": "1.320.0",
  "provider_build": "provider-build.7",
  "records": [
    {
      "filename": "Mac123,4-25A100a-lite.json",
      "sha256": "<64 lowercase hex characters>",
      "timings": [
        {
          "sample_rate": 44100,
          "block_frames": 32,
          "single": {
            "submission_allowance_ns": 1200,
            "shortest_outer_gap_ns": 50000
          },
          "four": {
            "submission_allowance_ns": 1200,
            "shortest_outer_gap_ns": 40000
          }
        }
      ]
    }
  ]
}
```

Each record has exactly nine timing objects covering 44100, 48000, and 96000
Hz at 32, 64, and 128 frames. `single` and `four` contain only the two
positive integer fields shown above. The submission allowance must be the same
for every lane, shape, and tier sharing one canonical `(hardware model, macOS
build)` filename target. Each supplied outer gap remains a per-lane measured
value. Keep an observation longer than one host period intact. The selector
bounds the usable value by the nominal interval and both lane counts.

The staged bytes must be the producer's non-synthetic calibration JSON. The
generator checks the canonical filename and tier, authenticated GPU identity,
and all 12 required cells. Every cell must pass, contain at least 10,000 paced
callbacks and 112,500 paced quanta per instance, and have a rising delivery
histogram whose `quanta`, `worst_us`, `p95_us`, and `p99_us` summaries recompute
exactly from the bytes. Both `lite` and `full` records are required for each
target. The GPU registry ID may change after restart. Both tiers must still
match on GPU name, vendor, device and authenticated native device ID. Pulp
limits a record to 1 MiB, text fields to 256 UTF-8 bytes and each histogram
count to a positive unsigned 32-bit integer. Manifest entries, pins, and staged bytes must form one exact bijection.

Output records, cells, and timings are sorted by canonical filename and numeric
shape before emission. The returned bytes are the complete
`A2MeasuredTimingApprovals.hpp` translation unit fragment and contain no
filesystem-dependent data.
