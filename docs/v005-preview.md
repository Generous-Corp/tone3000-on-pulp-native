# TONE3000 0.0.5 preview GPU audio

TONE3000 starts on the CPU. The main-screen GPU toggle explicitly requests GPU
audio. A1 WaveNet needs no A2 calibration. A2 uses only original calibration
records measured with Pulp SDK 1.333.0 on the named Mac and macOS build; the SDK
decides whether the current sample rate, buffer size, tier and delay can run.
When it refuses, the CPU plays and the status line gives the reason. A toggle
change while audio is playing is pending until the host stops and prepares
again. The running stage and its reported latency stay paired until then;
turning the toggle off selects the CPU at that preparation. A1 uses the CPU on
MacBookPro18,4 with macOS build 26C62 because of a measured audio-gap risk,
and the status line names that reason.
Restoring the same rig with a different saved GPU preference or delay while
audio is prepared also keeps its playing stage and delay until the next host
prepare. A metadata-only recall, repeated recall, or cancelled request keeps
the playing DSP history. A rejected host or preset restore leaves both the
playing stage and pending choices unchanged. The compact status line shows the
running engine and a pending marker.

Catalog downloads and selections waiting for sign-in are cancelled when the
session changes through a host or preset restore, undo, redo, or some routing changes.
Select the catalog item again after such a change.

After a late GPU block, TONE3000 switches to the CPU. For a short moment while
the CPU path warms up, already-finished GPU audio may still play; the status
shows **GPU + CPU fallback** until the reserve takes over, then **CPU fallback**.
A future Pulp SDK interface will allow a clean cut without this queued tail.

The preview bundles these three real records:

| Mac | macOS build | A2 tiers with a record |
| --- | --- | --- |
| M3 Ultra (Mac15,14) | 26C91 | Lite and Full |
| M5 Max (Mac17,7) | 26C62 | Lite |

Only buffer settings admitted by the SDK on those exact systems can use A2 GPU
audio. M5 Max A2 Full plays on the CPU because it has no bundled Full record.
Other Macs play A2 on the CPU. A macOS update changes the build identity and
turns A2 GPU off until that Mac and build have been measured again.

Settings has an **Experimental GPU** delay group. A1 offers Safer (384 samples)
and Lower (256); A2 Lite and Full offer Safer (768) and Lower (512). Safer is
the default. **Reset to safe** restores both defaults. A request is saved with
the session and applies when the host next prepares audio after a stop.
The playing latency changes with the prepared path. A rejected Lower request
stays selected, plays on the CPU, and suggests Safer; TONE3000 does not change
the choice silently. The status line reports the actual CPU or GPU path, delay
in samples and milliseconds, and missed GPU blocks. The latter counts callbacks
that played without their GPU result; it is not a calibration deadline count.

The preview path reserves 25% of each nominal callback gap for scheduling
jitter. The SDK additionally applies its GPU service reserve and decides each
cell using the bundled record. Preview admission does not create a qualified
calibration or timing approval. The strict qualification path retains its
separate compiled approvals and checks. Strict builds do not show the preview
delay group, save its choices, or change their fixed A1 and A2 leads.
Strict restores reject preview delay tags, including truncated tags.
