#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Gets box art and disc labels from screenscraper.fr for a folder of games.

    getart.py FOLDER            get what is missing
    getart.py --dry-run FOLDER  only say what is missing; asks nobody
    getart.py --login           enter the logins again

The pictures go where Spindle looks for them: FOLDER/boxart/Game.jpg and
FOLDER/media/Game.png, or media/Game (Disc 2).png for a disc of a set.
What is there already is left alone, so it can be run again after a stop.

ScreenScraper wants two logins. One is yours, and its quota is what is used.
The other is a developer's, for the program that asks: they are given out on
ScreenScraper's forum. Both are kept in ~/.config/spindle/screenscraper.ini,
which only you can read.
"""
import argparse
import concurrent.futures
import configparser
import getpass
import hashlib
import http.client
import json
import os
import re
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

API = "https://api.screenscraper.fr/api2/"
PLAYSTATION = "57"
CONFIG = os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"),
                      "spindle", "screenscraper.ini")
KEYS = ("devid", "devpassword", "softname", "ssid", "sspassword")

IMAGES = ("cue", "ccd", "mds", "chd", "pbp", "iso")     # in library.c's order
PICTURES = ("png", "jpg", "jpeg")
OURS = ("boxart", "media", "saves", "flips")
DEEP = 4
SIDE = 1000             # pixels; the screen is 720

REGIONS = {"usa": "us", "europe": "eu", "japan": "jp", "france": "fr", "germany": "de",
           "spain": "sp", "italy": "it", "uk": "uk", "australia": "au", "korea": "kr",
           "world": "wor"}
THEN = ("wor", "us", "eu", "uk", "ss", "au", "jp")


class Stop(Exception):
    """No use in going on."""


class NotFound(Exception):
    pass


# --- the games, as src/library.c finds them ---

def split(path):
    stem, ext = os.path.splitext(os.path.basename(path))
    return stem, ext[1:].lower()


def disc_number(stem):
    """'Game (USA) (Disc 2)' is ('Game (USA)', 2); 0 if it does not say."""
    m = (re.search(r"\((?:disc|disk|cd)[ _]?(\d{1,2})(?!\d)[^)]*\)", stem, re.I) or
         re.search(r"\[(?:disc|disk|cd)[ _]?(\d{1,2})(?!\d)[^\]]*\]", stem, re.I) or
         re.search(r"(?<=[ _-])(?:disc|disk|cd)[ _]?(\d{1,2})$", stem, re.I))
    if not m or not int(m[1]):
        return stem, 0
    left = re.sub(" {2,}", " ", stem[:m.start()] + stem[m.end():]).lstrip(" ").rstrip(" -_")
    return (left, int(m[1])) if left else (stem, 0)


def title_of(name):
    return re.sub(r"\s+", " ", re.sub(r"\([^)]*\)|\[[^]]*\]", "", name)).replace("_", " ").strip(" -")


def find_games(root):
    """{name: {number: path of the disc's image}}"""
    files, games, used = [], {}, set()
    for folder, below, names in os.walk(root):
        rel = os.path.relpath(folder, root)
        deep = 1 if rel == "." else rel.count(os.sep) + 2
        below[:] = [d for d in below if not d.startswith(".") and deep < DEEP and
                    not (deep == 1 and d.lower() in OURS)]
        files += [os.path.join(folder, n) for n in names if not n.startswith(".")]
    files.sort(key=str.lower)

    for m3u in (f for f in files if split(f)[1] == "m3u"):
        with open(m3u, encoding="utf-8-sig", errors="surrogateescape") as f:
            lines = [line.strip("\r\n") for line in f]
        name = split(m3u)[0]
        for n, line in enumerate((x for x in lines if x and x[0] != "#"), 1):
            path = os.path.join(os.path.dirname(m3u), line)
            if not os.path.isfile(path):
                print(f"{os.path.basename(m3u)}: there is no {line}", file=sys.stderr)
                continue
            games.setdefault(name, {})[n] = path
            base, number = disc_number(split(path)[0])
            if number or base.lower() == name.lower():
                used.add(os.path.realpath(path))
    for ext in IMAGES:
        for path in (f for f in files if split(f)[1] == ext):
            if os.path.realpath(path) in used:
                continue
            base, number = disc_number(split(path)[0])
            name = next((g for g in games if g.lower() == base.lower()), base)
            if name not in games or number:
                games.setdefault(name, {}).setdefault(number or 1, path)
    return dict(sorted(games.items(), key=lambda g: g[0].lower()))


def missing(root, name, discs, force):
    """What to get: [(None for the box or a disc's number, path without its ending)]"""
    want = [(None, os.path.join(root, "boxart", name))]
    want += [(n, os.path.join(root, "media", split(path)[0])) for n, path in sorted(discs.items())]
    return [w for w in want
            if force or not any(os.path.exists(f"{w[1]}.{e}") for e in PICTURES)]


# --- ScreenScraper ---

class Scraper:
    def __init__(self, login, api):
        self.login, self.api = login, api
        self.lock = threading.Lock()
        self.next, self.gap = 0, 1.0
        self.stopped = None

    def hide(self, text):
        """The logins are in the addresses, so never show one as it is."""
        for k in ("devpassword", "sspassword", "devid", "ssid"):
            v = self.login[k]
            for form in {v, urllib.parse.quote(v), urllib.parse.quote_plus(v)}:
                if len(form) > 2:
                    text = text.replace(form, "***")
        return text

    def turn(self):
        with self.lock:
            now = time.monotonic()
            at = self.next = max(now, self.next + self.gap)
        time.sleep(at - now)

    def fetch(self, url):
        for attempt in range(5):
            if self.stopped:
                raise Stop(self.stopped)
            self.turn()
            try:
                ask = urllib.request.Request(url, headers={"User-Agent": "spindle-getart"})
                with urllib.request.urlopen(ask, timeout=60) as r:
                    return r.read()
            except urllib.error.HTTPError as e:
                said = self.hide(e.read(400).decode("utf-8", "replace").strip())
                if e.code == 404:
                    raise NotFound from None
                if e.code in (401, 403, 423, 426, 430, 431):
                    self.stopped = {
                        401: "ScreenScraper is closed to this account for now, as when it is busy",
                        403: "ScreenScraper refused the login",
                        423: "ScreenScraper is closed for now",
                        426: "ScreenScraper has blocked this program's name",
                        430: "today's quota is used up; run it again tomorrow",
                        431: "too many games not found today; run it again tomorrow",
                    }[e.code] + (f" ({said})" if said else "")
                    raise Stop(self.stopped) from None
                why = f"error {e.code} {said}"
                if e.code == 400:
                    break
            except (OSError, http.client.HTTPException) as e:   # no connection, or it broke off
                why = self.hide(str(e))
            time.sleep(3 * 2 ** attempt)
        raise OSError(why)

    def ask(self, script, **more):
        q = {k: self.login[k] for k in KEYS}
        q.update(output="json", **more)
        body = self.fetch(f"{self.api}{script}.php?{urllib.parse.urlencode(q)}")
        text = body.decode("utf-8", "replace")
        try:
            return json.loads(text, strict=False)["response"]
        except (ValueError, KeyError, TypeError):
            raise OSError("not an answer: " + self.hide(text[:200].strip())) from None

    def sign_in(self):
        """The account's limits; how many may be asked at once."""
        try:
            u = self.ask("ssuserInfos").get("ssuser") or {}
        except NotFound:
            u = {}
        if str(u.get("id", "")).lower() != self.login["ssid"].lower():
            raise Stop("ScreenScraper does not know your user name and password")
        per_minute = number(u.get("maxrequestspermin") or u.get("maxrequestsperdmin"))
        if per_minute:
            self.gap = 60 / per_minute
        print(f"Signed in: {number(u.get('requeststoday'))} of "
              f"{number(u.get('maxrequestsperday'))} requests used today")
        return max(1, min(4, number(u.get("maxthreads"))))


def number(v):
    try:
        return int(v)
    except (TypeError, ValueError):
        return 0


def key(title):
    return re.sub(r"[\W_]+", "", re.sub(r"\b(the|a)\b", "", title.lower()))


def names_of(game):
    names = [n.get("text", "") for n in game.get("noms") or [] if isinstance(n, dict)]
    return names or [game.get("nom", "")]


def data_of(path):
    """The file with a disc's data: what a .cue and the like stand for."""
    stem, ext = os.path.splitext(path)
    there = []
    if ext.lower() == ".cue":
        with open(path, encoding="utf-8", errors="surrogateescape") as f:
            m = re.search(r'^\s*FILE\s+(?:"([^"]+)"|(\S+))', f.read(), re.M | re.I)
        there = [os.path.join(os.path.dirname(path), m[1] or m[2])] if m else []
    elif ext.lower() in (".ccd", ".mds"):
        there = [stem + e for e in (".img", ".mdf", ".IMG", ".MDF")]
    return next((p for p in there if os.path.isfile(p)), path)


def look_up(ss, name, image, game_id):
    if game_id:
        return ss.ask("jeuInfos", systemeid=PLAYSTATION, gameid=game_id).get("jeu") or {}
    data = data_of(image)
    md5, sha1 = hashlib.md5(), hashlib.sha1()
    with open(data, "rb") as f:         # they ask for it with every search
        while block := f.read(1 << 20):
            md5.update(block)
            sha1.update(block)
    try:
        game = ss.ask("jeuInfos", systemeid=PLAYSTATION, romtype="iso",
                      romnom=os.path.basename(data).encode("utf-8", "replace"),
                      romtaille=os.path.getsize(data),
                      md5=md5.hexdigest(), sha1=sha1.hexdigest()).get("jeu") or {}
        if game.get("id") and str(game.get("notgame", "false")).lower() != "true":
            return game
    except NotFound:
        pass
    title = title_of(name)
    try:
        found = [g for g in ss.ask("jeuRecherche", systemeid=PLAYSTATION,
                                   recherche=title).get("jeux") or [] if g.get("id")]
    except NotFound:
        found = []
    same = [g for g in found if key(title) in map(key, names_of(g))]
    if len(same) == 1:
        return same[0]
    raise NotFound("; ".join(f"{g['id']} is {names_of(g)[0]}" for g in found[:5]))


def pick(medias, types, regions, disc):
    """The best picture: the game's own region first, then the first type."""
    def rank(m):
        r = m.get("region") or "ss"
        return (regions.index(r) if r in regions else len(regions), types.index(m["type"]),
                number(m.get("support")))

    fit = [m for m in medias if m.get("type") in types and m.get("url") and
           (disc is None or (number(m.get("support")) or 1) == disc)]
    return min(fit, key=rank) if fit else None


def save(ss, media, path, form):
    url = media["url"]
    if url.startswith("http://"):       # the logins are in it
        url = "https://" + url[7:]
    url += ("&" if "?" in url else "?") + urllib.parse.urlencode(
        {"maxwidth": SIDE, "maxheight": SIDE, "outputformat": form})
    data = ss.fetch(url)
    if data.startswith(b"\x89PNG"):
        ext = "png"
    elif data.startswith(b"\xff\xd8"):
        ext = "jpg"
    else:
        raise OSError("not a picture: " + ss.hide(data[:80].decode("utf-8", "replace")))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    part = os.path.join(os.path.dirname(path), f".{os.path.basename(path)}.part")
    with open(part, "wb") as f:
        f.write(data)
    os.replace(part, f"{path}.{ext}")
    for old in PICTURES:                # with --force, of the other kind
        if old != ext and os.path.exists(f"{path}.{old}"):
            os.remove(f"{path}.{old}")


def do_game(ss, name, discs, want, game_id):
    """The lines to show, and whether all of it was got."""
    try:
        game = look_up(ss, name, discs[min(discs)], game_id)
    except NotFound as e:
        return [f"{name}: not found" + (f". Close: {e}" if str(e) else "")], False
    except OSError as e:
        return [f"{name}: {e}"], False
    regions = [REGIONS[w.strip()] for tag in re.findall(r"\(([^)]*)\)", name.lower())
               for w in tag.split(",") if w.strip() in REGIONS]
    regions += [r for r in THEN if r not in regions]
    medias = [m for m in game.get("medias") or [] if isinstance(m, dict)]
    got, lacks = [], []
    for disc, path in want:
        what = "box" if disc is None else f"disc {disc}" if len(discs) > 1 else "disc"
        types = ("box-2D",) if disc is None else ("support-texture", "support-2D")
        media = pick(medias, types, regions, disc)
        try:
            if not media:
                raise NotFound
            save(ss, media, path, "jpg" if disc is None else "png")
            got.append(f"{what} ({media.get('region') or 'any'})")
        except NotFound:
            lacks.append(f"no {what}")
        except OSError as e:
            lacks.append(f"{what}: {e}")
    line = f"{name}: {', '.join(got + lacks)}"
    if key(title_of(name)) not in map(key, names_of(game)):
        line += f"  [taken for \"{names_of(game)[0]}\", number {game.get('id')}]"
    return [line], not lacks


# --- the logins ---

def read_login(again):
    ini = configparser.ConfigParser(interpolation=None)
    ini.read(CONFIG, encoding="utf-8")
    login = dict(ini["screenscraper"]) if ini.has_section("screenscraper") else {}
    if not again and all(login.get(k) for k in KEYS):
        return login
    if not sys.stdin.isatty():
        raise Stop(f"no logins in {CONFIG}; run it with --login first")
    print("Enter keeps what is in [brackets].")
    for k, text in (("ssid", "Your ScreenScraper user name"),
                    ("sspassword", "Your password"),
                    ("devid", "Developer id"),
                    ("devpassword", "Developer password"),
                    ("softname", "Program name the developer id is for")):
        old = login.get(k, "")
        while True:
            if "password" in k:
                new = getpass.getpass(f"{text}{' [as before]' if old else ''}: ")
            else:
                new = input(f"{text}{f' [{old}]' if old else ''}: ").strip()
            if new or old:
                break
        login[k] = new or old
    ini["screenscraper"] = {k: login[k] for k in KEYS}
    os.makedirs(os.path.dirname(CONFIG), mode=0o700, exist_ok=True)
    fd = os.open(CONFIG + ".new", os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with open(fd, "w", encoding="utf-8") as f:
        ini.write(f)
    os.replace(CONFIG + ".new", CONFIG)
    return login


def main():
    a = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("folder", nargs="?", help="the games")
    a.add_argument("--dry-run", action="store_true", help="only say what is missing")
    a.add_argument("--login", action="store_true", help="enter the logins again")
    a.add_argument("--force", action="store_true", help="get what is there already, too")
    a.add_argument("--only", metavar="TEXT", help="only games with this in their name")
    a.add_argument("--id", type=int, metavar="N",
                   help="ScreenScraper's number of the game; with --only, for one it gets wrong")
    a.add_argument("--api", default=API, help=argparse.SUPPRESS)
    o = a.parse_args()
    if not o.folder and not o.login:
        a.error("which folder?")
    if o.folder and not os.path.isdir(o.folder):
        a.error(f"{o.folder} is not a folder")

    todo = []
    if o.folder:
        games = find_games(o.folder)
        for name, discs in games.items():
            want = missing(o.folder, name, discs, o.force)
            if want and (not o.only or o.only.lower() in name.lower()):
                todo.append((name, discs, want))
        print(f"{len(games)} games, {sum(map(len, games.values()))} discs; "
              f"{sum(len(t[2]) for t in todo)} pictures to get, for {len(todo)} games")
    if o.id and len(todo) != 1:
        a.error("--id is for one game: name it with --only (and --force to replace its pictures)")
    if o.dry_run:
        for name, discs, want in todo:
            print(f"{name}: " + ", ".join("box" if n is None else f"disc {n}" for n, _ in want))
        return 0
    if not todo and not o.login:
        return 0

    ss = Scraper(read_login(o.login), o.api)
    at_once = ss.sign_in()
    bad, stop = [], None
    with concurrent.futures.ThreadPoolExecutor(at_once) as pool:
        jobs = [pool.submit(do_game, ss, *t, o.id) for t in todo]
        try:
            for i, job in enumerate(concurrent.futures.as_completed(jobs), 1):
                lines, whole = job.result()
                print(f"[{i}/{len(jobs)}]", *lines, flush=True)
                if not whole:
                    bad += lines
        except (Stop, KeyboardInterrupt) as e:
            stop = e
            ss.stopped = ss.stopped or "stopped"
            pool.shutdown(cancel_futures=True)
    if stop:
        raise stop
    if todo:
        print(f"\n{len(todo) - len(bad)} of {len(todo)} games have all their pictures.")
    if bad:
        print("The others:", *bad, sep="\n  ")
        print('Wrong or not found? Take the number from its page on screenscraper.fr:\n'
              '  getart.py --only "Game" --force --id NUMBER FOLDER')
    return 1 if bad else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (Stop, OSError) as e:
        sys.exit(f"getart: {e}")
    except (KeyboardInterrupt, EOFError):
        sys.exit("\ngetart: stopped; run it again to go on")
