#!/usr/bin/env python3
"""Dev-only mock server to test worker.c alone (not part of the delivered system).

usage: mock_server.py PORT [--k K] [--linger S] STEP [STEP ...]
STEP:  run:ID:TIMEOUT:COMMAND   send RUN (waits while K jobs are outstanding)
       cancel:ID                send CANCEL
       sleep:SEC                pause (still reading the worker)
       waitall                  wait until every job has reported
       mark:NAME                print "MARK NAME" (for the shell script)
"""
import socket, sys, time, select

args = sys.argv[1:]
port = int(args.pop(0))
k, linger = 1, 0.0
while args and args[0] in ("--k", "--linger"):
    opt = args.pop(0)
    val = args.pop(0)
    if opt == "--k":
        k = int(val)
    else:
        linger = float(val)
steps = args

srv = socket.socket()
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", port))
srv.listen(1)
conn, _ = srv.accept()
buf = b""
outstanding = set()
eof = False
hello = False


def say(s):
    print(s, flush=True)


def pump(timeout):
    """read from the worker for up to `timeout` seconds, parse messages"""
    global buf, eof
    if eof:
        time.sleep(timeout)
        return
    r, _, _ = select.select([conn], [], [], timeout)
    if r:
        d = conn.recv(65536)
        if not d:
            eof = True
            say("EOF")
            return
        buf += d
    while True:
        nl = buf.find(b"\n")
        if nl < 0:
            return
        line = buf[:nl].decode(errors="replace")
        w = line.split(" ", 3)
        if w[0] == "REPORT":
            n = int(w[2])
            if len(buf) < nl + 1 + n:
                return                       # output not complete yet
            out = buf[nl + 1:nl + 1 + n]
            buf = buf[nl + 1 + n:]
            outstanding.discard(w[1])
            say("REPORT %s %s out=%r" % (w[1], w[3] if len(w) > 3 else "", out.decode(errors="replace")))
        else:
            buf = buf[nl + 1:]
            if w[0] == "HELLO":
                global hello
                hello = True
                say("HELLO " + w[1])
            else:
                say(line)
                if w[0] == "REJECT":
                    outstanding.discard(w[1])


def wait_until(cond, limit=120):
    t0 = time.time()
    while not cond() and not eof and time.time() - t0 < limit:
        pump(0.05)


# wait for HELLO
wait_until(lambda: hello, 5)

for st in steps:
    if eof:
        break
    if st.startswith("run:"):
        _, jid, to, cmd = st.split(":", 3)
        wait_until(lambda: len(outstanding) < k)
        outstanding.add(jid)
        conn.sendall(("RUN %s %s %s\n" % (jid, to, cmd)).encode())
    elif st.startswith("cancel:"):
        conn.sendall(("CANCEL %s\n" % st.split(":", 1)[1]).encode())
    elif st.startswith("sleep:"):
        t0 = time.time()
        d = float(st.split(":", 1)[1])
        while time.time() - t0 < d:
            pump(0.05)
    elif st == "waitall":
        wait_until(lambda: not outstanding)
    elif st.startswith("mark:"):
        say("MARK " + st.split(":", 1)[1])

t0 = time.time()
while not eof and time.time() - t0 < linger:
    pump(0.05)
say("MOCK_END")
