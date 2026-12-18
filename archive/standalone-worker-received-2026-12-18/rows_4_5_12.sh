#!/bin/bash
# Rows 4, 5 and 12 of Details 1 section 5.4, exactly as written, against the REAL
# server, worker and client of the team (run in the repository root after `make`).
# Row 12 needs a free port 5000: it ends with the server killed and restarted.
cd "$(dirname "$0")/.." || exit 1
C="./client 127.0.0.1 5000"
FAILS=0
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; else echo "FAIL  $1: got [$2] want [$3]"; FAILS=$((FAILS+1)); fi; }

rm -f jobs.log; rm -rf out
./server 5000 > /tmp/srv.log 2>&1 & SPID=$!
sleep 0.5
./worker 127.0.0.1 5000 1 > /tmp/wrk.log 2>&1 & WPID=$!
sleep 0.5

# row 4
ID=$($C submit "sleep 100" 2)
sleep 4
check "row 4: status"        "$($C status $ID | head -1)" "$ID KILLED TIMEOUT"
check "row 4: pgrep empty"   "$(pgrep -xf 'sleep 100')" ""

# row 5
ID=$($C submit "sleep 30" 60)
sleep 1
check "row 5: RUNNING"       "$($C status $ID | head -1)" "$ID RUNNING"
check "row 5: cancel"        "$($C cancel $ID | head -1)" "$ID CANCELLED"
sleep 0.5
check "row 5: status"        "$($C status $ID | head -1)" "$ID CANCELLED"
check "row 5: pgrep empty"   "$(pgrep -xf 'sleep 30')" ""

# row 12
ID=$($C submit "sleep 30" 60)
sleep 1
kill -TERM $WPID
sleep 2
check "row 12: KILLED SIGNAL 9"  "$($C status $ID | head -1)" "$ID KILLED SIGNAL 9"
check "row 12: nothing running"  "$(pgrep -xf 'sleep 30')" ""
check "row 12: no zombies"       "$(ps -o stat= --ppid $WPID 2>/dev/null | grep -c Z)" "0"
kill -TERM $SPID
sleep 2
kill -0 $SPID 2>/dev/null && { echo "FAIL  row 12: server still alive after 2 s"; FAILS=$((FAILS+1)); } || echo "PASS  row 12: server exited"
./server 5000 > /tmp/srv2.log 2>&1 & S2=$!
sleep 0.5
grep -q "Address already in use" /tmp/srv2.log && { echo "FAIL  row 12: Address already in use"; FAILS=$((FAILS+1)); } || echo "PASS  row 12: new server starts at once"
kill -TERM $S2 2>/dev/null; wait 2>/dev/null
[ $FAILS = 0 ] && echo "ALL PASSED" || echo "$FAILS FAILED"
exit $FAILS
