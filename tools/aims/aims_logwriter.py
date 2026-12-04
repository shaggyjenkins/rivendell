#!/usr/bin/env python3
"""aims_logwriter.py -- AIMS writes Rivendell logs directly.

AIMS decides what plays when; this writes it into Rivendell's database as a
normal log (tables LOGS + LOG_LINES, Rivendell 4.5 schema) that rdairplay
loads like any other. Pair with aims_rivendell.py:

    from aims_logwriter import LogWriter, Event
    from aims_rivendell import Rivendell
    lw = LogWriter()                       # reads [mySQL] from /etc/rd.conf
    lw.write("RRRH_20261205", "RRRH", [
        Event(cart=10001, hard_time="00:00:00", comment="top of day"),
        Event(cart=10482),                 # segues from the previous event
        Event(cart=90001, hard_time="01:00:00", trans="play", comment="ID"),
    ])
    Rivendell().load_log(1, "RRRH_20261205")   # or refresh_log if already loaded

Needs:  pip install pymysql   (or python3-pymysql)
The service ("RRRH" above) must already exist in Rivendell (RDAdmin).
"""
import configparser, datetime, sys

try:
    import pymysql
except ImportError:
    pymysql = None

FADE_DEPTH = -3000
TRANS = {"play": 0, "segue": 1, "stop": 2}
TYPES = {"cart": 0, "marker": 1, "macro": 2}


class Event:
    """One log line. cart: Rivendell cart number. hard_time: "HH:MM:SS[.mmm]"
    (or datetime.time) to start at a fixed time, None to follow the previous
    event. trans: how THIS event starts after the previous one."""
    def __init__(self, cart, hard_time=None, trans="segue", kind="cart",
                 comment="", label="", grace_ms=0, length_ms=-1):
        self.cart, self.hard_time, self.trans, self.kind = cart, hard_time, trans, kind
        self.comment, self.label = comment, label
        self.grace_ms, self.length_ms = grace_ms, length_ms

    def start_ms(self):
        t = self.hard_time
        if t is None:
            return 0
        if isinstance(t, datetime.time):
            return ((t.hour * 60 + t.minute) * 60 + t.second) * 1000 + t.microsecond // 1000
        parts = str(t).split(":")
        sec = float(parts[2]) if len(parts) > 2 else 0.0
        return int(round(((int(parts[0]) * 60 + int(parts[1])) * 60 + sec) * 1000))


class LogWriter:
    def __init__(self, rd_conf="/etc/rd.conf", user="aims", **db):
        if pymysql is None:
            raise RuntimeError("pymysql is required: pip install pymysql")
        c = configparser.ConfigParser(interpolation=None)
        c.read(rd_conf)
        m = c["mySQL"] if c.has_section("mySQL") else {}
        self.db = dict(host=m.get("Hostname", "localhost"), user=m.get("Loginname", "rduser"),
                       password=m.get("Password", ""), database=m.get("Database", "Rivendell"),
                       charset="utf8mb4")
        self.db.update(db)
        self.user = user

    def _connect(self):
        return pymysql.connect(**self.db)

    def exists(self, name):
        with self._connect() as cx, cx.cursor() as cur:
            cur.execute("select 1 from LOGS where NAME=%s", (name,))
            return cur.fetchone() is not None

    def write(self, name, service, events, air_date=None, replace=True,
              description=None):
        """Create (or with replace=True, rewrite) log `name`. Returns the
        number of lines. All-or-nothing: one transaction, so rdairplay never
        sees half a log."""
        if len(name) > 64:
            raise ValueError("log name longer than 64 characters")
        for e in events:
            if e.trans not in TRANS or e.kind not in TYPES:
                raise ValueError("bad trans/kind on cart %s" % e.cart)
            if e.kind == "cart" and not (1 <= int(e.cart) <= 999999):
                raise ValueError("bad cart number %r" % e.cart)
        cx = self._connect()
        try:
            cur = cx.cursor()
            cur.execute("select 1 from SERVICES where NAME=%s", (service,))
            if cur.fetchone() is None:
                raise ValueError("no such Rivendell service: %s" % service)
            cur.execute("select 1 from LOGS where NAME=%s", (name,))
            there = cur.fetchone() is not None
            if there and not replace:
                raise ValueError("log already exists: %s" % name)
            now = datetime.datetime.now()
            ad = air_date or now.date()
            desc = description or ("AIMS %s" % ad.isoformat())
            if there:
                cur.execute("delete from LOG_LINES where LOG_NAME=%s", (name,))
                cur.execute("update LOGS set SERVICE=%s,DESCRIPTION=%s,ORIGIN_USER=%s,"
                            "MODIFIED_DATETIME=%s,START_DATE=%s,END_DATE=%s,NEXT_ID=%s,"
                            "LOG_EXISTS='Y' where NAME=%s",
                            (service, desc, self.user, now, ad, ad, len(events), name))
            else:
                cur.execute("insert into LOGS set NAME=%s,TYPE=0,SERVICE=%s,DESCRIPTION=%s,"
                            "ORIGIN_USER=%s,ORIGIN_DATETIME=%s,MODIFIED_DATETIME=%s,"
                            "LINK_DATETIME=%s,START_DATE=%s,END_DATE=%s,NEXT_ID=%s",
                            (name, service, desc, self.user, now, now, now, ad, ad, len(events)))
            rows = []
            for i, e in enumerate(events):
                hard = e.hard_time is not None
                rows.append((name, i, i, TYPES[e.kind], 0,           # LINE_ID,COUNT,TYPE,SOURCE
                             e.start_ms(), e.grace_ms, int(e.cart),
                             1 if hard else 0, TRANS[e.trans],
                             e.comment[:255], e.label[:64], self.user, now, e.length_ms))
            cur.executemany(
                "insert into LOG_LINES (LOG_NAME,LINE_ID,`COUNT`,TYPE,SOURCE,START_TIME,"
                "GRACE_TIME,CART_NUMBER,TIME_TYPE,TRANS_TYPE,COMMENT,LABEL,ORIGIN_USER,"
                "ORIGIN_DATETIME,EVENT_LENGTH,START_POINT,END_POINT,FADEUP_POINT,"
                "FADEUP_GAIN,FADEDOWN_POINT,FADEDOWN_GAIN,SEGUE_START_POINT,"
                "SEGUE_END_POINT,SEGUE_GAIN,LINK_ID,LINK_EMBEDDED) values "
                "(%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,"
                "-1,-1,-1," + str(FADE_DEPTH) + ",-1," + str(FADE_DEPTH) +
                ",-1,-1," + str(FADE_DEPTH) + ",-1,'N')", rows)
            cx.commit()
            return len(rows)
        except Exception:
            cx.rollback()
            raise
        finally:
            cx.close()

    def delete(self, name):
        with self._connect() as cx, cx.cursor() as cur:
            cur.execute("delete from LOG_LINES where LOG_NAME=%s", (name,))
            cur.execute("delete from LOGS where NAME=%s", (name,))
            cx.commit()


if __name__ == "__main__":
    print(__doc__)
    sys.exit(1)
