#ifndef RADIO_LIBRARY_HPP
#define RADIO_LIBRARY_HPP

#include <QByteArray>
#include <QString>
#include <QVariantMap>
#include <QVector>

#include "RadioSelector.hpp"

// The Focus Radio's memory: every track it knows of, where it came from and under what
// licence, what the analysis made of it, and every play. One SQLite file, so the history
// survives restarts, and the anti-repetition engine starts each day where it left off.
//
// Rows are never deleted. A rejected track keeps its row so it is never fetched again; a
// hidden one keeps it so it stays hidden; a play keeps it so the history stays whole.
class RadioLibrary
{
	public:
		struct Entry
		{
			qint64		id = 0;
			QString		source;
			QString		sourceKey;
			QString		url;
			QString		title;
			QString		artist;
			QString		album;
			int			durationMs = 0;

			// The licence, its deed, the credit line it asks for, and the page the track
			// was found on: kept for as long as the row is.
			QString		licence;
			QString		licenceUrl;
			QString		attribution;
			QString		sourcePage;

			// new, accepted, review, rejected.
			QString		status = QStringLiteral("new");
			QString		reason;

			bool		enabled = false;
			bool		hidden = false;
			bool		pinned = false;
			int			liked = 0;

			// From the analysis. Zero or negative where nothing was measured.
			double		lufs = 0.0;
			double		peak = 0.0;
			double		bpm = 0.0;
			double		energy = -1.0;
			double		vocal = -1.0;
			double		quality = 0.7;
			int			cluster = -1;
			qint64		duplicateOf = 0;
			QByteArray	fingerprint;

			QString		file;
			qint64		fileBytes = 0;
			qint64		failedUntil = 0;

			// Aggregated from the plays.
			int			plays = 0;
			int			completions = 0;
			int			earlySkips = 0;
			qint64		lastPlayed = 0;
		};

		struct Play
		{
			qint64	id = 0;
			qint64	trackId = 0;
			qint64	at = 0;
			int		listenedMs = 0;
			QString	outcome;
			QString	profile;
		};

		struct Stats
		{
			int		known = 0;
			int		pool = 0;
			int		accepted = 0;
			int		rejected = 0;
			int		review = 0;
			int		cached = 0;
			qint64	cachedBytes = 0;
			int		uniqueHeard = 0;
			int		newThisWeek = 0;
			double	hoursListened = 0.0;
		};

		RadioLibrary();
		~RadioLibrary();

		RadioLibrary(const RadioLibrary &) = delete;
		RadioLibrary	&operator=(const RadioLibrary &) = delete;

		bool	open(const QString &path);
		bool	isOpen() const;
		QString	lastError() const;

		// Adds a track a source found, or refreshes the descriptive fields of one already
		// known by the same source key. Status, analysis and taste are never touched here.
		qint64	upsertDiscovered(const Entry &entry);

		QVector<Entry>	entries() const;
		Entry			entry(qint64 id) const;

		void	setEnabled(qint64 id, bool enabled);
		void	setStatus(qint64 id, const QString &status, const QString &reason = QString());
		void	setLoudness(qint64 id, double lufs, double peak, double quality, const QByteArray &fingerprint,
					int durationMs);
		void	setMusic(qint64 id, double bpm, double energy, double vocal, int cluster);
		void	setDuplicateOf(qint64 id, qint64 original);
		void	setFile(qint64 id, const QString &file, qint64 bytes);
		void	setLiked(qint64 id, int liked);
		void	setHidden(qint64 id, bool hidden);
		void	setPinned(qint64 id, bool pinned);
		void	setFailedUntil(qint64 id, qint64 until);

		qint64	recordPlayStart(qint64 trackId, const QString &profile, qint64 at);
		void	recordPlayEnd(qint64 playId, int listenedMs, const QString &outcome);

		// Every play, oldest first, for the selector.
		QVector<RadioPlay>	history() const;
		QVector<Play>		recentPlays(int count) const;

		Stats	stats(qint64 now) const;

		// Small things to remember between runs: the track and position to resume.
		QString	state(const QString &key) const;
		void	setState(const QString &key, const QString &value);

		// The selector's view of a row: taste folded into one preference number.
		static RadioTrack	toTrack(const Entry &entry);

		// A play heard for less than this was a skip, not a listen.
		static constexpr int	EarlySkipMs = 30000;

	private:
		QString	_connection;
		QString	_error;

		bool	exec(const QString &sql);
};

#endif
