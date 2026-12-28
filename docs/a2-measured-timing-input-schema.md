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

If either worker trial misses a deadline, retain that key with only
`sample_rate`, `block_frames` and `worker_unavailable_sha256`. The last field
is the nonzero lowercase SHA-256 of the independently reviewed worker
manifest, common to every such entry on the target. The original manifest
must retain all 36 attempted trials, complete lanes and intact raw evidence.
Only a measured deadline miss can use this form. An unrun, blocked or
malformed trial invalidates the submission. Omit both lane objects on the
excluded key. Both instance counts stay on CPU for this tier and shape.
The independently pinned manifest covers these exclusions. The linked v3
section stores the 32-byte worker digest on excluded keys and zeroes on
measured keys. At least one pair must survive all exclusions per record.

The staged bytes must be the producer's non-synthetic calibration JSON. The
generator checks the canonical filename and tier, authenticated GPU identity,
and all 12 required cells. A passing cell needs at least 10,000 paced
callbacks and 112,500 paced quanta per instance. Every histogram must have
strictly rising bins and reproduce its exact summary. A failed run can end
early, even before the first successful delivery. Keep the original counters
and bytes. A missing, duplicate or contradictory cell invalidates the record.

Both instance counts require a passing one-stream 128-frame baseline at
that rate and a passing four-stream observation at that exact buffer size.
A failed baseline excludes its whole rate. A failed four-stream observation
excludes only that rate and buffer size. Full on MacBookPro18,4 build 26C62
also excludes 48 kHz at 64 frames because an earlier undisturbed run missed
its deadline there. A newer record cannot erase that result. Each record
needs at least one remaining usable pair. Both `lite` and `full` records
are required for each target. The GPU registry ID may change after restart. Both tiers must still
match on GPU name, vendor, device and authenticated native device ID. Pulp
limits a record to 1 MiB, text fields to 256 UTF-8 bytes and each histogram
count to a positive unsigned 32-bit integer. Manifest entries, pins, and staged bytes must form one exact bijection.

Output records, cells, and timings are sorted by canonical filename and numeric
shape before emission. The returned bytes are the complete
`A2MeasuredTimingApprovals.hpp` translation unit fragment and contain no
filesystem-dependent data.
