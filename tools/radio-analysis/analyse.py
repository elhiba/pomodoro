#!/usr/bin/env python3
"""Offline analysis for Focus Radio.

The app measures loudness, silence, corruption and an acoustic fingerprint itself with
ffmpeg. What needs real signal analysis -- tempo, energy, a vocal-presence estimate and
melody similarity -- lives here, in its own virtual environment, and is never needed at
runtime.

Two modes:

  curate   Build the bundled starter collection from the freelofi.com listing: download a
           spread of candidates (politely, one at a time), analyse them, drop anything that
           fails a check, cluster near-identical melodies, and write the chosen tracks with
           their measurements to assets/radio/starter.json.

  library  Analyse the tracks already cached by the app on this machine and write tempo,
           energy, vocals and melody clusters into its library database.

Run it with the venv's interpreter, in isolated mode so nothing in the current folder is
imported:

  tools/radio-analysis/.venv/bin/python -I tools/radio-analysis/analyse.py curate \
      --out assets/radio/starter.json --cache ~/.cache/elhiba/pomodoro/radio-curation
"""

import argparse
import json
import math
import os
import re
import sqlite3
import subprocess
import sys
import time
import urllib.request

import numpy as np

LISTING = "https://freelofi.com/playlists/free-lofi-music.m3u8"
USER_AGENT = "Pomodoro-FocusRadio/1.0 (curation)"
POLITENESS_S = 2.0

LICENCE = "CC BY 4.0"
LICENCE_URL = "https://creativecommons.org/licenses/by/4.0/"
CREDIT = "Music by Purrple Cat (purrplecat.com), licensed under CC BY 4.0"

# Thresholds shared with the app's RadioAnalyzer.
MIN_DURATION_S = 60
SILENCE_REVIEW = 0.10
SILENCE_REJECT = 0.25
JUMP_REVIEW_LU = 12.0
JUMP_REJECT_LU = 18.0
VOCAL_REVIEW = 0.75
MELODY_TWIN = 0.90


# ---------------------------------------------------------------- listing


def fetch(url):
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(request, timeout=30) as reply:
        return reply.read()


def parse_listing(text):
    if not text.startswith("#EXTM3U") or "CC BY 4.0" not in text[:1024]:
        raise SystemExit("the listing no longer states CC BY 4.0; refusing to curate from it")

    tracks = []
    pending = None
    for line in text.splitlines():
        line = line.strip()
        match = re.match(r"^#EXTINF:(-?\d+)\s*,\s*(.*?)\s+-\s+(.*)$", line)
        if match:
            pending = (int(match.group(1)), match.group(2), match.group(3))
            continue
        if pending and line.startswith("https://"):
            where = re.search(r"/audio/([a-z0-9-]+)/([a-z0-9-]+)\.mp3$", line)
            if where:
                album = where.group(1)
                tracks.append({
                    "key": f"freelofi:{album}/{where.group(2)}",
                    "url": line,
                    "title": pending[2],
                    "artist": pending[1],
                    "album": " ".join(w.capitalize() for w in album.split("-")),
                    "albumSlug": album,
                    "durationMs": pending[0] * 1000,
                    "sourcePage": f"https://freelofi.com/albums/{album}/",
                })
            pending = None
    return tracks


# ---------------------------------------------------------------- measuring


def ffmpeg_loudness(path):
    """The same measurements the app makes, from the same ffmpeg filters."""
    result = subprocess.run(
        ["ffmpeg", "-nostats", "-hide_banner", "-nostdin", "-i", path, "-af",
         "ebur128=peak=true:framelog=info,silencedetect=n=-50dB:d=2", "-f", "null", "-"],
        capture_output=True, text=True)
    log = result.stderr
    summary = log[log.rfind("Summary:"):] if "Summary:" in log else ""
    integrated = re.search(r"^\s*I:\s*(-?[\d.]+) LUFS", summary, re.M)
    if result.returncode != 0 or not integrated:
        return {"ok": False, "reason": "corrupt or unreadable"}

    lra = re.search(r"^\s*LRA:\s*(-?[\d.]+) LU", summary, re.M)
    peak = re.search(r"^\s*Peak:\s*(-?[\d.]+) dBFS", summary, re.M)

    short_term = []
    last = 0.0
    second = 1
    for match in re.finditer(r"t:\s*([\d.]+)\s.*?S:\s*(-?[\d.]+)", log):
        t = float(match.group(1))
        last = max(last, t)
        if t + 0.05 >= second:
            short_term.append(float(match.group(2)))
            second += 1

    jump = 0.0
    for i in range(8, len(short_term) - 8):
        before = min(short_term[i - 3:i])
        if before >= -50:
            jump = max(jump, short_term[i] - before)

    silent = sum(float(m) for m in re.findall(r"silence_duration:\s*([\d.]+)", log))
    return {
        "ok": True,
        "lufs": float(integrated.group(1)),
        "lra": float(lra.group(1)) if lra else 0.0,
        "peak": float(peak.group(1)) if peak else -60.0,
        "durationS": last,
        "silence": silent / last if last else 0.0,
        "jump": jump,
    }


def normalise(value, low, high):
    return float(min(1.0, max(0.0, (value - low) / (high - low))))


def music_features(path):
    """Tempo, energy, a vocal estimate and a melody signature, from the middle minute."""
    import librosa

    duration = librosa.get_duration(path=path)
    offset = max(0.0, duration / 2 - 30)
    y, sr = librosa.load(path, sr=22050, mono=True, offset=offset, duration=60)

    tempo, _ = librosa.beat.beat_track(y=y, sr=sr)
    tempo = float(np.atleast_1d(tempo)[0])

    rms_db = float(np.mean(librosa.amplitude_to_db(librosa.feature.rms(y=y), ref=1.0)))
    centroid = float(np.mean(librosa.feature.spectral_centroid(y=y, sr=sr)))
    onset = float(np.mean(librosa.onset.onset_strength(y=y, sr=sr)))

    # Energy: loudness, brightness and rhythmic activity together. Lo-fi lives low on
    # all three, so the ranges are set from lo-fi, not from music in general.
    energy = (0.5 * normalise(rms_db, -32, -10)
              + 0.3 * normalise(centroid, 900, 3200)
              + 0.2 * normalise(onset, 0.6, 2.2))

    # Vocal presence, a heuristic: the share of the harmonic part that pYIN hears as a
    # confidently voiced line in the singing range. A clear lead instrument scores too,
    # so a high value sends a track to review rather than rejecting it.
    harmonic = librosa.effects.harmonic(y[: sr * 30])
    _, voiced, probability = librosa.pyin(harmonic, fmin=110, fmax=880, sr=sr, frame_length=2048)
    vocal = float(np.mean(voiced & (probability > 0.8))) if voiced is not None else 0.0

    # Melody signature: chroma energy normalised statistics, coarse in time, for
    # comparing tracks whatever their key.
    cens = librosa.feature.chroma_cens(y=y, sr=sr, hop_length=4096)

    return {"bpm": round(tempo, 1), "energy": round(energy, 3), "vocal": round(vocal, 3), "cens": cens}


def melody_similarity(a, b):
    """Best mean cosine similarity over key shifts and small time lags."""
    frames = min(a.shape[1], b.shape[1])
    if frames < 20:
        return 0.0
    a = a[:, :frames]
    b = b[:, :frames]
    best = 0.0
    for shift in range(12):
        rolled = np.roll(b, shift, axis=0)
        for lag in range(-8, 9):
            if lag >= 0:
                x, y = a[:, lag:], rolled[:, : frames - lag]
            else:
                x, y = a[:, : frames + lag], rolled[:, -lag:]
            num = np.sum(x * y, axis=0)
            den = np.linalg.norm(x, axis=0) * np.linalg.norm(y, axis=0) + 1e-9
            best = max(best, float(np.mean(num / den)))
    return best


def clusters(features):
    """Union-find over melody twins: every pair above the threshold shares a cluster."""
    parent = list(range(len(features)))

    def root(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    pairs = []
    for i in range(len(features)):
        for j in range(i + 1, len(features)):
            # Tempo first: it is cheap, and tracks far apart in tempo are not twins.
            ti, tj = features[i]["bpm"], features[j]["bpm"]
            if min(abs(ti - tj), abs(ti * 2 - tj), abs(ti - tj * 2)) > 4:
                continue
            similarity = melody_similarity(features[i]["cens"], features[j]["cens"])
            if similarity >= MELODY_TWIN:
                pairs.append((i, j, similarity))
                parent[root(i)] = root(j)

    ids = {}
    out = []
    for i in range(len(features)):
        members = [k for k in range(len(features)) if root(k) == root(i)]
        if len(members) < 2:
            out.append(-1)
        else:
            out.append(ids.setdefault(root(i), len(ids)))
    return out, pairs


def verdict(loud, music):
    if not loud["ok"]:
        return "rejected", loud["reason"]
    if loud["durationS"] < MIN_DURATION_S:
        return "rejected", "shorter than a minute"
    if loud["silence"] > SILENCE_REJECT:
        return "rejected", f"{round(loud['silence'] * 100)}% silence"
    if loud["jump"] > JUMP_REJECT_LU:
        return "rejected", f"sudden {round(loud['jump'])} LU jump"
    concerns = []
    if loud["silence"] > SILENCE_REVIEW:
        concerns.append(f"{round(loud['silence'] * 100)}% silence")
    if loud["jump"] > JUMP_REVIEW_LU:
        concerns.append(f"{round(loud['jump'])} LU jump in volume")
    if music and music["vocal"] > VOCAL_REVIEW:
        concerns.append("possible vocals")
    if concerns:
        return "review", ", ".join(concerns)
    return "accepted", ""


# ---------------------------------------------------------------- curate


def download(track, folder):
    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, track["key"].split(":", 1)[1].replace("/", "__") + ".mp3")
    if os.path.exists(path) and os.path.getsize(path) > 100_000:
        return path, False
    data = fetch(track["url"])
    with open(path + ".part", "wb") as handle:
        handle.write(data)
    os.replace(path + ".part", path)
    return path, True


def candidates(tracks, per_album_extra_from):
    """One track from every album, from the third track on where there is one (openers
    are often intros), plus a second from the largest albums."""
    by_album = {}
    for track in tracks:
        by_album.setdefault(track["albumSlug"], []).append(track)
    chosen = []
    largest = sorted(by_album, key=lambda a: -len(by_album[a]))[:per_album_extra_from]
    for album, items in by_album.items():
        picks = [min(2, len(items) - 1)]
        if album in largest and len(items) >= 8:
            picks.append(len(items) * 2 // 3)
        for index in picks:
            chosen.append(items[index])
    return chosen


def curate(args):
    tracks = parse_listing(fetch(LISTING).decode("utf-8"))
    pool = candidates(tracks, args.extra)
    print(f"listing: {len(tracks)} tracks; analysing {len(pool)} candidates", file=sys.stderr)

    measured = []
    started = time.time()
    for number, track in enumerate(pool, 1):
        path, fetched = download(track, args.cache)
        if fetched:
            time.sleep(POLITENESS_S)
        loud = ffmpeg_loudness(path)
        music = music_features(path) if loud["ok"] else None
        state, reason = verdict(loud, music)
        row = dict(track, loud=loud, music=music, status=state, reason=reason, path=path)
        measured.append(row)
        print(f"[{number}/{len(pool)}] {state:8} {track['album']} / {track['title']}"
              f"  lufs={loud.get('lufs')} bpm={music and music['bpm']} energy={music and music['energy']}"
              f" vocal={music and music['vocal']} {reason}", file=sys.stderr)

    usable = [m for m in measured if m["status"] == "accepted"]
    cluster_ids, pairs = clusters([m["music"] for m in usable])
    for row, cluster in zip(usable, cluster_ids):
        row["cluster"] = cluster

    # One per melody cluster, then the rest by a balance of quality and calm: the
    # starter is for focus, so the most energetic candidates go first.
    seen_clusters = set()
    ranked = []
    for row in sorted(usable, key=lambda r: r["music"]["energy"]):
        if row["cluster"] >= 0:
            if row["cluster"] in seen_clusters:
                row["status"], row["reason"] = "rejected", "melody twin of another starter track"
                continue
            seen_clusters.add(row["cluster"])
        ranked.append(row)
    final = ranked[: args.count]

    report = {
        "candidates": len(measured),
        "accepted": len(usable),
        "rejected": [(m["album"], m["title"], m["reason"]) for m in measured if m["status"] == "rejected"],
        "review": [(m["album"], m["title"], m["reason"]) for m in measured if m["status"] == "review"],
        "melodyTwins": [(usable[i]["title"], usable[j]["title"], round(s, 3)) for i, j, s in pairs],
        "chosen": len(final),
        "albums": len({r["albumSlug"] for r in final}),
        "minutes": round(sum(r["loud"]["durationS"] for r in final) / 60, 1),
        "seconds": round(time.time() - started, 1),
    }

    starter = {
        "source": "freelofi",
        "licence": LICENCE,
        "licenceUrl": LICENCE_URL,
        "attribution": CREDIT,
        "curated": time.strftime("%Y-%m-%d"),
        "note": "Chosen by tools/radio-analysis/analyse.py curate; measurements are from that run.",
        "tracks": [{
            "key": r["key"], "url": r["url"], "title": r["title"], "artist": r["artist"],
            "album": r["album"], "sourcePage": r["sourcePage"],
            "durationMs": int(r["loud"]["durationS"] * 1000),
            "lufs": r["loud"]["lufs"], "bpm": r["music"]["bpm"], "energy": r["music"]["energy"],
            "vocal": r["music"]["vocal"], "cluster": -1,
        } for r in sorted(final, key=lambda r: r["key"])],
    }

    with open(args.out, "w") as handle:
        json.dump(starter, handle, indent="\t", ensure_ascii=False)
        handle.write("\n")

    print(json.dumps(report, indent=2, ensure_ascii=False))


# ---------------------------------------------------------------- library


def library(args):
    database = sqlite3.connect(args.db)
    rows = database.execute(
        "SELECT id, title, file FROM tracks WHERE file IS NOT NULL AND file != ''"
        " AND status = 'accepted' AND (bpm <= 0 OR energy < 0)").fetchall()
    print(f"{len(rows)} cached tracks without music analysis", file=sys.stderr)

    for track_id, title, path in rows:
        if not os.path.exists(path):
            continue
        music = music_features(path)
        status = "review" if music["vocal"] > VOCAL_REVIEW else None
        database.execute("UPDATE tracks SET bpm = ?, energy = ?, vocal = ? WHERE id = ?",
                         (music["bpm"], music["energy"], music["vocal"], track_id))
        if status:
            database.execute("UPDATE tracks SET status = 'review', reason = 'possible vocals' WHERE id = ?",
                             (track_id,))
        database.commit()
        print(f"{title}: {music['bpm']} bpm, energy {music['energy']}, vocal {music['vocal']}", file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="mode", required=True)

    c = sub.add_parser("curate")
    c.add_argument("--out", required=True)
    c.add_argument("--cache", required=True)
    c.add_argument("--count", type=int, default=40)
    c.add_argument("--extra", type=int, default=12, help="albums that give a second candidate")

    l = sub.add_parser("library")
    l.add_argument("--db", default=os.path.expanduser("~/.local/share/elhiba/pomodoro/radio/library.sqlite"))

    args = parser.parse_args()
    curate(args) if args.mode == "curate" else library(args)


if __name__ == "__main__":
    main()
