# Archived Team 07 source files

These files preserve the original handoff and its archive metadata. The Git commits on this branch record when the files were imported. The original ZIP does not contain a Git repository or earlier commit history.

## December 17, 2026 handoff snapshot

- Original archive: `Team07-OS-Abduazim-handoff-review-75637add.zip`.
- SHA-256: `cd76a11df49ffd96d97e3515ebfa29bb386ca3f71d3b666f85dabf9e2cd0f176`.
- ZIP member timestamps: 2026-12-17 13:49:32 to 2026-12-17 14:29:48. ZIP timestamps do not identify a time zone.
- The archive was received on this Mac on December 18, 2026 at 15:18 local time.
- The extracted folder contains the original review draft and proposed roles, preserved for provenance. The graded version is commit `3e9fe945a19acc01e9f4b45f136840b63cc0e61e` on `main`.

| File in original archive | Recorded modified time |
| --- | --- |
| `team07-os/Makefile` | 2026-12-17 13:49:32 |
| `team07-os/evidence/team07-startup-before.log` | 2026-12-17 13:55:36 |
| `team07-os/evidence/team07-startup-after.log` | 2026-12-17 13:55:36 |
| `team07-os/evidence/build.log` | 2026-12-17 13:57:46 |
| `team07-os/evidence/ls-diagnostic.log` | 2026-12-17 13:57:30 |
| `team07-os/evidence/team07-policy-trace.log` | 2026-12-17 13:55:36 |
| `team07-os/evidence/team07-recovery-excerpt.log` | 2026-12-17 13:57:30 |
| `team07-os/evidence/results.log` | 2026-12-17 13:57:30 |
| `team07-os/evidence/children.log` | 2026-12-17 13:57:30 |
| `team07-os/README.md` | 2026-12-17 14:29:48 |
| `team07-os/src/server.c` | 2026-12-17 13:50:52 |
| `team07-os/src/net.c` | 2026-12-17 13:49:58 |
| `team07-os/src/net.h` | 2026-12-17 13:49:36 |
| `team07-os/src/worker.c` | 2026-12-17 13:55:22 |
| `team07-os/src/journal.h` | 2026-12-17 13:49:32 |
| `team07-os/src/client.c` | 2026-12-17 13:52:36 |
| `team07-os/report.pdf` | 2026-12-17 14:29:48 |
| `team07-os/report-source.py` | 2026-12-17 14:29:48 |
| `team07-os/.gitignore` | 2026-12-17 13:57:02 |
| `team07-os/tests/selfcheck.sh` | 2026-12-17 13:57:02 |

## Standalone worker and test files received December 18, 2026

These separately supplied files were downloaded on December 18, 2026. Their original authoring dates are unavailable. The standalone worker uses HELLO/CANCEL/REPORT messages, which are different from the integrated worker protocol (W/STOP/RESULT). The files are archived exactly as received and were not substituted into the submitted implementation.

| Original file | Local file modified time (UTC+5) | SHA-256 |
| --- | --- | --- |
| `worker.c` | 2026-12-18 15:18:56 +0500 | `7c2e2141aa40f04022f9407540f1b2866b7d72e0d038366dd8b867a225b29651` |
| `worker_test.sh` | 2026-12-18 15:18:55 +0500 | `f1c807d837c210aca6600387852544ad94cca536eaa12cdd4217680c5344b412` |
| `mock_server.py` | 2026-12-18 15:18:55 +0500 | `6a68eaaba1fe58534d0686f2166e96ba4946c6c9e7210be10bc63897184a4a85` |
| `rows_4_5_12.sh` | 2026-12-18 15:18:55 +0500 | `3545fc3f29c3d88cdfbb9b701119d547fc9eed3d786780a123ec07dfb285aae1` |
