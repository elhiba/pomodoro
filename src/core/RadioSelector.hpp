#ifndef RADIO_SELECTOR_HPP
#define RADIO_SELECTOR_HPP

#include <QRandomGenerator>
#include <QString>
#include <QVector>

// The Focus Radio's anti-repetition engine: given the library, what has been played and
// the profile wanted, choose the next track. A pure function of its arguments -- no
// files, no clock of its own, no randomness it was not handed -- so the simulator and
// the tests can drive it through a month of listening in a fraction of a second, and
// a restart cannot change what it decides.
//
// It is not a shuffle. Every candidate is scored on novelty, quality, the listener's
// taste and how well it fits the mood, then penalised for how recently it, its artist,
// its album and its melody cluster were heard. Hard rules keep the obvious repeats out
// altogether; when the pool is too small for them, they are relaxed one step at a time
// and the step taken is reported, so the shortfall is visible rather than silent.
//
// The final choice is a weighted draw among the best few rather than the single best.
// A fixed order is itself a pattern the ear learns.

struct RadioTrack
{
	qint64	id = 0;
	QString	artist;
	QString	album;
	QString	title;
	int		durationSec = 180;

	// 0..1, or negative when not measured.
	double	energy = -1.0;
	double	bpm = 0.0;
	double	quality = 0.7;

	// Tracks whose melodies were judged alike share a cluster; -1 is a cluster of one.
	int		cluster = -1;

	// The track's place in the listener's taste, -1 (disliked) to 1 (loved).
	double	preference = 0.0;

	int		plays = 0;
	qint64	lastPlayed = 0;

	// Ready to play without the network.
	bool	cached = false;
};

struct RadioPlay
{
	qint64	trackId = 0;
	qint64	at = 0;
};

struct RadioProfile
{
	QString	key = QStringLiteral("deep");

	// The energy the profile wants, 0..1, and the tempo range. A track outside the
	// range loses mood fit in proportion to how far out it is.
	double	energyLow = 0.0;
	double	energyHigh = 1.0;
	double	bpmLow = 0.0;
	double	bpmHigh = 300.0;

	// The share of picks that must come from tracks heard at most once, so the taste
	// the radio learns cannot close into a bubble.
	double	explore = 0.25;

	static RadioProfile	forKey(const QString &key);
};

struct RadioPick
{
	// Index into the candidate vector, or -1 when nothing at all can play.
	int		index = -1;

	// 0 when every rule held. Each step up is one rule given up; see relaxStepName().
	int		relaxLevel = 0;
	double	score = 0.0;
	bool	exploring = false;
};

class RadioSelector
{
	public:
		struct Options
		{
			bool	online = true;

			// How much weight each signal carries. Exposed for the simulator.
			double	novelty = 1.4;
			double	quality = 0.5;
			double	preference = 0.9;
			double	mood = 0.7;
			double	recency = 2.0;
			double	uncachedPenalty = 0.15;

			// Softmax temperature over the shortlist, and the shortlist's length.
			double	temperature = 0.12;
			int		shortlist = 8;
		};

		// tracks is the whole eligible library (hidden, rejected and duplicate tracks
		// already removed by the caller); history is every play, oldest first.
		static RadioPick	pick(const QVector<RadioTrack> &tracks, const QVector<RadioPlay> &history,
								const RadioProfile &profile, qint64 now, QRandomGenerator &random,
								const Options &options);

		static RadioPick	pick(const QVector<RadioTrack> &tracks, const QVector<RadioPlay> &history,
								const RadioProfile &profile, qint64 now, QRandomGenerator &random);

		static QString	relaxStepName(int level);

		// How far into the past a play still counts against a track, in hours: half the
		// playing time of the whole pool. A small pool relaxes by itself; a large one
		// holds tracks back for days.
		static double	recencyHalfLifeHours(const QVector<RadioTrack> &tracks);

		static double	moodFit(const RadioTrack &track, const RadioProfile &profile);

		static constexpr int	MaximumRelaxLevel = 5;
};

#endif
