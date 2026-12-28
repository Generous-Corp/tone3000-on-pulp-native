# A2 GPU ownership on macOS

One process may hold up to four prepared A2 GPU nodes for a macOS account.
Each node needs a lease, including another instance of the same model. AU,
VST3, CLAP, AAX and Standalone share this rule. Two images loaded in one
process can share the four slots. Two processes cannot run two nodes each.
A plugin hosted in a separate process counts as a different owner even when
both processes belong to one DAW.

## Caller contract

Acquire with `A2GpuLease::acquire()` on the control thread before preparing a
GPU node. Retain the move-only result until that node and its workers have
stopped. Release on failed preparation. Never acquire, move, destroy or look
up a lease in the audio callback. Do not retry inside playback.

| Result | Action |
| --- | --- |
| `acquired` | Continue through calibration, model eligibility and provider preparation. |
| `capacity_full` | This process already has four A2 GPU nodes. Use CPU. |
| `other_process` | Another host process owns A2 GPU audio. Use CPU. |
| `unavailable` | Ownership could not be established. Use CPU. |

A refusal leaves existing nodes alone. A later preparation may acquire after
the owner releases its final lease or exits. A lease alone cannot establish
GPU delivery, measured performance or realtime support.

## Lifetime and failure behavior

The account home comes from the real UID. The code verifies its canonical
`Library/Application Support` directory, rejecting sandbox redirection and
writable-by-others directories. The two private files there are
`.pulp-a2-gpu-owner.lock` and `.pulp-a2-gpu-streams.lock`. Each must be a
single-link, empty, account-owned regular file with mode 0600. Leave both
files in place. Nothing is stored in their contents. An exclusive creator sets
owner read/write access on its new file descriptor even under a restrictive
host umask. An invalid existing file is left untouched and causes CPU fallback.

Darwin open-file-description locks work across independent plugin images.
Admission takes byte zero of both files in a fixed order for up to 100 ms
per lock. Filesystem access time is independent of those contention bounds.
Four disjoint byte ranges identify the stream slots. Within each range,
the offset encodes the process birth time in microseconds and the length
encodes its PID. Each lease holds the same range in both files. Occupancy
in either copy counts, so replacing one file cannot clear a live slot.
Both paths and descriptor identities are checked again before publication.
The protocol assumes cooperating hosts with the same canonical local
account storage. Replacing the entire account namespace or both files
while nodes run is outside that contract.

Closing both descriptors releases the slot. They must close atomically on
fork and exec. An inherited C++ object is invalid in a child and cannot
close a recycled descriptor. Missing Darwin lock or inheritance support,
unknown birth time, inaccessible files, a stalled gate or malformed records
all cause CPU refusal. The app deployment target alone does not establish
these OS capabilities.

## Focused verification

Build the `tone3000-test-a2-gpu-lease` target through the governed wrapper.
The test reads the account lookup and runs all file operations in a disposable
home. It loads two independently built plugin test images, races six host
processes, checks normal handoff while both hosts remain alive, kills only its
own fixture child, and exercises descriptor reuse, PID generation, file
replacement, unsafe paths and contention. Run with umasks 000, 002, 022 and
077. A platform reporting only the unsupported-platform refusal provides no
evidence of ownership or GPU support.
