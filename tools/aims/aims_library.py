#!/usr/bin/env python3
"""aims_library.py -- read Rivendell's cart library, and build a day of log.

    from aims_library import Library, build_day
    from aims_logwriter import LogWriter
    lib = Library()                                  # [mySQL] from /etc/rd.conf
    lib.groups()                                     # ['IDENTS', 'MUSIC', ...]
    lib.carts(group="MUSIC", on=date.today())        # playable carts, with length_ms
    events = build_day(lib, date.today(), music="MUSIC", ids="IDENTS")
    LogWriter().write("RRRH_20261205", "RRRH", events, air_date=date.today())

Read-only: never modifies the library.
"""
import datetime, random
from aims_logwriter import LogWriter, Event

# CART.VALIDITY: 0 never, 1 conditional, 2 always, 3 evergreen
PLAYABLE = (1, 2, 3)


class Cart:
    def __init__(self, row):
        (self.number, self.group, self.title, self.artist, self.album,
         self.type, self.length_ms, self.validity, self.start, self.end) = row

    def __repr__(self):
        return "Cart(%06d %s - %s %dms)" % (self.number, self.artist, self.title, self.length_ms or 0)


class Library:
    def __init__(self, rd_conf="/etc/rd.conf", **db):
        self._w = LogWriter(rd_conf, **db)

    def _rows(self, sql, args=()):
        cx = self._w._connect()
        try:
            with cx.cursor() as cur:
                cur.execute(sql, args)
                return cur.fetchall()
        finally:
            cx.close()

    def groups(self):
        return [r[0] for r in self._rows("select NAME from `GROUPS` order by NAME")]

    def carts(self, group=None, on=None, kind="audio", text=None, limit=None):
        """Carts, optionally for one group, valid on date `on` (cart enabled,
        within its start/end window), kind "audio"|"macro"|None, and/or
        matching `text` in title or artist."""
        sql = ("select NUMBER,GROUP_NAME,TITLE,ARTIST,ALBUM,TYPE,"
               "coalesce(nullif(FORCED_LENGTH,0),AVERAGE_LENGTH),VALIDITY,"
               "START_DATETIME,END_DATETIME from CART where VALIDITY in (1,2,3)")
        a = []
        if group:
            sql += " and GROUP_NAME=%s"; a.append(group)
        if kind:
            sql += " and TYPE=%s"; a.append({"audio": 1, "macro": 2}[kind])
        if text:
            sql += " and (TITLE like %s or ARTIST like %s)"; a += ["%" + text + "%"] * 2
        sql += " order by NUMBER"
        if limit:
            sql += " limit %d" % int(limit)
        out = [Cart(r) for r in self._rows(sql, a)]
        if on:
            d = datetime.datetime.combine(on, datetime.time(12))
            out = [c for c in out if (c.start is None or c.start <= d) and (c.end is None or c.end >= d)]
        return out

    def cart(self, number):
        r = self.carts()
        return next((c for c in r if c.number == number), None)


def build_day(lib, day, music="MUSIC", ids="IDENTS", songs_per_hour=12,
              artist_gap=6, title_gap=40, seed=None, hours=range(24)):
    """A plain rotation: each hour opens with an ID at the top of the hour
    (hard time), then `songs_per_hour` songs chosen at random with artist and
    title separation. Returns a list of Event ready for LogWriter.write.
    A starting point for AIMS' own logic, not a finished scheduler."""
    rnd = random.Random(seed if seed is not None else day.toordinal())
    pool = lib.carts(group=music, on=day)
    idp = lib.carts(group=ids, on=day)
    if not pool:
        raise ValueError("no playable audio carts in group %s" % music)
    title_gap = min(title_gap, max(len(pool) // 2, 1))
    artist_gap = min(artist_gap, max(len({c.artist for c in pool}) - 1, 0))
    recent = []                                  # newest last
    events, last_id = [], None
    for h in hours:
        if idp:
            choices = [c for c in idp if c.number != last_id] or idp
            c = rnd.choice(choices); last_id = c.number
            events.append(Event(c.number, hard_time="%02d:00:00" % h, trans="play",
                                comment="top of hour"))
        for _ in range(songs_per_hour):
            ok = [c for c in pool
                  if c.number not in [r.number for r in recent[-title_gap:]]
                  and c.artist not in [r.artist for r in recent[-artist_gap:] if artist_gap]]
            c = rnd.choice(ok or pool)
            recent.append(c)
            events.append(Event(c.number, trans="segue"))
    return events
