#!/usr/bin/env python3
"""Compare independent player events, delivery attempts and a Last.fm export."""
import argparse
import csv
import datetime as dt
import json
import sqlite3
import sys
import time
import unicodedata
from collections import Counter, defaultdict
from pathlib import Path

DEFAULT = Path.home() / "Library/Application Support/Deadbeef/State/ddb_lastfm2"
if sys.platform.startswith("linux"):
    DEFAULT = Path.home() / ".local/state/deadbeef/ddb_lastfm2"


def normalize(s):
    return unicodedata.normalize("NFC", s.strip()).casefold()


def identity(track):
    return (int(track["started"]), normalize(track["artist"]), normalize(track["title"]))


def iso(ts):
    return dt.datetime.fromtimestamp(ts, dt.timezone.utc).isoformat()


def rows(file, sql, params=()):
    db = sqlite3.connect(file.resolve().as_uri() + "?mode=ro", uri=True)
    try:
        db.row_factory = sqlite3.Row
        return [dict(r) for r in db.execute(sql, params)]
    finally:
        db.close()


def read_history(path, user, begin, end):
    """Return real, dated listens. Never use transport responses as history."""
    def text(v):
        return v["#text"] if isinstance(v, dict) else v

    def track(ts, artist, title, album):
        if not str(ts).isdigit() or int(ts) <= 0 or not artist or not title:
            raise ValueError("History needs a Unix timestamp in seconds, artist and title")
        if int(ts) > 9999999999:
            raise ValueError("Expected seconds, not milliseconds")
        return dict(started=int(ts), artist=artist, title=title, album=album or "")

    with path.open(encoding="utf-8-sig", newline="") as source:
        if path.suffix.lower() == ".csv":
            reader = csv.DictReader(source)
            if not {"artist", "track", "timestamp"} <= set(reader.fieldnames or ()):
                raise ValueError("CSV columns required: artist,track,timestamp[,album]")
            return ([track(r["timestamp"], r["artist"], r["track"], r.get("album"))
                     for r in reader], ["CSV account and coverage need independent confirmation"])
        data = json.load(source)
    if "recenttracks" in data:
        recent = data["recenttracks"]
        meta = recent["@attr"]
        if int(meta["totalPages"]) > 1:
            raise ValueError("A single page of a multi-page Last.fm response is incomplete")
        data = dict(user=meta["user"], total=meta["total"], scrobbles=recent["track"])
    if normalize(data["user"]) != normalize(user):
        raise ValueError("Wrong Last.fm account")
    result = []
    for r in data["scrobbles"]:
        if str(r.get("@attr", {}).get("nowplaying", "")).lower() == "true":
            continue
        result.append(track(r["date"]["uts"], text(r["artist"]), r["name"], text(r.get("album", ""))))
    if int(data["total"]) != len(result):
        raise ValueError("Incomplete export: dated scrobble count differs from total")
    if int(data.get("from", 0)) > begin or int(data.get("to", end)) < end:
        raise ValueError("The export does not cover the requested interval")
    warnings = [] if "to" in data else ["No explicit export cutoff. Confirm coverage manually"]
    return result, warnings


def classify(events, pending, begin, end):
    by_play = defaultdict(list)
    delivery = defaultdict(list)
    problems = []
    starts = {}
    for e in events:
        kind = e["kind"]
        if kind in ("start", "start_paused"):
            starts[e["id"]] = e
        elif e["queue_id"] and kind in ("attempt", "reply", "error"):
            delivery[e["queue_id"]].append(e)
        elif e["play_id"]:
            by_play[e["play_id"]].append(e)
        elif kind in ("finish", "change", "queued") and begin <= e["at_ms"]//1000 <= end:
            problems.append(f"Unlinked {kind} event {e['id']}")

    # Preserve both raw events. Only the paused start represents this listen.
    notifications = set()
    ordered = list(starts.values())
    for a,b in zip(ordered, ordered[1:]):
        kinds = {e["kind"] for e in by_play[a["id"]]}
        if (b["kind"] == "start_paused" and 0 <= b["at_ms"] - a["at_ms"] <= 2000
                and identity(a)[1:] == identity(b)[1:] and a["album"] == b["album"]
                and "pause" in kinds and kinds <= {"formatted","pause","seek"}):
            notifications.add(a["id"])
    plays = []
    for pid, first in starts.items():
        trace = by_play[pid]
        def find(k):
            return [x for x in trace if x["kind"] == k]

        resumes = find("resume")
        ts = first["started"] or first["at_ms"] // 1000
        if first["kind"] == "start_paused" and resumes:
            ts = resumes[0]["at_ms"] // 1000
        if not begin <= ts <= end:
            continue
        finish = find("finish")
        change = find("change")
        formatted = find("formatted")
        t = formatted[0] if formatted else first
        entry = dict(id=pid, started=ts, utc=iso(ts), artist=t["artist"], title=t["title"],
                     album=t["album"], raw_artist=first["artist"], raw_title=first["title"],
                     duration=first["duration"], pauses=len(find("pause")), seeks=len(find("seek")),
                     issues=[])
        issues = entry["issues"]
        if pid in notifications:
            entry.update(state="restore_notification", deliveries=[])
            plays.append(entry)
            continue
        idle = (first["kind"] == "start_paused" and not resumes
                and not find("queued") and not find("attempt") and not finish and not change)
        if idle:
            entry.update(state="restored_paused", deliveries=[])
            plays.append(entry)
            continue
        if len(finish) != 1 or len(change) != 1:
            issues.append("incomplete_host_events")
        if finish and change and finish[0]["played"] != change[0]["played"]:
            issues.append("host_time_disagreement")
        if not finish:
            # No server response or queue row can substitute for the host's own clock.
            state = "unfinished"
        else:
            seconds = finish[0]["played"]
            length = finish[0]["duration"]
            entry.update(played=seconds, duration=length)
            if find("excluded"):
                state = "excluded"
            elif not t["artist"] or not t["title"]:
                state = "missing_tags"
            elif not length or length <= 30 or seconds is None or seconds < min(240, length / 2):
                state = "below_threshold"
            else:
                state = "expected"
                if not formatted:
                    issues.append("missing_formatted_tags")

        queued = find("queued")
        if state == "expected" and not queued:
            issues.append("never_queued")
        if queued and state != "expected":
            issues.append("queued_without_confirmed_play")
        if len(queued) > 1 or find("coalesced"):
            issues.append("repeated_queue_decision")
        entry.update(state=state, deliveries=[])
        for q in queued:
            qid = q["queue_id"]
            results = delivery[qid]
            replies = [r for r in results if r["kind"] == "reply"]
            accepted = sum(r["code"] == 0 for r in replies)
            attempts = [r["attempt"] for r in results if r["kind"] == "attempt"]
            outcomes = [r["attempt"] for r in results if r["kind"] in ("error", "reply")]
            if not attempts or sorted(attempts) != sorted(outcomes):
                issues.append("incomplete_attempt_log")
            if identity(q) != identity(entry):
                issues.append("submitted_identity_differs")
            if qid in pending:
                issues.append("pending")
            if accepted != 1:
                issues.append("multiple_accepts" if accepted else "no_success_reply")
            entry["deliveries"].append(dict(queue_id=qid, sent_start=q["started"],
                played_at_queue=q["played"], accepted=accepted, pending=qid in pending,
                attempts=[(r["at_ms"],r["kind"],r["code"]) for r in results]))
        plays.append(entry)
    for pid, trace in by_play.items():
        if pid not in starts and any(begin <= x["at_ms"]//1000 <= end for x in trace):
            problems.append(f"Missing start for play {pid}")
    return plays, problems


def compare(plays, history, begin, end):
    """Exact multiset comparison. One remote row can account for only one play."""
    remaining = defaultdict(list)
    for track in history:
        if begin <= track["started"] <= end:
            remaining[identity(track)].append(track)
    keys = set()
    counts = Counter()
    for play in plays:
        if play["state"] != "expected":
            continue
        key = identity(play)
        keys.add(key)
        if not remaining[key]:
            play["issues"].append("absent_from_export")
            counts["absent"] += 1
            continue
        candidates = remaining[key]
        best = next((i for i,t in enumerate(candidates)
                     if normalize(t["album"]) == normalize(play["album"])),0)
        matched = candidates.pop(best)
        counts["matched"] += 1
        if normalize(play["album"]) != normalize(matched["album"]):
            play["issues"].append("album_changed")
            play["server_album"] = matched["album"]
    extras = []
    for key, tracks in remaining.items():
        for t in tracks:
            extras.append(dict(t, utc=iso(t["started"]), reason=(
                "possible_duplicate" if key in keys else "unattributed")))
    return dict(counts), extras


def run(args):
    events = rows(args.state/"audit.sqlite3",
                  "SELECT * FROM events WHERE user=? COLLATE NOCASE ORDER BY id", (args.user,))
    if not events:
        raise ValueError("No journal for this account")
    begin = args.begin if args.begin is not None else events[0]["at_ms"]//1000
    end = args.until if args.until is not None else int(time.time())
    if begin > end or begin < events[0]["at_ms"]//1000 or end > int(time.time()):
        raise ValueError("Invalid time window or requested start predates journal coverage")
    pending = {r["id"] for r in rows(args.state/"queue.sqlite3",
               "SELECT id FROM pending WHERE user=? COLLATE NOCASE",(args.user,))}
    plays, warnings = classify(events, pending, begin, end)
    if any(a["at_ms"]>b["at_ms"] for a,b in zip(events,events[1:])):
        warnings.append("System clock moved backwards during recording")
    for a,b in zip(events, events[1:]):
        if b["at_ms"]//1000 < begin or a["at_ms"]//1000 > end:
            continue
        if b["kind"]=="open" and a["kind"]!="close":
            warnings.append(f"Session at {iso(b['at_ms']//1000)} followed an unclean shutdown")
    if events[-1]["kind"]=="close" and end > events[-1]["at_ms"]//1000:
        warnings.append("The selected window extends past the last log close")
    if events[0]["kind"] != "open":
        warnings.append("Journal starts inside a player session")
    if any(e["kind"]=="close" and begin<e["at_ms"]//1000<end for e in events):
        warnings.append("Recording stopped or player restarted inside this interval. Check session boundaries.")
    if not plays:
        warnings.append("No playback starts in the interval")
    report = dict(user=args.user, begin=begin, end=end, start_utc=iso(begin), end_utc=iso(end),
                  warnings=warnings, local=dict(Counter(p["state"] for p in plays)), plays=plays,
                  recording_events=[(e["kind"], e["at_ms"]) for e in events
                                    if e["kind"] in ("open","close")])
    report["requests"] = dict(Counter(e["kind"] for e in events
        if e["kind"] in ("now_request", "batch_request") and begin <= e["at_ms"] // 1000 <= end))
    if args.history is None:
        report["verdict"]="LOCAL_ONLY"
        return report, 2
    history, notes = read_history(args.history, args.user, begin, end)
    warnings.extend(notes)
    if not any(begin <= r["started"] <= end for r in history):
        warnings.append("Empty export")
    counts, extras = compare(plays, history, begin,end)
    report.update(matches=counts, extra=extras, source=str(args.history))
    if not report["local"].get("expected"):
        warnings.append("No qualifying completed plays to verify")
    issues = any(p["issues"] for p in plays)
    clean = not (warnings or extras or issues)
    report["verdict"] = "MATCHED_EXPORT" if clean else "REVIEW"
    return report, 0 if clean else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--state", type=Path, default=DEFAULT)
    parser.add_argument("--user", required=True)
    parser.add_argument("--from", dest="begin", type=int, help="inclusive Unix seconds")
    parser.add_argument("--until", type=int, help="inclusive Unix seconds")
    parser.add_argument("--history", type=Path, help="independently exported Last.fm JSON or CSV")
    args = parser.parse_args()
    try:
        report, status = run(args)
    except (OSError, ValueError, KeyError, TypeError, sqlite3.Error, csv.Error) as exc:
        print("UNVERIFIED:", exc, file=sys.stderr)
        return 2
    print(json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False))
    return status


if __name__ == "__main__":
    sys.exit(main())
