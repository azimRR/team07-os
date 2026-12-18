#!/bin/sh
# Local real-binary reproduction of the two briefs. No mock mode.
set -eu
export LC_ALL=C
unset OS_JOB_TOKEN
ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
LOG=${1:-$(mktemp -d "${TMPDIR:-/tmp}/team07-check.XXXXXX")}
mkdir -p "$LOG"
LOG=$(CDPATH='' cd -- "$LOG" && pwd)
RUN=$(mktemp -d "${TMPDIR:-/tmp}/team07-run.XXXXXX")
server='' worker='' silent='' row=0
cleanup() {
    [ -z "$silent" ] || kill -TERM "$silent" 2>>"$LOG/cleanup.log" || :
    [ -z "$worker" ] || kill -TERM "$worker" 2>>"$LOG/cleanup.log" || :
    [ -z "$server" ] || kill -TERM "$server" 2>>"$LOG/cleanup.log" || :
    wait
    rm -rf -- "$RUN"
}
trap cleanup EXIT
trap 'exit 1' INT TERM
cd "$RUN"
log() { printf '%s\n' "$*" | tee -a "$LOG/results.log"; }
fail() { log "FAIL row $row: $*"; exit 1; }
expect() { [ "$1" = "$2" ] || fail "wanted [$2], got [$1]"; }
start_server() {
    "$ROOT/server" 5000 >>"$LOG/server.log" 2>&1 & server=$!
    expected='server: listening on port 5000'
    count=0
    while [ "$count" -lt 40 ]; do
        kill -0 "$server" 2>>"$LOG/cleanup.log" || fail 'server died (see server.log)'
        # A new server prints a new listening line even when logs are appended.
        [ "$(grep -Fxc "$expected" "$LOG/server.log" || :)" -gt "$1" ] && return
        count=$((count + 1)); sleep .05
    done
    fail 'server did not start'
}
start_worker() {
    "$ROOT/worker" 127.0.0.1 5000 1 >>"$LOG/worker.log" 2>&1 & worker=$!
    expected='worker: connected to 127.0.0.1:5000, K=1'
    count=0
    while [ "$count" -lt 40 ]; do
        kill -0 "$worker" 2>>"$LOG/cleanup.log" || fail 'worker died (see worker.log)'
        [ "$(grep -Fxc "$expected" "$LOG/worker.log" || :)" -gt "$1" ] && return
        count=$((count + 1)); sleep .05
    done
    fail 'worker did not register'
}
c() { timeout -k 1 3 "$ROOT/client" 127.0.0.1 5000 "$@"; }
submit() {
    id=$(c submit "$@") || return 1
    printf '%s\n' "$id" | grep -Eq '^T7-[1-9][0-9]*$' || return 1
    printf '%s\n' "$id"
}
check_state() { actual=$(c status "$1") || fail "status call failed: $1"; expect "$actual" "$1 $2"; }
no_process() { if pgrep -xf "$1" >>"$LOG/processes.log"; then fail "child still exists: $1"; else [ "$?" -eq 1 ] || fail 'pgrep failed'; fi; }
fd_count() {
    snapshot=$(ls -1 "/proc/$1/fd") || return 1
    printf '%s\n' "$snapshot" | wc -l
}
clock_ms() {
    # Linux /proc/uptime gives a monotonic timestamp, rounded to hundredths.
    awk '{printf "%.0f\n",$1*1000}' /proc/uptime
}
wait_done() {
    budget=$1; shift
    while [ "$(clock_ms)" -lt "$budget" ]; do
        all=1
        for job do
            actual=$(c status "$job") || fail "status call failed: $job"
            case "$actual" in "$job DONE 0") :;; "$job RUNNING"|"$job QUEUED") all=0;; *) fail "unexpected state: $actual";; esac
        done
        [ "$all" -ne 1 ] || return 0
        sleep .1
    done
    fail 'deadline exceeded waiting for DONE 0'
}
wait_exit() {
    target=$1; deadline=$(( $(clock_ms) + 2000 ))
    while kill -0 "$target" 2>>"$LOG/cleanup.log"; do
        [ "$(clock_ms)" -lt "$deadline" ] || fail "PID $target exceeded 2 s shutdown"
        sleep .02
    done
    wait "$target" || fail "PID $target had nonzero exit"
}

: >"$LOG/server.log"; : >"$LOG/worker.log"; : >"$LOG/results.log"
log 'REAL MODE: local reproduction, not the professor’s grading script'
log "Evidence directory: $LOG"
row=1
make -C "$ROOT" clean all >"$LOG/build.log" 2>&1 || fail 'make failed'
for p in server worker client; do [ -x "$ROOT/$p" ] || fail "missing $p"; done
start_server 0; start_worker 0
log 'PASS 1: root make and both startup banners'
row=2
id=$(submit 'echo hello' 10) || fail submit
sleep 2; check_state "$id" 'DONE 0'
c fetch "$id" >actual || fail fetch
printf 'hello\n' >expected; cmp actual expected || fail 'fetch bytes'
log "PASS 2: $id DONE 0 and hello output"
row=3
a=$(submit 'exit 3' 10) || fail submit
b=$(submit 'ls /nonexistent' 10) || fail submit
sleep .25; check_state "$a" 'DONE 3'; check_state "$b" 'DONE 2'
c fetch "$a" >actual && [ ! -s actual ] || fail 'exit 3 output was not empty'
c fetch "$b" >actual && grep -F 'No such file' actual >"$LOG/ls-diagnostic.log" || fail 'missing ls diagnostic'
log "PASS 3: $a DONE 3; $b DONE 2 with ls stderr captured"
row=4
id=$(submit 'sleep 100' 2) || fail submit
sleep 4; check_state "$id" 'KILLED TIMEOUT'; no_process 'sleep 100'
log "PASS 4: $id KILLED TIMEOUT; descendant gone"
row=5
id=$(submit 'sleep 30' 60) || fail submit
sleep 1; check_state "$id" RUNNING
actual=$(c cancel "$id") || fail cancel; expect "$actual" "$id CANCELLED"
check_state "$id" CANCELLED; no_process 'sleep 30'
log "PASS 5: $id RUNNING then CANCELLED; descendant gone"
row=6
start=$(clock_ms); ids=''; peak=0
for x in 1 2 3; do id=$(submit 'sleep 3' 10) || fail submit; ids="$ids $id"; done
while :; do
    n=$(pgrep -xfc 'sleep 3') || [ "$?" -eq 1 ] || fail 'pgrep failed'
    [ "$n" -le 1 ] || fail "K=1 exceeded: $n"
    if [ "$n" -gt "$peak" ]; then peak=$n; fi
    all=1
    for id in $ids; do
        actual=$(c status "$id") || fail status
        case "$actual" in "$id DONE 0") :;; "$id RUNNING"|"$id QUEUED") all=0;; *) fail "unexpected: $actual";; esac
    done
    [ "$all" -ne 1 ] || break
    [ "$(clock_ms)" -lt "$((start + 12000))" ] || fail '12 s exceeded'; sleep .5
done
elapsed=$(( $(clock_ms) - start )); [ "$elapsed" -le 12000 ] || fail '12 s exceeded'
log "PASS 6: K=1, peak $peak, all three done in ${elapsed} ms"
row=7
start=$(clock_ms); pids=''
for x in 1 2 3 4 5 6 7 8; do submit 'sleep 2' 10 >"id.$x" & pids="$pids $!"; done
for p in $pids; do wait "$p" || fail 'parallel submit failed'; done
submission_ms=$(( $(clock_ms) - start )); [ "$submission_ms" -le 2000 ] || fail 'submit exceeded 2 s'
count=$(sort -u id.* | wc -l); [ "$count" -eq 8 ] || fail 'duplicate/missing ID'
# Shell splitting of these validated one-token IDs is intentional.
wait_done "$((start + 25000))" $(cat id.*)
done_ms=$(( $(clock_ms) - start )); [ "$done_ms" -le 25000 ] || fail 'eight jobs exceeded 25 s'
log "PASS 7: eight unique IDs in ${submission_ms} ms; finished in ${done_ms} ms"
row=8
mkfifo silent.input
nc 127.0.0.1 5000 <silent.input >"$LOG/silent.log" 2>&1 & silent=$!
exec 8>silent.input; sleep .1
kill -0 "$silent" 2>>"$LOG/cleanup.log" || fail 'silent nc failed to start'
start=$(clock_ms); id=$(submit 'echo x' 10) || fail 'submit with silent peer'
elapsed=$(( $(clock_ms) - start )); [ "$elapsed" -le 2000 ] || fail 'submit delayed by silent peer'
kill -0 "$silent" 2>>"$LOG/cleanup.log" || fail 'silent socket closed early'
exec 8>&-
kill -TERM "$silent" 2>>"$LOG/cleanup.log" || :; wait "$silent" || :; silent=''
wait_done "$((start + 5000))" "$id"
log "PASS 8: submit returned in ${elapsed} ms with a silent nc client open"
row=9
rc=0; actual=$(c status T12-99999) || rc=$?
expect "$actual" 'T12-99999 UNKNOWN'; expect "$rc" 2
log 'PASS 9: unknown ID prints UNKNOWN and exits 2'
row=10
kill -0 "$worker" 2>>"$LOG/cleanup.log" || fail 'worker already dead'
ps -o pid,ppid,stat,comm --ppid "$worker" >"$LOG/children.log" || :
if awk 'NR>1 && $3 ~ /^Z/ {found=1} END {exit !found}' "$LOG/children.log"; then fail 'zombie child'; fi
log 'PASS 10: no zombie child of the live worker'
row=11
sleep .15
s0=$(fd_count "$server") || fail '/proc server'; w0=$(fd_count "$worker") || fail '/proc worker'
ids=''; x=0
while [ "$x" -lt 100 ]; do id=$(submit 'echo hi' 10) || fail '100-job submit'; ids="$ids $id"; x=$((x+1)); done
wait_done "$(( $(clock_ms) + 25000 ))" $ids
sleep .15
s1=$(fd_count "$server") || fail '/proc server'; w1=$(fd_count "$worker") || fail '/proc worker'
expect "$s1" "$s0"; expect "$w1" "$w0"
log "PASS 11: server FD count $s0->$s1; worker $w0->$w1 after 100 jobs"
row=12
id=$(submit 'sleep 30' 60) || fail submit
sleep 1; check_state "$id" RUNNING
start=$(clock_ms); kill -TERM "$worker"; wait_exit "$worker"; worker=''
worker_ms=$(( $(clock_ms) - start )); check_state "$id" 'KILLED SIGNAL 9'; no_process 'sleep 30'
start=$(clock_ms); kill -TERM "$server"; wait_exit "$server"; server=''
server_ms=$(( $(clock_ms) - start )); start_server 1
log "PASS 12: $id KILLED SIGNAL 9; worker ${worker_ms} ms and server ${server_ms} ms to exit; immediate rebind"
kill -TERM "$server"; wait_exit "$server"; server=''
row=13
mkdir "$RUN/recovery"; cd "$RUN/recovery"
start_server 2; start_worker 1
a=$(submit 'echo a' 10) || fail submit; sleep 2
b=$(submit 'sleep 4' 20) || fail submit; c_id=$(submit 'echo c' 10) || fail submit
sleep 1
check_state "$a" 'DONE 0'; check_state "$b" RUNNING; check_state "$c_id" QUEUED
kill -KILL "$server"; kill -TERM "$worker" 2>>"$LOG/cleanup.log" || :
wait "$server" 2>>"$LOG/cleanup.log" || :; server=''
wait "$worker" || fail 'worker cleanup following server crash'; worker=''
start_server 3
check_state "$a" 'DONE 0'; check_state "$b" QUEUED; check_state "$c_id" QUEUED
start_worker 2; sleep 12
for id in "$a" "$b" "$c_id"; do check_state "$id" 'DONE 0'; done
c fetch "$a" >actual || fail fetch; printf 'a\n' >expected; cmp actual expected || fail 'A output lost'
c fetch "$c_id" >actual || fail fetch; printf 'c\n' >expected; cmp actual expected || fail 'C output lost'
d=$(submit 'echo d' 10) || fail submit
[ "${d#T7-}" -gt "${c_id#T7-}" ] || fail 'new ID did not continue'
log "PASS 13: before crash $a DONE, $b RUNNING, $c_id QUEUED; after restart all DONE 0, A/C outputs intact, and next ID $d"
log '13 / 13 real local rows passed'
