# A2 measured timing approvals

Both CPU-default eligibility and GPU preparation require the same approved
calibration bytes and measured worker handoff data. The host checks the exact
resource ID against the calibration approval list before loading it. It checks
the ID and SHA-256 of the loaded bytes before calling the Pulp parser. A parser
refusal retains its Pulp reason.

## Generated table

Enable `T3K_HAS_A2_CALIBRATION_APPROVALS` for the calibration digest list and
`T3K_HAS_A2_MEASURED_TIMING_APPROVALS` for the separate timing table. The latter
include, `A2MeasuredTimingApprovals.hpp`, includes `A2TimingSelection.hpp` and
defines the following symbol with one entry per approved record.

```cpp
namespace t3k::a2 {
inline constexpr auto a2MeasuredTimingApprovals =
    std::to_array<MeasuredTimingApproval>({ /* approved entries */ });
} // namespace t3k::a2
```

Each entry uses this aggregate layout in declaration order.

```cpp
struct MeasuredTimingApproval {
  std::string_view recordId;
  std::string_view sha256;
  std::string_view tierId;
  std::array<MeasuredTimingCell, 12> cells;
  std::array<MeasuredTimingPair, 9> timings;
};
```

Use the exact calibration resource filename and the same lowercase SHA-256 as
the calibration approval. Use `"lite"` or `"full"` for `tierId`, matching the
selected model kind. All downloads and child indices of that kind share the
same calibration for this target. The model manifest retains its own identity.

## Calibration cells

Copy these fields from the approved Pulp record. The generator must derive
them from the bytes identified by `sha256`. The product uses Pulp's opaque
parsed calibration for provider admission.

```cpp
struct MeasuredTimingCell {
  std::uint32_t sample_rate;       // host_sample_rate
  std::uint32_t block_frames;      // host_block_size
  std::uint32_t instances;
  std::uint64_t worst_delivery_us; // summary.worst_us
  std::uint64_t paced_callbacks;
  std::uint64_t paced_quanta;      // summary.quanta across all instances
  bool passed;
};
```

| Instances | Sample rates in Hz | Block sizes in frames | Cells |
| --- | --- | --- | --- |
| 4 | 44100, 48000, 96000 | 32, 64, 128 | 9 |
| 1 | 44100, 48000, 96000 | 128 | 3 |

Each key occurs exactly once in any order. A passing cell has positive worst
delivery time and covers at least 10,000 paced callbacks and 112,500 paced
quanta per instance. Preserve failed observations in full, including short
runs and zero successful deliveries. For either instance count, a failed
128-frame single-stream baseline disables that whole rate. A four-stream
failure normally disables its exact rate and block size. Both A2 tiers use CPU on MacBookPro18,4 build
26C62. Full missed deadlines in two quiet runs. Lite missed deadlines
under all three delivery configurations. Preserve both records in the
input manifest. Omit both approvals from each output table. A manifest
with only this target cannot produce a timing table.

Reject incomplete or contradictory tables before inspecting eligibility. The optional `--all-single` observations at 32 and
64 frames belong only to the producer report. Never add them to the table or
synthesize a zero-frame row.

## Worker handoff pairs

Use separate short handoff runs at each of the nine rate and block combinations.
Each key occurs exactly once in any order. A positive pair supplies both
measurements in nanoseconds for both stream counts. A held tier takes
precedence over the table. On MacBookPro18,4 build 26C62, Lite returns
`unstable_lite_tier` and Full returns `unstable_full_tier` even if a caller
supplies an excluded pair.
For emitted tiers, if either trial has a
reviewed worker deadline miss, the pair instead carries the nonzero digest
of the worker manifest and empty lanes. After validating both tables, the
selector returns `worker_deadline_missed` at both instance counts for this
tier and shape, even if its four-stream cell or single-stream baseline also
failed. On other shapes, failed dependencies still give `failed_cell`.
Every exclusion on the target must refer to the same manifest. The digest
is part of the linked v3 section and the compile-time table checksum.
The calibration sample minimums apply only to `cells`. Leave the approval
out if any required observation is absent.

```cpp
struct MeasuredLaneTiming {
  std::uint64_t submission_allowance_ns;
  std::uint64_t shortest_outer_gap_ns;
};

struct MeasuredTimingPair {
  std::uint32_t sample_rate;
  std::uint32_t block_frames;
  MeasuredLaneTiming single; // one stream
  MeasuredLaneTiming four;   // four simultaneous streams
  std::array<std::uint8_t, 32> workerUnavailableSha256{};
};
```

## Selection and eligibility

The generator requires at least one pair per emitted record with both
calibration dependencies passing, no worker exclusion and a nonempty
window. Step 4 applies the selected gap at runtime. The generator preserves
the measured values for other pairs.

1. Take the slower delivery of the single-stream calibration at this rate and
   the four-stream calibration at this exact rate and block size. At the
   requested shape take the larger worker allowance and the smaller outer
   gap across the two handoff runs.
2. Reserve 20% on GPU delivery. The required time in nanoseconds is
   `worst_delivery_us * 1200 + submission_allowance_ns`. At a lead of five
   128-frame model quanta, the number of outer callbacks until due is
   `floor(5 * 128 * sample_rate / (48000 * block_frames))`.
3. Choose the integer midpoint strictly above the required time divided by
   that count (rounded up) and strictly below the lesser of the measured
   outer gap and the floored host period. Refuse an empty window.
4. Apply that midpoint as `steady_callback_gap_ns` to every outer callback.
   The submitting callback bound `min_callback_gap_ns` is the midpoint times
   `max(1, floor(128 * sample_rate / (48000 * block_frames)))`. For example,
   at 44100 Hz and 32 frames the submitting bound is three steady gaps.
   The SDK setup must retain both bounds. The worker uses four-instance
   capacity even for a single active stream.

A missing calibration approval or resource gives `no_record`. A damaged resource
or digest mismatch gives `unreadable_record`. A missing timing entry gives
`no_timing_approval`, while a different digest or tier for the same record gives
`timing_approval_mismatch`. Incomplete evidence, conflicting entries, unsupported
profiles, an empty window or an unwritable steady gap also keep the stage on CPU
without offering opt-in. Only a GPU request after these checks can acquire a
lease and ask the provider for admission.
