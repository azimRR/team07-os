# SOC3010 Section 003 | Team 07 job runner

The team confirmed the component ownership and team leader on December 18, 2026. Abduazim manages the repository. Abdulqodir is the team leader.

| Role | Team member |
|---|---|
| Team lead (also a component owner) | Abdulqodir |
| Protocol and client | Abduazim |
| Scheduler and policy | Abdulqodir |
| Worker and limits | Komronbek |
| Durability and recovery | Muhammadali |
| Operations and report | Solihbek |
| Testing and load | Javohir |

## Build and try one job

Requires Ubuntu 22.04 or 24.04 and `build-essential`. Work in a private disposable Ubuntu VM, under a normal non-root user. Never use a public server or forward port 5000 to the Internet. Only run commands from trusted teammates. This is a course prototype, not a shell sandbox.

From the root, run `make`. Use separate terminals in this folder:

```sh
./server 5000
```

```sh
./worker 127.0.0.1 5000 1
```

```sh
id=$(./client 127.0.0.1 5000 submit 'echo hello' 10)
printf '%s\n' "$id"
./client 127.0.0.1 5000 status "$id"
./client 127.0.0.1 5000 fetch "$id"
```

If `status` still says QUEUED or RUNNING, check it again before fetching. `Ctrl+C` or `kill -TERM <PID>` stops a process normally. The server creates `jobs.log` and `out/` under its working directory. The worker captures stdout and stderr together using a temporary local file. To restart after a server crash, keep the same working directory; do not erase the journal or outputs. Stop and restart the worker manually.

## Test the real binaries

```sh
sh tests/selfcheck.sh
```

The script builds, runs all 13 local reproductions from the briefs and prints the evidence-directory path. On December 18, the final source passed all 13 rows on both Ubuntu 22.04 and 24.04 with a warning-free build. The recorded results and priority-aging trace are in `evidence/`. It uses port 5000, a temporary journal, one worker and short test jobs; run it in a disposable test VM with no other instance running. It needs the standard Linux process tools and `nc` for the silent client row. It is not the professor's grading script. Submissions from the old v2 practice ZIP are not part of this build, test, or submission.

## How to find each component

- **Protocol and client:** `src/net.c` buffers line fragments. `src/client.c` maps the CLI onto one request/response and copies fetch output by length. A partial request never reaches `client_request` until the newline arrives.
- **Scheduler and policy:** `effective`, `pick` and `serve_worker` in `src/server.c`. Each worker registers K; only assignments sent to that worker count against its slots. Every 5 seconds a waiting job gains one priority point, capped at 9. Older IDs break ties.
- **Worker and limits:** `start_job`, `stop_job` and `poll_job` in `src/worker.c`. Fork, set a process group, exec `/bin/sh -c`, save both output streams, then kill/reap and report the wait status or the reason the worker killed the job.
- **Durability and recovery:** `record`, `state_change`, `save_output` and `replay` in `src/server.c`. Append succeeds before apply or reply. Preserve `src/journal.h` unchanged. Replayed RUNNING jobs return to QUEUED, so jobs may execute twice after a crash.
- **Operations and report:** `Makefile`, this file, `report.pdf`, and the evidence used in the report. `make clean` removes only the three binaries. Runtime files stay out of the repo and ZIP.
- **Testing and load:** `tests/selfcheck.sh`, especially the separate client PIDs in row 7, before/after descriptors in row 11, and pre-/post-crash states in row 13.

## Fair rehearsal (separate from local evidence)

Use two laptops on an isolated private network, or two Ubuntu VMs on an isolated host-only network. Use dedicated non-root accounts; shut down the runner afterward. Set the same fresh, temporary `OS_JOB_TOKEN` in the server, worker and client shells before starting. It must be 16–96 ASCII letters, digits or underscores. Don't put it in the repo, chat, scripts, screenshots or logs. The token travels over unencrypted TCP; the isolated network is required. Without a token only loopback peers may submit or register.

Show `ip a` on both machines and `git log -1` from the actual uploaded commit. Start the server on the first machine and the worker on the second using `./worker <server-ip> 5000 1`. Run the smoke test, then show a mid-job server crash, restart the server from the same directory, stop/restart the old worker as needed, and show the original job ID completes. The fair demo is 1–2 minutes within the 10-minute slot; the examiner uses the remaining time for questions, not six scheduled speeches. Everyone joins under their own name with camera on. The reference build passed local checks on Ubuntu 22.04 and 24.04. A separate four-container Ubuntu network simulation passed on December 18. The team still needs to rehearse on two laptops or two virtual machines before the fair.

On both machines, check out the uploaded Git commit and run `make`. In every shell that runs a program, enter the shared temporary token into the environment (Ubuntu Bash):

```sh
read -rs OS_JOB_TOKEN; export OS_JOB_TOKEN
```

On machine A, run `ip a` and `./server 5000`. On machine B, run `ip a` and `./worker <machine-A-IP> 5000 1` (replace the address). In a second terminal on machine A, export the same token and run:

```sh
id=$(./client 127.0.0.1 5000 submit 'echo hello; hostname' 10)
./client 127.0.0.1 5000 status "$id"
./client 127.0.0.1 5000 fetch "$id"
id=$(./client 127.0.0.1 5000 submit 'sleep 8; echo recovered' 20)
./client 127.0.0.1 5000 status "$id"
```

After the second job shows RUNNING, kill the server with `kill -9 <server-PID>`, then stop the old worker with `kill -TERM <worker-PID>` if it is still present. Restart the server in the same directory and start the worker again from machine B. Check the original `$id` until it shows DONE 0 and fetch its `recovered` output. Stop both programs after rehearsal.

## Implementation limits and disclosure

An authenticated client can run arbitrary shell commands as the worker's user. No TLS, job isolation, multi-tenant access control or automatic worker reconnect. Use foreground, benign course jobs. Each command is limited to 1,900 bytes, output files to 256 KiB, K to 64, and live TCP connections to 128. Output exceeding the worker's file limit may terminate the job; fetch returns only the bytes actually captured. Disconnected workers' running jobs are requeued, so use jobs safe to run again.

AI assistance: Instinct drafted the C reference implementation, self-checks and report material and ran the initial local checks. Claude Code independently tested the provided build on Ubuntu 22.04 and 24.04 and in a simulated four-machine network on December 18. Codex checked the supplied journal header and course briefs, ran final checks on Ubuntu 22.04 and 24.04, recorded a priority-aging trace, finalized the confirmed owner table and prepared the repository and submission package. The group confirmed the roles. Each member is responsible for reviewing, running, explaining and modifying their assigned component at the fair.

To rebuild the report PDF, run `python3 report-source.py` with ReportLab installed from the repository root. That is optional document tooling, not a project build dependency.
