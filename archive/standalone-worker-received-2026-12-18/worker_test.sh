#!/bin/bash
# Tests the WORKER alone against tests/mock_server.py (dev only).
# Covers the worker side of rows 2-5, 11 and 12 of Details 1 section 5.4.
cd "$(dirname "$0")/.." || exit 1
gcc -Wall -o worker src/worker.c || exit 1
PORT=${PORT:-5999}
MOCK="python3 tests/mock_server.py $PORT"
LOG=/tmp/mock.$$.log
FAILS=0

ok()   { echo "PASS  $1"; }
bad()  { echo "FAIL  $1"; FAILS=$((FAILS+1)); }
has()  { grep -q -- "$2" "$LOG" && ok "$1" || { bad "$1   (wanted: $2)"; sed 's/^/        /' "$LOG"; }; }
none() { [ -z "$(pgrep -xf "$2")" ] && ok "$1" || bad "$1   (still running: $2)"; }

start_worker() {            # $1 = K
    sleep 0.3
    ./worker 127.0.0.1 $PORT "$1" >/tmp/worker.$$.out 2>/tmp/worker.$$.err &
    WPID=$!
}
cleanup() { kill -9 $WPID 2>/dev/null; pkill -f "mock_server.py $PORT" 2>/dev/null; pkill -xf "sleep 100"; pkill -xf "sleep 30"; }
trap cleanup EXIT

# --- rows 2 and 3: output, exit codes, stderr in the same pipe -------------
$MOCK --k 1 --linger 0 "run:A:10:echo hello" "run:B:10:exit 3" \
      "run:C:10:ls /nonexistent" "run:D:10:echo out; echo err 1>&2; echo out2" "waitall" >"$LOG" &
start_worker 1; wait %1 2>/dev/null; kill -TERM $WPID; wait $WPID 2>/dev/null
has "row 2: echo hello -> DONE 0 + output" "REPORT A DONE 0 out='hello\\\\n'"
has "row 3: exit 3 -> DONE 3"              "REPORT B DONE 3"
has "row 3: ls /nonexistent -> DONE 2"     "REPORT C DONE 2 out=.*No such file"
has "stdout and stderr keep their order"   "REPORT D DONE 0 out='out\\\\nerr\\\\nout2\\\\n'"

# --- row 4: timeout, the whole group dies ----------------------------------
$MOCK --k 1 --linger 0 "run:T:2:sleep 100" "waitall" >"$LOG" &
start_worker 1; sleep 4.5
none "row 4: pgrep finds no 'sleep 100' after the timeout" "sleep 100"
wait %1 2>/dev/null
has  "row 4: sleep 100 with timeout 2 -> KILLED TIMEOUT" "REPORT T KILLED TIMEOUT"
kill -TERM $WPID; wait $WPID 2>/dev/null

# group kill: sh -c with a background child and a foreground child
$MOCK --k 1 --linger 0 "run:G:1:sleep 100 & sleep 100; echo never" "waitall" >"$LOG" &
start_worker 1; wait %1 2>/dev/null
has  "group kill: shell with two children -> KILLED TIMEOUT" "REPORT G KILLED TIMEOUT"
none "group kill: no 'sleep 100' survives" "sleep 100"
kill -TERM $WPID; wait $WPID 2>/dev/null

# --- row 5: cancel a running job -------------------------------------------
$MOCK --k 1 --linger 0 "run:X:60:sleep 30" "sleep:1" "cancel:X" "waitall" >"$LOG" &
start_worker 1; wait %1 2>/dev/null
has  "row 5: cancel -> CANCELLED (not KILLED SIGNAL 9)" "REPORT X CANCELLED"
none "row 5: nothing runs after the cancel" "sleep 30"
kill -TERM $WPID; wait $WPID 2>/dev/null

# --- a kill by somebody else is KILLED SIGNAL n ----------------------------
$MOCK --k 1 --linger 0 "run:Z:60:kill -TERM \$\$" "waitall" >"$LOG" &
start_worker 1; wait %1 2>/dev/null
has  "foreign signal -> KILLED SIGNAL 15" "REPORT Z KILLED SIGNAL 15"
kill -TERM $WPID; wait $WPID 2>/dev/null

# --- K = 2: two jobs at once, a third is rejected --------------------------
$MOCK --k 3 --linger 0 "run:P:10:sleep 1" "run:Q:10:sleep 1" "run:R:10:sleep 1" "waitall" >"$LOG" &
start_worker 2; wait %1 2>/dev/null
has  "K=2: third job is REJECTed" "REJECT R"
has  "K=2: first two finish"      "REPORT Q DONE 0"
kill -TERM $WPID; wait $WPID 2>/dev/null

# --- row 11: file descriptors do not leak ----------------------------------
STEPS=("run:W:5:echo hi" "waitall" "mark:warm" "sleep:2")
for i in $(seq 1 100); do STEPS+=("run:J$i:5:echo hi"); done
STEPS+=("waitall" "mark:done" "sleep:3")
$MOCK --k 1 --linger 0 "${STEPS[@]}" >"$LOG" &
start_worker 1
until grep -q "MARK warm" "$LOG"; do sleep 0.1; done; sleep 0.3
BEFORE=$(ls /proc/$WPID/fd | wc -l)
until grep -q "MARK done" "$LOG"; do sleep 0.1; done; sleep 0.3
AFTER=$(ls /proc/$WPID/fd | wc -l)
[ "$BEFORE" = "$AFTER" ] && ok "row 11: worker fds before=$BEFORE after=$AFTER (100 jobs)" \
                         || bad "row 11: worker fds before=$BEFORE after=$AFTER"
Z=$(ps -o stat= --ppid $WPID | grep -c Z)
[ "$Z" = 0 ] && ok "row 10: no zombie under the worker" || bad "row 10: $Z zombies"
kill -TERM $WPID; wait $WPID 2>/dev/null; pkill -f "mock_server.py $PORT"

# --- row 12: SIGTERM on the worker -----------------------------------------
$MOCK --k 1 --linger 6 "run:S:60:sleep 30" >"$LOG" &
start_worker 1; sleep 1
T0=$(date +%s.%N); kill -TERM $WPID; wait $WPID 2>/dev/null; RC=$?
T1=$(date +%s.%N)
awk -v a=$T0 -v b=$T1 'BEGIN{exit !(b-a<2)}' && ok "row 12: worker exits within 2 s" || bad "row 12: worker too slow"
[ "$RC" = 0 ] && ok "row 12: worker exit code 0" || bad "row 12: exit code $RC"
sleep 0.3; wait %1 2>/dev/null
has  "row 12: job reported as KILLED SIGNAL 9" "REPORT S KILLED SIGNAL 9"
none "row 12: nothing runs after SIGTERM" "sleep 30"

# --- row 12b: SIGTERM when the server is already gone ----------------------
$MOCK --k 1 --linger 0 "run:S:60:sleep 30" "sleep:1" >"$LOG" &
start_worker 1; sleep 0.8; kill -9 %1 2>/dev/null; sleep 0.5
# server dead: worker notices EOF, kills, reaps, exits by itself
T0=$(date +%s.%N)
for i in $(seq 1 40); do kill -0 $WPID 2>/dev/null || break; sleep 0.1; done
kill -0 $WPID 2>/dev/null && { bad "worker survived a dead server"; } || ok "server gone: worker exited by itself"
none "server gone: no job left behind" "sleep 30"

echo
[ $FAILS = 0 ] && echo "ALL PASSED" || echo "$FAILS FAILED"
exit $FAILS
