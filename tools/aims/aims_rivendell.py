#!/usr/bin/env python3
"""aims_rivendell.py -- direct AIMS <-> Rivendell interface (no third parties).

Two channels, both native to Rivendell:

  READ   Now-playing from rdpadd's PAD feed (TCP 34289). One JSON document
         per update; the current one is sent on connect.
  CONTROL  RML (Rivendell Macro Language) over UDP to ripcd:
         5859 = fire and forget, 5858 = ripcd answers "+!" / "-!".
         The same commands rdairplay's own macros use.

Python 3.6+, standard library only.

  from aims_rivendell import Rivendell
  rd = Rivendell("127.0.0.1")
  rd.on_change(lambda now, nxt: print(now.get("title")))
  rd.start()                      # background PAD thread
  rd.load_log(1, "RRRH_20261204") # RML: LL 1 RRRH_20261204!
  rd.start_next(1)
CLI:  aims_rivendell.py watch | send "LL 1 MYLOG"
"""
import codecs, json, socket, sys, threading, time

PAD_PORT = 34289
RML_ECHO_PORT = 5858
RML_NOECHO_PORT = 5859


class Rivendell:
    def __init__(self, host="127.0.0.1", pad_port=PAD_PORT, timeout=2.0):
        self.host, self.pad_port, self.timeout = host, pad_port, timeout
        self.now, self.next = {}, {}       # padUpdate.now / padUpdate.next
        self.connected = False             # PAD feed is up
        self.updated = 0.0                 # time.time() of last PAD document
        self._cbs, self._stop = [], threading.Event()
        self._lock = threading.Lock()
        self._thread = None

    # ---------------- read side: PAD feed ----------------
    def on_change(self, fn):
        """fn(now, next) is called on every PAD update (from the PAD thread)."""
        self._cbs.append(fn)

    def start(self):
        if self._thread is None:
            self._thread = threading.Thread(target=self._pad_loop, daemon=True)
            self._thread.start()
        return self

    def stop(self):
        self._stop.set()

    def snapshot(self):
        with self._lock:
            return {"connected": self.connected, "updated": self.updated,
                    "now": dict(self.now), "next": dict(self.next)}

    def _pad_loop(self):
        delay = 1
        while not self._stop.is_set():
            try:
                s = socket.create_connection((self.host, self.pad_port), 5)
                s.settimeout(1.0)
                self.connected, delay, buf = True, 1, ""
                depth, start, instr, esc, i = 0, 0, False, False, 0
                dec = codecs.getincrementaldecoder("utf-8")("replace")
                while not self._stop.is_set():
                    try:
                        chunk = s.recv(8192)
                    except socket.timeout:
                        continue
                    if not chunk:
                        break
                    buf += dec.decode(chunk)
                    while i < len(buf):      # frame JSON documents by brace depth
                        c = buf[i]
                        if instr:
                            if esc: esc = False
                            elif c == "\\": esc = True
                            elif c == '"': instr = False
                        elif c == '"': instr = True
                        elif c == "{":
                            if depth == 0: start = i
                            depth += 1
                        elif c == "}" and depth:
                            depth -= 1
                            if depth == 0:
                                self._doc(buf[start:i + 1])
                                buf, i = buf[i + 1:], -1
                        i += 1
                s.close()
            except OSError:
                pass
            self.connected = False
            self._stop.wait(delay)
            delay = min(delay * 2, 15)

    def _doc(self, text):
        try:
            pu = json.loads(text).get("padUpdate", {})
        except ValueError:
            return
        with self._lock:
            self.now, self.next = pu.get("now") or {}, pu.get("next") or {}
            self.updated = time.time()
        for fn in self._cbs:
            try:
                fn(self.now, self.next)
            except Exception as e:             # a bad callback must not kill the feed
                print("aims_rivendell callback:", e, file=sys.stderr)

    # ---------------- control side: RML ----------------
    def rml(self, command, wait=False):
        """Send one RML line, e.g. "LL 1 MYLOG". With wait=True use the echo
        port and return True/False from ripcd's answer (None on no answer)."""
        line = command.strip()
        if not line.endswith("!"):
            line += "!"
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            u.settimeout(self.timeout)
            if not wait:
                u.sendto(line.encode(), (self.host, RML_NOECHO_PORT))
                return True
            u.sendto(line.encode(), (self.host, RML_ECHO_PORT))
            try:
                reply = u.recvfrom(1024)[0].decode("utf-8", "replace").strip()
            except socket.timeout:
                return None
            return reply.endswith("+!")
        finally:
            u.close()

    # machine = rdairplay log machine 1..3 (use 1 for a single-log station)
    def load_log(self, machine, logname, start_line=None, wait=False):
        extra = "" if start_line is None else " %d" % start_line
        return self.rml("LL %d %s%s" % (machine, logname, extra), wait)

    def clear_log(self, machine, wait=False):
        return self.rml("LL %d" % machine, wait)

    def append_log(self, machine, logname, wait=False):
        return self.rml("AL %d %s" % (machine, logname), wait)

    def refresh_log(self, machine, wait=False):
        """Pick up changes after AIMS rewrites the log in the database."""
        return self.rml("RL %d" % machine, wait)

    def start_next(self, machine, wait=False):
        return self.rml("PN %d" % machine, wait)

    def start_line(self, machine, line, wait=False):
        return self.rml("PL %d %d" % (machine, line), wait)

    def make_next(self, machine, line, wait=False):
        return self.rml("MN %d %d" % (machine, line), wait)

    def add_next(self, machine, cart, wait=False):
        """Insert a cart as the next event (e.g. an AIMS-chosen request)."""
        return self.rml("PX %d %d" % (machine, cart), wait)

    def stop_log(self, machine, fade_ms=None, wait=False):
        extra = "" if fade_ms is None else " %d" % fade_ms
        return self.rml("PS %d%s" % (machine, extra), wait)

    def play_cart(self, cart, wait=False):
        """Run a MACRO cart (RML 'RN'). Audio carts are played via the log
        (add_next / start_next), not here."""
        return self.rml("RN %d" % cart, wait)


def _main(argv):
    if len(argv) >= 2 and argv[1] == "watch":
        rd = Rivendell(argv[2] if len(argv) > 2 else "127.0.0.1")
        rd.on_change(lambda n, x: print("NOW :", n.get("artist"), "-", n.get("title"),
                                       "| NEXT:", x.get("artist"), "-", x.get("title")))
        rd.start()
        try:
            while True: time.sleep(1)
        except KeyboardInterrupt:
            return 0
    if len(argv) >= 3 and argv[1] == "send":
        print(Rivendell(argv[3] if len(argv) > 3 else "127.0.0.1").rml(argv[2], wait=True))
        return 0
    print(__doc__)
    return 1


if __name__ == "__main__":
    sys.exit(_main(sys.argv))
