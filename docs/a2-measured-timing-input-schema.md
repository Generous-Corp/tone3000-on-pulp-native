# A2 measured timing generator input

`tools/release/a2_measured_timing.py` accepts a separately approved UTF-8 JSON
manifest and the exact staged record bytes. `measured_header` also receives the
release `sdk_version`, `provider_build`, a `pins` mapping from canonical record
filename to lowercase SHA-256, and a `records` mapping from the same filename
to its bytes.

The manifest has exactly these members.

```json
{
  "sdk_version": "1.321.0",
  "lead_blocks": 5,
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

Copy the integer `lead_blocks` from the reviewed worker measurements. The
generator rejects a missing or different lead, and the compiled table checks
it against the runtime. Preserve the original calibration records unchanged.
A matching lead alone cannot establish source or measurement identity.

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
Before supplying the timing input, the evidence producer and independent
reviewer must hash the retained worker manifest, verify the 36 raw trials,
match each exclusion to the missed deadline, and retain a separate review
receipt naming the reviewer, the reviewed worker manifest SHA-256, and
the exact timing input SHA-256. Reject a missing review or a mismatched
pin before using that input. The
header generator and staging tool receive only the timing input and
calibration data. They check digest syntax and consistency only. The linked
v3 section stores the 32-byte worker digest on excluded keys and zeroes on
measured keys. A matching table checksum cannot attest to that upstream
review or authorize release.

The staged bytes must be the producer's non-synthetic calibration JSON. The
generator checks the canonical filename and tier, authenticated GPU identity,
and all 12 required cells. A passing cell needs at least 10,000 paced
callbacks and 112,500 paced quanta per instance. Every histogram must have
strictly rising bins and reproduce its exact summary. A failed run can end
early, even before the first successful delivery. Keep the original counters
and bytes. A missing, duplicate or contradictory cell invalidates the record.

Passing delivery totals must divide evenly across the streams. The paced
callback count includes a callback once if it submitted at least one
measured quantum. At 44.1 kHz and 128 frames, 112,500 measured quanta per
stream require 103,359 such callbacks after the 375-quantum warmup. The
other eight settings each require 112,500.

Both instance counts require a passing one-stream 128-frame baseline at
that rate and a passing four-stream observation at that exact buffer size.
A failed baseline excludes its whole rate. A failed four-stream observation
normally excludes just that rate and buffer size. Each approved record
needs at least one unexcluded pair that passes both dependencies and has
an integer strictly inside the selector's [timing window](../native/tools/A2TimingApprovalSchema.md#selection-and-eligibility).
If none survives, generation fails. A tight window alone is not evidence
of a worker deadline miss.

MacBookPro18,4 running macOS build 26C62 uses CPU for both A2 tiers.
Full missed deadlines at different settings on two quiet runs. Lite lost
GPU delivery in 16 of 18 settings with a three-block lead, 8 of 18 with
a five-block lead and 9 of 18 with a five-block lead and a realtime worker.
The CPU backup kept the Lite output within tolerance in all three runs.

Validate the original records and timing inputs even if all nine keys are
worker exclusions. Omit both rows for this target from generated approvals
and the linked table. A new digest cannot qualify the same hardware and
OS build. Generation fails when no other target remains. Both `lite` and `full` input records are required for
each target. The GPU registry ID may change after restart. Both tiers must still
match on GPU name, vendor, device and authenticated native device ID. Pulp
limits a record to 1 MiB, text fields to 256 UTF-8 bytes and each histogram
count to a positive unsigned 32-bit integer. Manifest entries, pins, and staged bytes must form one exact bijection.

v0.0.4 runs A2 on the CPU and has no timing table. For an installer release with
A2 on the GPU, Lite and Full must qualify on the same
hardware model and macOS build. Each tier needs all 12 passing calibration
cells and all nine timing shapes with usable single and four-stream
measurements. A worker exclusion disqualifies the affected tier for that
pair. Evidence for other machines stays in the input inventory and cannot
complete the pair. The installer receipt identifies the qualifying pair.

Output records, cells, and timings are sorted by canonical filename and numeric
shape before emission. The returned bytes are the complete
`A2MeasuredTimingApprovals.hpp` translation unit fragment and contain no
filesystem-dependent data.
