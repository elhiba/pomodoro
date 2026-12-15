# Focus Radio — measured results (checkpoint 1, 2026-12-15)

Everything below was produced by code in this repository and can be re-run:

```bash
cmake -S . -B build -DBUILD_TESTING=ON && cmake --build build
./build/tests/radiosim --catalog <freelofi m3u8>   # the table below (Release build for µs/pick)
cd build && ctest                                   # unit tests + radiosim --check thresholds
```

## 1. Long-run listening simulation (`tests/radiosim.cpp`)

The simulated listener follows a pomodoro day (25 min focus / 5 min break ×3, then a
15 min long break), skips 8% of tracks after ~20 s, likes ~3%, and hides ~0.5%.
"Hours" are listening hours. A **repeat** is any play of a track heard before. The gaps are
measured in listening hours (what the ear experiences) and in wall-clock hours.

| catalogue | run | pool | plays | unique (coverage) | repeats | repeats < 1 h | repeats < 8 h | min gap (h) | median gap (h) | median gap, wall (h) | same album twice in a row | melody twins within 20 tracks | artists / hour | most plays of one track | picks that relaxed a rule | failures | µs / pick |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| starter 40 | 8 h | 40 | 168 | 40 (100%) | 128 | 0 | 128 | 1.0 | 1.9 | 1.9 | 0 | 0 | 1.0 | 7 | 0% | 0 | 21 |
| starter 40 | 24 h | 40 | 494 | 40 (100%) | 454 | 0 | 454 | 1.1 | 2.0 | 2.0 | 0 | 0 | 1.0 | 17 | 0% | 0 | 21 |
| starter 40 | 7 d × 10 h | 40 | 1445 | 40 (100%) | 1405 | 8 | 1405 | 0.9 | 1.8 | 1.9 | 0 | 0 | 1.0 | 47 | 0% | 0 | 9 |
| starter 40 | 30 d × 10 h | 40 | 6340 | 40 (100%) | 6300 | 2553 | 6300 | 0.2 | 1.1 | 1.2 | 1 | 0 | 1.0 | 319 | 0% | 0 | 7 |
| freelofi 366 (real listing) | 8 h | 366 | 187 | 187 (51%) | **0** | 0 | 0 | — | — | — | 0 | 0 | 1.0 | 1 | 0% | 0 | 106 |
| freelofi 366 (real listing) | 24 h | 366 | 558 | 366 (100%) | 192 | 0 | **0** | 9.6 | 15.8 | 15.8 | 0 | 0 | 1.0 | 2 | 0% | 0 | 110 |
| freelofi 366 (real listing) | 7 d × 10 h | 366 | 1634 | 366 (100%) | 1268 | 0 | **0** | 8.9 | 15.7 | 32.7 | 2 | 0 | 1.0 | 7 | 0% | 0 | 108 |
| freelofi 366 (real listing) | 30 d × 10 h | 366 | 6973 | 366 (100%) | 6607 | 0 | **0** | 8.2 | 15.6 | 31.7 | 0 | 0 | 1.0 | 30 | 0% | 0 | 107 |
| synthetic 1,000 / 60 artists | 7 d × 10 h | 1000 | 1474 | 1000 (100%) | 474 | 0 | 0 | 27.9 | 47.4 | 116.9 | 1 | 0 | 17.8 | 3 | 0% | 0 | 265 |
| synthetic 1,000 / 60 artists | 30 d × 10 h | 1000 | 6227 | 1000 (100%) | 5227 | 0 | 0 | 27.9 | 49.6 | 119.5 | 2 | 0 | 17.6 | 11 | 0% | 0 | 266 |
| synthetic 5,000 / 300 artists | 7 d × 10 h | 5000 | 1431 | 1431 (29%) | **0** | 0 | 0 | — | — | — | 0 | 0 | 19.8 | 1 | 0% | 0 | 1461 |
| synthetic 5,000 / 300 artists | 30 d × 10 h | 5000 | 6191 | 5000 (100%) | 1191 | 0 | 0 | 145.2 | 246.1 | 593.1 | 0 | 0 | 19.9 | 3 | 0% | 0 | 1560 |

Simulator peak memory: 15.9 MB. Pick time grows linearly with the pool. At 5,000 tracks it
takes 1.5 ms per pick in a Release build (7.4 ms in Debug). The app makes one pick per track.

### What the numbers say

- **The selector is close to the best possible.** No order can keep a track away for longer
  than the pool's own length. The 366-track catalogue is about 17 listening hours (median
  track 166 s), and the median gap before a repeat is 15.6–18.4 listening hours. No track
  ever came back within 8 listening hours in any run over that pool, including 30 days at
  10 h a day. Coverage is even: after 30 days the most-played track had 30 plays against an
  average of 19.
- **The library size, not the algorithm, decides how fresh it feels.** At 10 h a day the
  freelofi catalogue comes round about every 1.6 days. That is better than a typical stream,
  but it is the limit the original complaint was about. A 1,000-track pool gives about
  2 days between hearings of the same track (wall median 117–120 h). 5,000 tracks give
  about 25 days (wall median 593 h, and **zero** repeats in the first week).
- **The 40-track starter is only for review.** It is 1.85 h of music, so repeats start after
  about 1 h, which the table shows plainly. It is deliberately small, as agreed, and should
  be expanded right after you've listened to it.
- **Artist diversity is 1.0/hour on freelofi because the whole catalogue is one artist,
  Purrple Cat.** The artist rules are in place and work: synthetic multi-artist pools average
  18–20 distinct artists per hour, and the same artist played twice in a row in at most
  2 of 6,000 plays. But this needs more sources to matter for you.
- Melody twins within 20 tracks: 0 in every run.
- No pick ever had to relax a rule in these pools, and there were no failures. Relaxation
  is exercised by the unit tests (pools of 1–2).

## 2. Real engine, end to end (silent, against freelofi.com)

A throwaway harness drove the real `FocusRadio` at volume 0 against a scratch library. Every
check passed:

| check | result |
|---|---|
| first track: listing → download → ffmpeg analysis → playing | **1.5 s** |
| skip moves to a different, already prefetched track | pass |
| natural end crossfades into the next track (3 s fade) | pass |
| entering a break switches the profile to `shortBreak` | pass |
| like is stored and pins the track | pass |
| **restart**: same track resumed mid-way (at 3.0 s, not 0), history kept, "Picking up where you left off" | pass |
| corrupt file in the cache → rejected as "corrupt or unreadable", deleted, another track plays | pass |
| **network gone** (all requests through a dead proxy) → 4 skips in a row all played from the 9 cached tracks | pass |

The same flow was then run in the **real app**, offscreen in an isolated profile with a
temporary QML probe (since removed). It fetched and played, skipped, switched profile on a
break, and resumed the same track at 11.5 s after a restart. No QML errors.

## 3. Resource use during playback (`FocusRadio`, 120 s soak, crossfades every ~20 s)

| measure | value |
|---|---|
| CPU, the radio's own process | **3.4% of one core** (two decoders during fades, the 250 ms tick) |
| resident memory | 151 MB (peak 236 MB), mostly Qt Multimedia's FFmpeg backend with two decks loaded |
| analysis | one niced `ffmpeg` per new track, ~1–2 s, in a child process (not included in the CPU above) |
| network | one ~5 MB download per new track, at least 2 s apart, plus one ~30 KB listing a day |
| disk, after the run above | 9 tracks, 34 MB |

The two players are only created when Focus Radio is first used, so people who never pick it
pay nothing.

## 4. Fingerprint calibration (duplicate detection)

Chromaprint fingerprints from ffmpeg, compared as the share of matching bits at the best
alignment, measured on the 48 real starter candidates:

| comparison | similarity |
|---|---|
| 1,128 pairs of different tracks | median 0.52, 99th percentile 0.566, **maximum 0.59** |
| same track re-encoded to Ogg q1 | 0.990–0.992 |
| same track trimmed by 0.4 s and re-encoded at 96 kbps | 0.964–0.967 |

The duplicate threshold of 0.85 sits well inside that gap.

## 5. Starter curation (`tools/radio-analysis/analyse.py curate`)

48 candidates spread across all 36 freelofi albums. All 48 decoded cleanly and passed the
loudness, silence and duration checks. One was held for review with a 12 LU volume jump
(Ice Palace / "Toasty"). Seven were left out as melody twins of another candidate (chroma
similarity ≥ 0.90). **40 tracks were chosen from 33 albums, 111.6 minutes in all**:

- Loudness: −17.5 to −11.4 LUFS (median −14.1), so normalisation to −16 LUFS changes levels by
  up to about 5 dB.
- Tempo: 65–172 bpm as detected (median 118; half-time doubling is common in lo-fi, and the
  mood fit allows for it).
- Energy: 0.27–0.60 (median 0.44).
- Vocal estimate: all at or below 0.05.

The melody-twin measure is a heuristic. It is chroma similarity over the middle minute, and
lo-fi shares a lot of chord vocabulary, so some of those seven may be false positives. That
is worth checking by ear (the list is in the curation report). Over-flagging only costs a
candidate's place in the starter; it never removes anything from the library.

## 6. Not yet measured

- Battery use on a laptop. The CPU figure above is the proxy.
- Real audible gaplessness. With crossfade off there is a short gap between tracks, because
  `QMediaPlayer` has no gapless API.
- Long soak in the real windowed app (hours). Run so far: minutes.
