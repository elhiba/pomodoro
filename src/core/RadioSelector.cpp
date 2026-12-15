#include "RadioSelector.hpp"

#include <QHash>

#include <algorithm>
#include <climits>
#include <cmath>

namespace
{
	// The profiles behind the mood chips. Energy is 0..1 from the analysis; the tempo
	// bands are wide on purpose, since lo-fi sits in a narrow range to begin with and
	// a band too tight would leave half the library unfit for any mood.
	struct ProfileRow
	{
		const char	*key;
		double		energyLow;
		double		energyHigh;
		double		bpmLow;
		double		bpmHigh;
		double		explore;
	};

	const ProfileRow	Profiles[] = {
		{ "deep",        0.10, 0.50,  60,  95, 0.25 },
		{ "programming", 0.25, 0.65,  70, 100, 0.25 },
		{ "studying",    0.05, 0.45,  55,  90, 0.20 },
		{ "creative",    0.30, 0.80,  70, 115, 0.35 },
		{ "shortBreak",  0.35, 0.85,  75, 120, 0.30 },
		{ "longBreak",   0.20, 0.70,  60, 110, 0.35 },
		{ "night",       0.00, 0.40,  50,  85, 0.20 },
	};

	// How far into the recent history each rule looks, in plays, and the share of
	// the pool beyond which a single artist or album is exempt from its hard rule
	// (otherwise a pool that is mostly one artist could not play that artist twice in
	// a row, and would burn through everyone else to obey).
	constexpr double	TrackWindowShare = 0.6;
	constexpr int		ClusterWindow = 20;
	constexpr int		ArtistLookback = 10;
	constexpr int		AlbumLookback = 15;
	constexpr double	ArtistExemptShare = 0.5;
	constexpr double	AlbumExemptShare = 0.34;

	struct Windows
	{
		int		track = 0;
		int		artist = 0;
		int		album = 0;
		int		cluster = 0;
	};

	Windows	windowsFor(int level, int poolSize)
	{
		// At least the last track is always held back until the final level, so a pool of
		// one reports that it had to give up every rule to play it again.
		int		track = qMax(1, int(poolSize * TrackWindowShare));

		switch (level)
		{
			case 0:
				return { track, 1, 2, ClusterWindow };
			case 1:
				return { track, 1, 1, 0 };
			case 2:
				return { qMax(1, track / 2), 1, 0, 0 };
			case 3:
				return { qMin(track, 3), 0, 0, 0 };
			case 4:
				return { 1, 0, 0, 0 };
			default:
				return { 0, 0, 0, 0 };
		}
	}

	double	bandFit(double value, double low, double high, double scale)
	{
		if (value >= low && value <= high)
			return 1.0;

		double	distance = value < low ? low - value : value - high;

		return qMax(0.0, 1.0 - distance / scale);
	}
}

RadioProfile	RadioProfile::forKey(const QString &key)
{
	for (const ProfileRow &row : Profiles)
	{
		if (key == QLatin1String(row.key))
		{
			RadioProfile	profile;

			profile.key = key;
			profile.energyLow = row.energyLow;
			profile.energyHigh = row.energyHigh;
			profile.bpmLow = row.bpmLow;
			profile.bpmHigh = row.bpmHigh;
			profile.explore = row.explore;

			return profile;
		}
	}

	return forKey(QStringLiteral("deep"));
}

QString	RadioSelector::relaxStepName(int level)
{
	switch (level)
	{
		case 0:
			return QStringLiteral("all rules held");
		case 1:
			return QStringLiteral("similar melodies allowed");
		case 2:
			return QStringLiteral("shorter repeat window");
		case 3:
			return QStringLiteral("only the last few tracks held back");
		case 4:
			return QStringLiteral("only the last track held back");
		default:
			return QStringLiteral("anything goes");
	}
}

double	RadioSelector::recencyHalfLifeHours(const QVector<RadioTrack> &tracks)
{
	double	seconds = 0.0;

	for (const RadioTrack &track : tracks)
		seconds += track.durationSec;

	return qMax(0.5, seconds / 3600.0 * 0.5);
}

double	RadioSelector::moodFit(const RadioTrack &track, const RadioProfile &profile)
{
	double	total = 0.0;
	int		known = 0;

	if (track.energy >= 0.0)
	{
		total += bandFit(track.energy, profile.energyLow, profile.energyHigh, 0.35);
		known++;
	}

	if (track.bpm > 0.0)
	{
		// Beat trackers often report half or double the felt tempo; whichever of the
		// three lands closest to the band is the one that counts.
		double	best = 0.0;

		for (double factor : { 1.0, 0.5, 2.0 })
			best = qMax(best, bandFit(track.bpm * factor, profile.bpmLow, profile.bpmHigh, 25.0));

		total += best;
		known++;
	}

	// Unmeasured is neither a good nor a bad fit.
	return known > 0 ? total / known : 0.6;
}

RadioPick	RadioSelector::pick(const QVector<RadioTrack> &tracks, const QVector<RadioPlay> &history,
				const RadioProfile &profile, qint64 now, QRandomGenerator &random)
{
	return pick(tracks, history, profile, now, random, Options());
}

RadioPick	RadioSelector::pick(const QVector<RadioTrack> &tracks, const QVector<RadioPlay> &history,
				const RadioProfile &profile, qint64 now, QRandomGenerator &random, const Options &options)
{
	RadioPick	result;

	// What can be played at all: everything online, only what is on disk offline.
	QVector<int>	playable;

	playable.reserve(tracks.size());

	for (int index = 0; index < tracks.size(); index++)
	{
		if (options.online || tracks[index].cached)
			playable.append(index);
	}

	if (playable.isEmpty())
		return result;

	int	poolSize = playable.size();

	QHash<qint64, int>	byId;

	byId.reserve(tracks.size());

	for (int index = 0; index < tracks.size(); index++)
		byId.insert(tracks[index].id, index);

	// The shares that decide whether an artist or album is too big for its hard rule,
	// and that set how often each is expected to turn up.
	QHash<QString, int>	artistCount;
	QHash<QString, int>	albumCount;
	int					minimumPlays = INT_MAX;

	for (int index : std::as_const(playable))
	{
		artistCount[tracks[index].artist]++;
		albumCount[tracks[index].artist + QChar(0x1f) + tracks[index].album]++;
		minimumPlays = qMin(minimumPlays, tracks[index].plays);
	}

	// How many plays back each track, artist, album and cluster was last heard. Only
	// the stretch any rule or penalty looks at is walked.
	int	lookback = qMax(qMax(int(poolSize * TrackWindowShare), ClusterWindow), AlbumLookback) + 1;

	QHash<qint64, int>	trackAgo;
	QHash<QString, int>	artistAgo;
	QHash<QString, int>	albumAgo;
	QHash<int, int>		clusterAgo;
	QHash<QString, int>	artistRecent;
	QHash<QString, int>	albumRecent;

	for (int ago = 1; ago <= lookback && ago <= history.size(); ago++)
	{
		const RadioPlay	&play = history[history.size() - ago];
		int				index = byId.value(play.trackId, -1);

		if (!trackAgo.contains(play.trackId))
			trackAgo.insert(play.trackId, ago);

		if (index < 0)
			continue;

		const RadioTrack	&track = tracks[index];
		QString				albumKey = track.artist + QChar(0x1f) + track.album;

		if (!artistAgo.contains(track.artist))
			artistAgo.insert(track.artist, ago);

		if (!albumAgo.contains(albumKey))
			albumAgo.insert(albumKey, ago);

		if (track.cluster >= 0 && !clusterAgo.contains(track.cluster))
			clusterAgo.insert(track.cluster, ago);

		if (ago <= ArtistLookback)
			artistRecent[track.artist]++;

		if (ago <= AlbumLookback)
			albumRecent[albumKey]++;
	}

	// One draw decides whether this pick explores: taste is set aside and novelty
	// counts double, so the radio keeps reaching past what it already knows is liked.
	bool	exploring = random.generateDouble() < profile.explore;

	double	halfLife = recencyHalfLifeHours(tracks);

	QVector<double>	scores(tracks.size(), 0.0);

	for (int index : std::as_const(playable))
	{
		const RadioTrack	&track = tracks[index];
		QString				albumKey = track.artist + QChar(0x1f) + track.album;

		// Novelty relative to the least-played track, so that after a month, when
		// everything has been heard, it still pulls towards the least heard.
		double	novelty = double(minimumPlays + 1) / double(track.plays + 1);

		double	recency = 0.0;

		if (track.lastPlayed > 0)
		{
			double	hours = qMax(0.0, double(now - track.lastPlayed) / 3600.0);

			recency = std::exp(-hours / halfLife * 0.69314718055994531);
		}

		// Recent appearances beyond what the artist's and album's share of the pool
		// would predict.
		double	artistExpected = double(artistCount.value(track.artist)) / poolSize * ArtistLookback;
		double	albumExpected = double(albumCount.value(albumKey)) / poolSize * AlbumLookback;
		double	artistExcess = qMax(0.0, artistRecent.value(track.artist) - artistExpected);
		double	albumExcess = qMax(0.0, albumRecent.value(albumKey) - albumExpected);

		double	score = options.novelty * novelty * (exploring ? 2.0 : 1.0)
			+ options.quality * track.quality
			+ options.preference * track.preference * (exploring ? 0.0 : 1.0)
			+ options.mood * moodFit(track, profile)
			- options.recency * recency
			- 0.4 * artistExcess
			- 0.3 * albumExcess;

		if (!track.cached)
			score -= options.uncachedPenalty;

		scores[index] = score;
	}

	// The strictest level at which anything survives.
	QVector<int>	survivors;

	for (int level = 0; level <= MaximumRelaxLevel; level++)
	{
		Windows	windows = windowsFor(level, poolSize);

		survivors.clear();

		for (int index : std::as_const(playable))
		{
			const RadioTrack	&track = tracks[index];
			QString				albumKey = track.artist + QChar(0x1f) + track.album;
			int					ago;

			ago = trackAgo.value(track.id, INT_MAX);

			if (ago <= windows.track)
				continue;

			ago = artistAgo.value(track.artist, INT_MAX);

			if (ago <= windows.artist
				&& double(artistCount.value(track.artist)) / poolSize < ArtistExemptShare)
			{
				continue;
			}

			ago = albumAgo.value(albumKey, INT_MAX);

			if (ago <= windows.album && double(albumCount.value(albumKey)) / poolSize < AlbumExemptShare)
				continue;

			if (track.cluster >= 0 && clusterAgo.value(track.cluster, INT_MAX) <= windows.cluster)
				continue;

			survivors.append(index);
		}

		if (!survivors.isEmpty())
		{
			result.relaxLevel = level;
			break;
		}
	}

	if (survivors.isEmpty())
		return result;

	std::sort(survivors.begin(), survivors.end(), [&scores](int a, int b)
	{
		return scores[a] > scores[b];
	});

	int	shortlist = qMin(int(survivors.size()), qMax(1, options.shortlist));

	// Softmax over the shortlist, relative to its best score so the exponent cannot
	// overflow whatever the weights are.
	QVector<double>	weights(shortlist);
	double			total = 0.0;
	double			best = scores[survivors.first()];

	for (int rank = 0; rank < shortlist; rank++)
	{
		weights[rank] = std::exp((scores[survivors[rank]] - best) / qMax(0.001, options.temperature));
		total += weights[rank];
	}

	double	draw = random.generateDouble() * total;
	int		chosen = shortlist - 1;

	for (int rank = 0; rank < shortlist; rank++)
	{
		draw -= weights[rank];

		if (draw <= 0.0)
		{
			chosen = rank;
			break;
		}
	}

	result.index = survivors[chosen];
	result.score = scores[result.index];
	result.exploring = exploring;

	return result;
}
