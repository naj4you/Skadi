"""Talks to the engine over UCI: python uci_test.py <engine>"""
import queue
import subprocess
import sys
import threading
import time

BENCH_DEPTH_12 = 572334   # with the GNU C++ library (GCC, MinGW); see README.md

engine = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8")
lines = queue.Queue()
threading.Thread(target=lambda: [lines.put(line.strip()) for line in engine.stdout], daemon=True).start()
failures = 0


def check(ok, what):
    global failures
    print("ok  " if ok else "FAIL", what)
    failures += not ok


def send(text):
    engine.stdin.write(text + "\n")
    engine.stdin.flush()


def until(start, seconds=60):
    """All lines up to the first one that begins with `start`."""
    seen, end = [], time.time() + seconds
    while True:
        try:
            seen.append(lines.get(timeout=max(0.01, end - time.time())))
        except queue.Empty:
            print("no answer:", start, "after", seen[-3:])
            engine.kill()
            sys.exit(1)
        if seen[-1].startswith(start):
            return seen


def ready():
    send("isready")
    return until("readyok")


def go(position, command, seconds=60):
    send("position " + position)
    send(command)
    return until("bestmove", seconds)


send("uci")
hello = until("uciok")
check(any(x.startswith("id name Skadi ") for x in hello) and "id author Jan Nystrom" in hello, "name and author")
options = [x.split(" name ")[1].split(" type ")[0] for x in hello if x.startswith("option")]
check(options == ["Move Overhead", "Hash", "Threads", "MultiPV", "Ponder", "Clear Hash"], "options")
ready()

out = go("startpos moves e2e4 e7e5", "go depth 8")
last = out[-2].split()
check(last[last.index("depth") + 1] == "8" and all(k in last for k in ("score", "nodes", "time", "nps", "hashfull", "pv")), "info")
check(len(out[-1].split()) == 4 and last[last.index("pv") + 1] == out[-1].split()[1], "best move is the first of the line")

check(go("fen 7k/5Q2/6K1/8/8/8/8/8 b - - 0 1", "go depth 5")[-1] == "bestmove 0000", "no legal move")
for bad in ("fen 8/8/8/8 w - - 0 1", "fen 4k3/4Q3/8/8/8/8/8/4K3 w - - 0 1", "startpos moves e2e5", "nonsense"):
    check(go(bad, "go depth 5")[-1] == "bestmove 0000", "refuses: " + bad)
check(go("fen 4k3/8/8/8/8/8/4P3/4K3 w - -", "go depth 5")[-1] != "bestmove 0000", "FEN without counters")
check(go("startpos", "go depth 6 searchmoves a2a3")[-1].startswith("bestmove a2a3"), "searchmoves")
check("mate 2" in go("fen kbK5/pp6/1P6/8/8/8/8/R7 w - - 0 1", "go mate 2")[-2], "go mate")

for command, limit in (("go movetime 300", 1.0), ("go wtime 1000 btime 1000", 1.0), ("go wtime 50 btime 50 winc 10 binc 10", 0.5)):
    started = time.time()
    go("startpos", command)
    check(time.time() - started < limit, command)

send("position startpos")
send("go infinite")
time.sleep(0.5)
check(all(not x.startswith("bestmove") for x in list(lines.queue)) and ready()[-1] == "readyok", "answers while it searches")
send("stop")
check(until("bestmove", 5)[-1] != "bestmove 0000", "stop")

send("position fen 7k/8/8/8/8/8/5PPP/R5K1 w - - 0 1")
send("go ponder wtime 2000 btime 2000")
time.sleep(0.5)
check(all(not x.startswith("bestmove") for x in list(lines.queue)), "no move while it ponders")
send("ponderhit")
until("bestmove", 5)
check(True, "ponderhit")

send("setoption name multipv value 3")
out = go("startpos", "go depth 7")
check([x.split(" multipv ")[1][0] for x in out[-4:-1]] == ["1", "2", "3"], "MultiPV, name in any case")
send("setoption name MultiPV value 1")

send("setoption name Threads value 4")
send("setoption name Hash value 8")
send("ucinewgame")
moves = []
for _ in range(16):
    best = go("startpos" + (" moves " + " ".join(moves) if moves else ""), "go movetime 60")[-1].split()[1]
    moves.append(best)
check("0000" not in moves, "four threads play: " + " ".join(moves))
send("setoption name Threads value 1")

send("position startpos")
send("go perft 4")
check(until("Nodes searched")[-1] == "Nodes searched: 197281", "go perft")
send("bench 12")
nodes = int(until("Nodes/second", 120)[-3].split()[-1])
if "--any-bench" in sys.argv:
    print("bench", nodes)
else:
    check(nodes == BENCH_DEPTH_12, f"bench {nodes}")
send("quit")
check(engine.wait(5) == 0, "quit")

# A new engine answers "isready" at once, while the endgame tables are built in the background. With few men left "go" waits
# for them, so bishop and knight against king is known from the first move. "quit" works while they are built.
waits = []
for _ in range(5):
    e = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8")
    e.stdin.write("uci\n")
    e.stdin.flush()
    while e.stdout.readline().strip() != "uciok":
        pass
    started = time.time()
    e.stdin.write("isready\n")
    e.stdin.flush()
    while e.stdout.readline().strip() != "readyok":
        pass
    waits.append(time.time() - started)
    e.stdin.write("quit\n")
    e.stdin.flush()
    check(e.wait(10) == 0, "quit while the tables are built")
check(min(waits) < 0.2, f"ready at once: {min(waits) * 1000:.0f} ms")
e = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8")
e.stdin.write("position fen 8/8/8/4k3/8/8/3BN3/4K3 w - - 0 1\ngo depth 8\n")
e.stdin.flush()
score = 0
for line in e.stdout:
    if " score cp " in line:
        score = int(line.split(" score cp ")[1].split()[0])
    if line.startswith("bestmove"):
        break
e.stdin.write("quit\n")
e.stdin.flush()
check(score > 19000 and e.wait(10) == 0, f"bishop and knight win from the first move: {score}")
sys.exit(1 if failures else 0)
