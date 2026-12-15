# Focus Radio — architecture plan (draft for approval)

Status: **checkpoint 1 built** (2026-12-15). The plan was approved with the recommended
answers: Qt6::Sql added, AI-generated tracks excluded, a 40-track starter set, and a Python
venv for analysis. Measured results are in [SIMULATION.md](SIMULATION.md); what was built,
and where it differs from this plan, is in section 9.

## 1. What exists and what is reused

- `MusicPlayer` (singleton) already owns three sources — stream URL, YouTube (yt-dlp),
  Spotify (go-librespot) — with retry, watchdog, ducking, output-device following, cover
  art and the platform `MediaControls` bridge (MPRIS on Linux). **Kept as is.**
- `SourceTabs.qml` has three tabs: radio list, YouTube, Spotify. The existing station
  list (Zeno, laut.fm, Hunter.FM) stays.
- Focus Radio is a **fourth source kind** (`MusicPlayer::SourceKind::FocusRadio`) and a
  fourth tab. `MusicPlayer` hands playback to a new `FocusRadio` object the same way it
  hands Spotify to `SpotifyClient`, so MPRIS, ducking, the title-bar play button, the
  tray and Discord presence all work without changes of their own.

## 2. Sources — findings and decisions

| Source | Tracks | Licence | Human? | How we get it | Verdict |
|---|---|---|---|---|---|
| freelofi.com (Purrple Cat) | 366 | CC BY 4.0, credit "Music by Purrple Cat (purrplecat.com)" | yes (itch tags it "No AI") | Official M3U8 of all 366 with direct MP3 URLs; `robots.txt` allows all | **Primary source.** Automated, on-demand. |
| purrplecat.itch.io | 26 albums, same artist | CC BY 4.0 | yes | per-track JS downloads | Same catalogue as freelofi → used only through freelofi; duplicates caught by fingerprint. |
| FMA — HoliznaCC0 | 742 tracks, ~60+ lo-fi confirmed | CC0 1.0 | yes | Download needs a login; **FMA Terms 6(e) forbid automated requests / data mining, 6(d) forbid deep-linking audio** | **Manual import only**: you download album zips in the browser, the app imports the folder. No scraper. |
| OpenGameArt — Holizna "Lo-Fi and Chill" + "Chill Beats" | 3 zips ~90 MB each + more | CC0 | yes | Zip downloads (site returned 403 to automated fetch) | **Manual import**, same folder importer. |
| btahir/open-lofi | 166 | CC0 | **no — generated with Suno v5** per its README | GitHub release zip + `catalog.json` | **Excluded by default** (you asked for real independent artists). Can be an opt-in adapter later. |
| FMA dataset (mdeff/fma) | 106k | per-artist | — | research dataset, 2017 | Not used. Stale, and for research only. |

Deviation from your list, and why: freelofi becomes the only *automated* source at the
start, because it is the only one that publishes a machine-readable, crawl-permitted
listing. FMA and OpenGameArt are reached through a **local-folder adapter** — that respects
FMA's terms instead of scraping around them. Growth past ~1,000 needs more permitted
sources (candidates to research in the expansion phase: Jamendo's official API — free key,
CC-licensed; ccMixter's API; Internet Archive's `netlabels` collections via its official
advancedsearch API; Freesound for ambience). Each becomes one more adapter.

Licence handling: every track row stores `licence`, `licenceUrl`, `attribution`,
`sourceUrl`, `sourceAdapter`, `fetchedAt`. Anything not CC0 / CC BY / CC BY-SA is
rejected at ingestion (NC/ND are rejected too — they carry restrictions we cannot verify
the app honours). Attribution is shown in the UI for the current track and in a full
credits list. freelofi's page adds "not for streaming releases" — that targets
re-uploading to Spotify etc., not playing inside an app, so it does not affect us; noted
in the source record anyway. Audio is **never committed to the repo**; it is fetched into
the user's cache.

## 3. Components

All logic in `src/core/radio/`, QObject + `QML_ELEMENT`, no UI includes, testable headless.

| Class | Job |
|---|---|
| `TrackLibrary` | SQLite DB: tracks, sources, licences, analysis results, fingerprints, duplicate clusters, play events, feedback. |
| `TrackSelector` | **Pure function** of (library snapshot, history, profile, rng) → next track + reason. No I/O. The anti-repetition engine. |
| `ListeningHistory` | Append-only play events (started, completed %, skipped, liked, disliked, hidden), persisted immediately. |
| `RadioProfiles` | Deep work, programming, studying, creative, short break, long break, night: target energy/BPM ranges, vocal tolerance, piano/ambient weight. Driven by `PomodoroTimer.mode` + time of day + user choice. |
| `FocusRadio` | Playback: two `QMediaPlayer`s for crossfade and preload, ReplayGain-style gain from stored LUFS, resume position, failure → skip to next and mark track. |
| `AmbienceMixer` | Separate looping layers (rain, café …) with their own volumes. Phase 2 — needs licensed CC0 loops first. |
| `SourceAdapter` (interface) + `FreeLofiAdapter`, `LocalFolderAdapter` | Discovery: list candidates with metadata + licence. |
| `DownloadQueue` | Rate-limited (1 concurrent, ≥2 s between requests per host), resumable via HTTP `Range`, retries with backoff, cache size limit, LRU eviction that never evicts favourites/offline-pinned. |
| `AnalysisRunner` | Runs the analysis tool on newly downloaded files at idle, low priority (`nice`), one at a time. |

### Analysis pipeline (offline, separate from playback)

- **ffmpeg only, no admin rights needed** — the installed ffmpeg already has `ebur128`
  (LUFS + loudness range), `astats` (peak, crest factor, DC, clipping), `silencedetect`, and
  the **`chromaprint` muxer** (acoustic fingerprint — no `fpcalc` install required).
- **Python venv** at `tools/radio-analysis/.venv` with `librosa` + `numpy` for BPM, spectral
  energy, a harmonic/percussive split, a vocal-presence heuristic and a chroma "melody
  signature" for near-duplicate detection. Used for curation of the catalogue and for
  imports on this machine.
- The app itself must not require Python at runtime (the AppImage would not carry it), so:
  the **catalogue metadata** (analysis results, fingerprints) is produced by the tool and
  stored in the DB; on a machine without the venv, the app runs the ffmpeg-only subset
  (loudness, silence, fingerprint, corruption) and leaves BPM/vocals as "unknown".
- Outcomes: `accepted`, `rejected` (corrupt, too short <60 s, >15 dB sudden jumps, >20 %
  silence, clipping, vocals over threshold for focus profiles), `review` (borderline).
  Rejected files are deleted from the cache but their row stays, so they are never
  re-downloaded.
- Duplicates: identical fingerprint → same recording (one row kept, aliases recorded);
  chroma-signature similarity over threshold → same **similarity cluster**, which the
  selector treats like "same melody".

### Anti-repetition selector

For each candidate (accepted, not hidden, downloadable or cached):

```
score = w_n·novelty + w_q·quality + w_p·preference + w_m·moodFit
        − recencyPenalty(track) − artistPenalty − albumPenalty − clusterPenalty
```

- `novelty`: 1 for never played, decaying with play count.
- `recencyPenalty`: exponential, half-life scaled to the pool's playable hours, so a small
  pool relaxes automatically and a big one enforces long gaps.
- Hard rules, relaxed in order only when no candidate survives: not played in the last
  *N* tracks (N ≈ 60 % of pool), artist not in last *k*, album not in last *m*, cluster
  not in last *c*. The relaxation step is recorded so the simulation can report it.
- Pick by weighted random among the top candidates (softmax with temperature), not argmax
  — deterministic order is itself a pattern the ear learns.
- Exploration budget: ≥ 25 % of picks come from tracks with ≤ 1 play, to avoid a
  recommendation bubble around likes.
- "Replay" from history bypasses all of this explicitly.
- History lives in SQLite, so restarts change nothing.

### Pomodoro integration

`Main.qml` already knows `timer.mode`. On a focus→break change the radio does **not**
cut: the current track finishes (or crossfades out if > 90 s remain), and the *next*
pick uses the break profile. Profiles change weights only, not the history.

## 4. Storage

- DB: `~/.local/share/elhiba/pomodoro/radio/library.sqlite` (beside `sessions.json`).
- Audio cache: `~/.cache/elhiba/pomodoro/radio/`, default limit 2 GB (~450 tracks),
  configurable. Downloads happen ahead of need: keep ~10 upcoming tracks cached plus
  favourites; optional "make whole library offline".
- At install: **nothing** downloaded. The freelofi listing (~30 KB) is fetched on first use.

## 5. UI (respecting the existing design)

A Focus Radio tab in the existing music panel: current track / artist / licence credit,
like · dislike · hide, prev · play · next, mood/profile chips, music volume (existing
slider), ambience mixer (phase 2), history list with replay, and a small stats strip
(unique tracks heard, hours, new this week, % of library explored). Library/cache
management and full credits in the settings drawer under the existing MUSIC section.
Same glass panels, fonts and colours.

## 6. Testing — numbers, not claims

- `tests/tst_trackselector.cpp` (QTest, CTest): unit tests for each rule and each relaxation.
- `tools/radiosim` (C++ CLI built from `src/core/radio` sources): simulates 8 h, 24 h,
  7 days × 10 h, 30 days × 10 h with realistic skip/like behaviour, over pools of 60, 366,
  1,000 and 5,000 tracks. Reports: repeat count, median/min gap between repeats (hours),
  distinct artists per hour, coverage %, cluster repeats, relaxations, picks/sec, RSS.
- Fault tests: restart mid-run (history survives), source down, download killed mid-file
  (resumes), corrupt file (rejected, skipped), pool exhausted (graceful relaxation).
- Results written to `docs/focus-radio/SIMULATION.md`.

## 7. Phasing

1. **Checkpoint 1 (this request):** library + selector + history + freelofi adapter +
   download queue + ffmpeg analysis + playback with crossfade/normalisation + UI tab +
   simulation report, with a **starter set of ~40 tracks** cached on demand (~200 MB),
   chosen across albums for variety. You listen and review.
2. Local-folder importer for your FMA / OpenGameArt Holizna downloads; librosa analysis.
3. Ambience layers (CC0 loops), more adapters (Jamendo / ccMixter / Internet Archive),
   scheduled discovery, discovery reports.

## 8. Decisions needed from you

1. **Add `Qt6::Sql` (SQLite)?** Already installed here (`libqt6sql6-sqlite`). CLAUDE.md says
   to ask before adding Qt modules. Thousands of tracks plus every play event with
   queries by artist/recency is what SQLite is for; JSON would mean rewriting a large file
   on every play. *Recommended: yes.*
2. **AI-generated tracks** (open-lofi, 166 CC0 Suno tracks): exclude (recommended), or
   allow as opt-in?
3. **Starter set:** ~40 Purrple Cat tracks from freelofi, fetched on first play. OK?
4. **Python venv** in `tools/radio-analysis/` with librosa — needed only for BPM/vocal
   analysis, not at app runtime. OK to create (≈ 300 MB on disk, outside the build)?

## 9. What checkpoint 1 built, and where it differs from the plan

| Piece | File | Notes |
|---|---|---|
| Selector | `src/core/RadioSelector.*` | As planned. Five relaxation levels; the artist and album hard rules exempt any artist or album that makes up more than 50% / 34% of the pool, so a one-artist catalogue still works. |
| Library | `src/core/RadioLibrary.*` | SQLite in WAL mode. Rows are never deleted: rejected, hidden and played tracks all keep their row. |
| Source adapter | `src/core/RadioSources.*` | freelofi only. Refuses the listing if its header stops stating CC BY 4.0. Licence allow-list: CC0, CC BY and CC BY-SA. NC and ND are refused. |
| Downloads | `src/core/RadioDownloads.*` | One at a time, at least 2 s apart. Resumes from `.part` with `Range`, retries 3 times, fails at once on 404/410 and on HTML served as 200. |
| Analysis (in app) | `src/core/RadioAnalyzer.*` | ffmpeg `ebur128` + `silencedetect` + `chromaprint`, run under `nice -n 15`. With no ffmpeg, tracks play unmeasured at a fixed 0.7 gain. |
| Analysis (offline) | `tools/radio-analysis/analyse.py` | librosa: tempo, energy, vocal estimate, chroma melody twins. `curate` builds `assets/radio/starter.json`; `library` writes results into the app's database. |
| Engine | `src/core/FocusRadio.*` | Two decks, equal-power crossfade, the next track prefetched as soon as one starts, plus a 3-track offline buffer, LUFS normalisation, resume within 12 h, a mood change crossfades early if over 150 s of the track remain. |
| Integration | `MusicPlayer` (`SourceKind::Focus`, source `"focus:"`) | Media keys/MPRIS, the title-bar button, ducking for the alarm and the tray all reuse MusicPlayer's existing paths. |
| Settings | `AppSettings.radioMood / radioCrossfade / radioCacheMb / radioScope` | |
| UI | `MusicPanel.qml` Focus view, `SourceTabs.qml` 4th tab | Why this track, like / not for me / never again, the licence credit, mood chips, stats tiles, library scope, crossfade, history with replay, credits. |

Added after checkpoint 1: **album artwork**. freelofi.com publishes one wide JPEG per album
(`/assets/og/<album>.jpg`, 1200×675, about 90 KB). It is fetched once per album into
`~/.cache/elhiba/pomodoro/radio/art/`, the next album's art ahead of time. It is shown as the
now-playing cover, as a banner in the Focus view, as history thumbnails and in the desktop's
media controls. The square covers beside it are WebP, which would need the qtimageformats
module the app does not ship. The art is Purrple Cat's, whose itch.io page puts all their
songs and drawings under CC BY 4.0.

Deviations:

- **The player never rejects a file.** A playback error sets the track aside for an hour.
  The analyzer has already decoded the whole file, so a player error usually means the
  machine (no sound device), not the track. This was found by running headless without
  audio: the first version rejected good tracks.
- **Volume normalisation only turns down.** `QAudioOutput` cannot go above 1.0, so tracks
  quieter than the −16 LUFS target are not boosted. 36 of the 40 starter tracks are louder
  than the target; the other four are 0.3–1.5 dB under it (−16.3 to −17.5 LUFS).
- **Not built yet** (phases 2 and 3 as planned): the local-folder importer for FMA and
  OpenGameArt downloads, ambience layers, more source adapters, scheduled discovery reports,
  a UI for the review queue, and an "all offline" button. With crossfade off, there is a
  short gap between tracks (no gapless API in QMediaPlayer).
