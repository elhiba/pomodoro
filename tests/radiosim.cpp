// Simulates weeks of Focus Radio listening against RadioSelector and reports how often
// anything repeats. Numbers, not impressions: this is what the anti-repetition claims in
// docs/focus-radio rest on.
//
//   radiosim                 every scenario, full report
//   radiosim --check         a short run that fails (exit 1) when a threshold is missed;
//                            this is what CTest runs
//   radiosim --catalog FILE  also simulate a real library, from an M3U8 with #EXTINF lines
//
// The listener follows a pomodoro day: 25 minute focus blocks, 5 minute breaks, a long
// break every fourth round, for a set number of hours a day. They skip some tracks, like
// a few, and dislike (hide) fewer.

#include "RadioSelector.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QTextStream>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>

namespace
{
	struct Catalog
	{
		QString				name;
		QVector<RadioTrack>	tracks;
	};

	struct Scenario
	{
		QString	name;
		int		days;
		double	hoursPerDay;
	};

	struct Report
	{
		QString	catalog;
		QString	scenario;
		int		poolSize = 0;
		int		plays = 0;
		double	listenedHours = 0.0;
		int		unique = 0;
		int		repeats = 0;
		int		repeatsWithin1h = 0;
		int		repeatsWithin8h = 0;
		double	minGapListeningHours = 0.0;
		double	medianGapListeningHours = 0.0;
		double	medianGapWallHours = 0.0;
		int		sameArtistInARow = 0;
		int		sameAlbumInARow = 0;
		int		clusterRepeatsWithin20 = 0;
		double	distinctArtistsPerHour = 0.0;
		int		maxPlaysOfOneTrack = 0;
		double	playCountSpread = 0.0;
		int		relaxed[RadioSelector::MaximumRelaxLevel + 1] = {};
		int		failures = 0;
		double	microsPerPick = 0.0;
	};

	// Durations drawn from the real freelofi listing: 68 to 273 seconds, median 166.
	int	lofiDuration(QRandomGenerator &random)
	{
		return 110 + int(random.bounded(120)) + int(random.bounded(40));
	}

	void	fillAnalysis(RadioTrack &track, QRandomGenerator &random)
	{
		track.energy = 0.15 + random.generateDouble() * 0.6;
		track.bpm = 65 + random.bounded(40);
		track.quality = 0.55 + random.generateDouble() * 0.4;
	}

	// Every album by one artist, like the freelofi catalogue today.
	Catalog	singleArtist(const QString &name, const QVector<int> &albumSizes, quint32 seed)
	{
		Catalog				catalog;
		QRandomGenerator	random(seed);
		qint64				id = 1;

		catalog.name = name;

		for (int album = 0; album < albumSizes.size(); album++)
		{
			for (int number = 0; number < albumSizes[album]; number++)
			{
				RadioTrack	track;

				track.id = id++;
				track.artist = QStringLiteral("Purrple Cat");
				track.album = QStringLiteral("Album %1").arg(album);
				track.title = QStringLiteral("Track %1").arg(track.id);
				track.durationSec = lofiDuration(random);
				fillAnalysis(track, random);

				catalog.tracks.append(track);
			}
		}

		return catalog;
	}

	// Many artists of uneven size, the way a library grown from several sources looks:
	// a few prolific artists and a long tail. About one track in twenty shares a melody
	// cluster with one or two others.
	Catalog	manyArtists(const QString &name, int trackCount, int artistCount, quint32 seed)
	{
		Catalog				catalog;
		QRandomGenerator	random(seed);
		int					nextCluster = 0;

		catalog.name = name;

		for (int index = 0; index < trackCount; index++)
		{
			RadioTrack	track;

			// Squared draw: low artist numbers get far more tracks than high ones.
			double	draw = random.generateDouble();
			int		artist = int(draw * draw * artistCount);

			track.id = index + 1;
			track.artist = QStringLiteral("Artist %1").arg(artist);
			track.album = QStringLiteral("Album %1").arg(random.bounded(4));
			track.title = QStringLiteral("Track %1").arg(track.id);
			track.durationSec = lofiDuration(random);
			fillAnalysis(track, random);

			if (random.bounded(20) == 0 && index > 0)
			{
				track.cluster = nextCluster;

				// Its twin is an earlier track, possibly by another artist.
				RadioTrack	&twin = catalog.tracks[random.bounded(index)];

				if (twin.cluster < 0)
					twin.cluster = nextCluster;
				else
					track.cluster = twin.cluster;

				nextCluster++;
			}

			catalog.tracks.append(track);
		}

		return catalog;
	}

	Catalog	fromM3u(const QString &path)
	{
		Catalog	catalog;
		QFile	file(path);

		catalog.name = QStringLiteral("real:") + path.section(QLatin1Char('/'), -1);

		if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
			return catalog;

		QRandomGenerator			random(7);
		QRegularExpression			extinf(QStringLiteral("^#EXTINF:(\\d+),(.*?) - (.*)$"));
		RadioTrack					pending;
		bool						havePending = false;
		QTextStream					stream(&file);

		while (!stream.atEnd())
		{
			QString	line = stream.readLine().trimmed();
			auto	match = extinf.match(line);

			if (match.hasMatch())
			{
				pending = RadioTrack();
				pending.durationSec = match.captured(1).toInt();
				pending.artist = match.captured(2);
				pending.title = match.captured(3);
				havePending = true;
			}
			else if (havePending && line.startsWith(QLatin1String("http")))
			{
				pending.id = catalog.tracks.size() + 1;
				pending.album = line.section(QLatin1Char('/'), -2, -2);
				fillAnalysis(pending, random);
				catalog.tracks.append(pending);
				havePending = false;
			}
		}

		return catalog;
	}

	double	median(QVector<double> values)
	{
		if (values.isEmpty())
			return 0.0;

		std::sort(values.begin(), values.end());

		return values[values.size() / 2];
	}

	// Which profile the radio is on at a given minute of the listening day.
	QString	profileAt(double minuteOfDay)
	{
		// 25 + 5, three times, then 25 + 15: a 130 minute cycle.
		double	inCycle = std::fmod(minuteOfDay, 130.0);

		if (inCycle >= 115.0)
			return QStringLiteral("longBreak");

		if (std::fmod(inCycle, 30.0) < 25.0)
			return QStringLiteral("deep");

		return QStringLiteral("shortBreak");
	}

	Report	simulate(const Catalog &catalog, const Scenario &scenario, quint32 seed)
	{
		Report				report;
		QRandomGenerator	random(seed);
		QRandomGenerator	listener(seed ^ 0x5eedu);
		QVector<RadioTrack>	tracks = catalog.tracks;
		QVector<RadioPlay>	history;

		// When each track was last heard, on the wall clock and on the listening clock.
		QHash<qint64, qint64>	lastWall;
		QHash<qint64, double>	lastListening;
		QHash<qint64, int>		playCount;
		QHash<int, int>			lastClusterPlay;
		QVector<double>			gapsListening;
		QVector<double>			gapsWall;

		report.catalog = catalog.name;
		report.scenario = scenario.name;
		report.poolSize = tracks.size();

		// Day one starts at 09:00 on an arbitrary date.
		const qint64	start = 1767258000;
		double			listenedSeconds = 0.0;
		qint64			pickNanos = 0;
		QString			previousArtist;
		QString			previousAlbum;
		QSet<QString>	artistsThisHour;
		double			hourMark = 3600.0;
		QVector<int>	artistsPerHour;

		for (int day = 0; day < scenario.days; day++)
		{
			qint64	now = start + qint64(day) * 86400;
			double	dayEnd = scenario.hoursPerDay * 3600.0;
			double	inDay = 0.0;

			while (inDay < dayEnd)
			{
				RadioProfile	profile = RadioProfile::forKey(profileAt(inDay / 60.0));
				QElapsedTimer	clock;

				clock.start();

				RadioPick	pick = RadioSelector::pick(tracks, history, profile, now, random);

				pickNanos += clock.nsecsElapsed();

				if (pick.index < 0)
				{
					report.failures++;
					break;
				}

				report.relaxed[pick.relaxLevel]++;

				RadioTrack	&track = tracks[pick.index];

				// The listener: 8% skipped after about 20 seconds, the rest heard out.
				bool	skipped = listener.bounded(100) < 8;
				double	heard = skipped ? 20.0 : double(track.durationSec);

				if (lastWall.contains(track.id))
				{
					double	gapListening = (listenedSeconds - lastListening.value(track.id)) / 3600.0;
					double	gapWall = double(now - lastWall.value(track.id)) / 3600.0;

					report.repeats++;
					gapsListening.append(gapListening);
					gapsWall.append(gapWall);

					if (gapListening < 1.0)
						report.repeatsWithin1h++;

					if (gapListening < 8.0)
						report.repeatsWithin8h++;
				}

				if (track.artist == previousArtist)
					report.sameArtistInARow++;

				if (track.artist == previousArtist && track.album == previousAlbum)
					report.sameAlbumInARow++;

				if (track.cluster >= 0)
				{
					if (lastClusterPlay.contains(track.cluster)
						&& history.size() - lastClusterPlay.value(track.cluster) < 20
						&& history[lastClusterPlay.value(track.cluster)].trackId != track.id)
					{
						report.clusterRepeatsWithin20++;
					}

					lastClusterPlay.insert(track.cluster, history.size());
				}

				previousArtist = track.artist;
				previousAlbum = track.album;

				history.append({ track.id, now });
				lastWall.insert(track.id, now);
				lastListening.insert(track.id, listenedSeconds);
				playCount[track.id]++;

				track.plays++;
				track.lastPlayed = now;

				// What a skip, a like or a dislike does to taste, as FocusRadio does it.
				if (skipped)
					track.preference = qMax(-1.0, track.preference - 0.15);
				else if (listener.bounded(100) < 3)
					track.preference = 1.0;
				else
					track.preference = qMin(1.0, track.preference + 0.02);

				artistsThisHour.insert(track.artist);

				listenedSeconds += heard;
				inDay += heard;
				now += qint64(heard);

				if (listenedSeconds >= hourMark)
				{
					artistsPerHour.append(artistsThisHour.size());
					artistsThisHour.clear();
					hourMark += 3600.0;
				}

				// One dislike in a hundred plays hides the track for good.
				if (!skipped && listener.bounded(1000) < 5 && tracks.size() > 2)
				{
					tracks.remove(pick.index);
				}
			}
		}

		report.plays = history.size();
		report.listenedHours = listenedSeconds / 3600.0;
		report.unique = playCount.size();
		report.minGapListeningHours = gapsListening.isEmpty()
			? 0.0 : *std::min_element(gapsListening.begin(), gapsListening.end());
		report.medianGapListeningHours = median(gapsListening);
		report.medianGapWallHours = median(gapsWall);
		report.microsPerPick = report.plays > 0 ? pickNanos / 1000.0 / report.plays : 0.0;

		double	artistsSum = 0.0;

		for (int count : std::as_const(artistsPerHour))
			artistsSum += count;

		report.distinctArtistsPerHour = artistsPerHour.isEmpty() ? 0.0 : artistsSum / artistsPerHour.size();

		int	most = 0;
		int	least = INT_MAX;

		for (const RadioTrack &track : std::as_const(catalog.tracks))
		{
			int	count = playCount.value(track.id);

			most = qMax(most, count);
			least = qMin(least, count);
		}

		report.maxPlaysOfOneTrack = most;
		report.playCountSpread = most - least;

		return report;
	}

	void	print(const Report &r)
	{
		int	relaxedAny = 0;

		for (int level = 1; level <= RadioSelector::MaximumRelaxLevel; level++)
			relaxedAny += r.relaxed[level];

		std::printf("| %s | %s | %d | %d | %.1f | %d (%.0f%%) | %d | %d | %d | %.1f | %.1f | %.1f | %d | %d | %d | %.1f | %d | %.0f%% | %d | %.1f |\n",
			qPrintable(r.catalog), qPrintable(r.scenario), r.poolSize, r.plays, r.listenedHours,
			r.unique, 100.0 * r.unique / qMax(1, r.poolSize), r.repeats, r.repeatsWithin1h,
			r.repeatsWithin8h, r.minGapListeningHours, r.medianGapListeningHours, r.medianGapWallHours,
			r.sameArtistInARow, r.sameAlbumInARow, r.clusterRepeatsWithin20, r.distinctArtistsPerHour,
			r.maxPlaysOfOneTrack, 100.0 * relaxedAny / qMax(1, r.plays), r.failures, r.microsPerPick);
	}

	void	printHeader()
	{
		std::printf("| catalogue | run | pool | plays | hours | unique (coverage) | repeats | <1h | <8h "
			"| min gap h | median gap h | median gap wall h | same artist in a row | same album in a row "
			"| melody-twin within 20 | artists/hour | max plays of one track | picks relaxed | failures | µs/pick |\n");
		std::printf("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
	}

	long	peakRssKb()
	{
		QFile	status(QStringLiteral("/proc/self/status"));

		if (!status.open(QIODevice::ReadOnly | QIODevice::Text))
			return 0;

		for (const QByteArray &line : status.readAll().split('\n'))
		{
			if (line.startsWith("VmHWM:"))
				return line.mid(6).trimmed().split(' ').first().toLong();
		}

		return 0;
	}
}

int	main(int argc, char **argv)
{
	QCoreApplication	app(argc, argv);
	QStringList			args = app.arguments();
	bool				check = args.contains(QStringLiteral("--check"));

	// The freelofi catalogue's real album sizes.
	QVector<int>	freelofiAlbums = { 13, 14, 15, 13, 14, 6, 12, 13, 15, 14, 14, 11, 13, 10, 11, 1, 10, 10,
		10, 10, 11, 11, 10, 10, 10, 10, 10, 5, 1, 10, 10, 10, 7, 7, 8, 7 };

	QVector<Catalog>	catalogs = {
		singleArtist(QStringLiteral("starter 40"), { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 }, 1),
		singleArtist(QStringLiteral("freelofi 366"), freelofiAlbums, 2),
		manyArtists(QStringLiteral("mixed 1000"), 1000, 60, 3),
		manyArtists(QStringLiteral("mixed 5000"), 5000, 300, 4),
	};

	int	catalogIndex = args.indexOf(QStringLiteral("--catalog"));

	if (catalogIndex >= 0 && catalogIndex + 1 < args.size())
		catalogs.append(fromM3u(args[catalogIndex + 1]));

	QVector<Scenario>	scenarios = {
		{ QStringLiteral("8 h"), 1, 8.0 },
		{ QStringLiteral("24 h"), 1, 24.0 },
		{ QStringLiteral("7 d x 10 h"), 7, 10.0 },
		{ QStringLiteral("30 d x 10 h"), 30, 10.0 },
	};

	if (check)
	{
		// The thresholds the selector has to keep, on the 366 track pool over a week.
		Report	week = simulate(catalogs[1], scenarios[2], 11);
		Report	big = simulate(catalogs[3], scenarios[2], 12);
		bool	ok = true;

		printHeader();
		print(week);
		print(big);

		auto	expect = [&ok](bool condition, const char *what)
		{
			if (!condition)
			{
				std::printf("FAIL: %s\n", what);
				ok = false;
			}
		};

		// 366 tracks are about 17 hours of music: nothing may come back inside 8 hours.
		expect(week.repeatsWithin8h == 0, "366 pool: a repeat within 8 listening hours");
		expect(week.unique == week.poolSize, "366 pool: a week did not cover the whole pool");
		expect(week.failures == 0, "366 pool: a pick failed");
		expect(big.repeats == 0, "5000 pool: a repeat within a week of 10 hour days");
		expect(big.sameArtistInARow < big.plays / 50, "5000 pool: the same artist twice in a row too often");
		expect(big.clusterRepeatsWithin20 == 0, "5000 pool: melody twins within 20 tracks");
		expect(big.microsPerPick < 20000, "5000 pool: picking took over 20 ms");

		return ok ? 0 : 1;
	}

	printHeader();

	quint32	seed = 100;

	for (const Catalog &catalog : std::as_const(catalogs))
	{
		for (const Scenario &scenario : std::as_const(scenarios))
			print(simulate(catalog, scenario, seed++));
	}

	std::printf("\npeak memory of the whole simulation: %ld KB\n", peakRssKb());

	return 0;
}
