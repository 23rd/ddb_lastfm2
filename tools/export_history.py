#!/usr/bin/env python3
"""One-off, read-only Last.fm history download, separate from DeaDBeeF."""
import argparse
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path


def fetch(user, first, last, api_key):
    tracks = []
    page = 1
    total = None
    while True:
        query = urllib.parse.urlencode(dict(method="user.getRecentTracks", user=user,
            api_key=api_key, format="json", **{"from": first - 1, "to": last + 1},
            limit=200, page=page))
        req = urllib.request.Request("https://ws.audioscrobbler.com/2.0/?" + query,
                                     headers={"User-Agent": "ddb_lastfm2-history/0.3"})
        try:
            with urllib.request.urlopen(req, timeout=20) as response:
                data = json.load(response)
        except urllib.error.HTTPError as e:
            raise ValueError(f"Last.fm HTTP {e.code}. Check read access or use a separate export.") from None
        except OSError:
            raise ValueError("Last.fm connection failed") from None
        if "error" in data:
            raise ValueError(f"Last.fm error {int(data['error'])}. No usable history.")
        recent = data["recenttracks"]
        meta = recent["@attr"]
        if meta["user"].casefold() != user.casefold() or int(meta["page"]) != page:
            raise ValueError("Wrong account or page")
        if total is None:
            total = int(meta["total"])
        if int(meta["total"]) != total:
            raise ValueError("History changed while downloading. Retry with a fixed cutoff.")
        for r in recent["track"]:
            if str(r.get("@attr", {}).get("nowplaying", "")).lower() != "true":
                tracks.append({k:r[k] for k in ("artist","name","album","date")})
        if page >= int(meta["totalPages"]):
            break
        page += 1
        time.sleep(1)
    if len(tracks) != total:
        raise ValueError("Incomplete Last.fm history")
    tracks = [r for r in tracks if first <= int(r["date"]["uts"]) <= last]
    return {"user":user, "from":first, "to":last, "total":len(tracks), "scrobbles":tracks}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--user", required=True)
    p.add_argument("--from", type=int, dest="begin", required=True)
    p.add_argument("--until", type=int, required=True)
    p.add_argument("--out", type=Path, required=True)
    a = p.parse_args()
    key = os.environ.get("LASTFM_API_KEY")
    if not key:
        p.error("Provide a read-enabled LASTFM_API_KEY in the environment")
    if not 0 < a.begin < a.until < time.time():
        p.error("Use a closed interval in Unix seconds")
    try:
        result = fetch(a.user, a.begin, a.until, key)
        with open(a.out, "x", encoding="utf-8",
                  opener=lambda name,flags:os.open(name,flags,0o600)) as out:
            json.dump(result, out, ensure_ascii=False)
        print("Saved",result["total"],"dated scrobbles")
    except (OSError, ValueError, KeyError, TypeError) as e:
        print("UNVERIFIED:",e,file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
