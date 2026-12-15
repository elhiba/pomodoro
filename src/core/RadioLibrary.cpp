#include "RadioLibrary.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>

namespace
{
	const char	*Schema[] = {
		"CREATE TABLE IF NOT EXISTS tracks ("
		" id INTEGER PRIMARY KEY,"
		" source TEXT NOT NULL,"
		" source_key TEXT NOT NULL UNIQUE,"
		" url TEXT NOT NULL,"
		" title TEXT, artist TEXT, album TEXT,"
		" duration_ms INTEGER DEFAULT 0,"
		" licence TEXT NOT NULL, licence_url TEXT, attribution TEXT NOT NULL, source_page TEXT,"
		" status TEXT NOT NULL DEFAULT 'new', reason TEXT,"
		" enabled INTEGER DEFAULT 0, hidden INTEGER DEFAULT 0, pinned INTEGER DEFAULT 0, liked INTEGER DEFAULT 0,"
		" lufs REAL DEFAULT 0, peak REAL DEFAULT 0, bpm REAL DEFAULT 0, energy REAL DEFAULT -1,"
		" vocal REAL DEFAULT -1, quality REAL DEFAULT 0.7, cluster INTEGER DEFAULT -1,"
		" duplicate_of INTEGER DEFAULT 0, fingerprint BLOB,"
		" file TEXT, file_bytes INTEGER DEFAULT 0, failed_until INTEGER DEFAULT 0,"
		" added_at INTEGER NOT NULL)",

		"CREATE TABLE IF NOT EXISTS plays ("
		" id INTEGER PRIMARY KEY,"
		" track_id INTEGER NOT NULL,"
		" started_at INTEGER NOT NULL,"
		" listened_ms INTEGER DEFAULT 0,"
		" outcome TEXT DEFAULT 'playing',"
		" profile TEXT)",

		"CREATE INDEX IF NOT EXISTS plays_track ON plays(track_id)",

		"CREATE TABLE IF NOT EXISTS state (key TEXT PRIMARY KEY, value TEXT)",
	};

	const char	*EntryColumns =
		"t.id, t.source, t.source_key, t.url, t.title, t.artist, t.album, t.duration_ms,"
		" t.licence, t.licence_url, t.attribution, t.source_page, t.status, t.reason,"
		" t.enabled, t.hidden, t.pinned, t.liked, t.lufs, t.peak, t.bpm, t.energy, t.vocal, t.quality,"
		" t.cluster, t.duplicate_of, t.fingerprint, t.file, t.file_bytes, t.failed_until,"
		" COALESCE(p.plays, 0), COALESCE(p.completions, 0), COALESCE(p.skips, 0), COALESCE(p.last, 0)";

	const char	*PlaysJoin =
		" FROM tracks t LEFT JOIN ("
		"  SELECT track_id, COUNT(*) AS plays,"
		"   SUM(outcome = 'completed') AS completions,"
		"   SUM(outcome = 'skipped' AND listened_ms < 30000) AS skips,"
		"   MAX(started_at) AS last"
		"  FROM plays WHERE outcome != 'failed' GROUP BY track_id) p ON p.track_id = t.id";

	RadioLibrary::Entry	readEntry(const QSqlQuery &query)
	{
		RadioLibrary::Entry	entry;
		int					column = 0;

		entry.id = query.value(column++).toLongLong();
		entry.source = query.value(column++).toString();
		entry.sourceKey = query.value(column++).toString();
		entry.url = query.value(column++).toString();
		entry.title = query.value(column++).toString();
		entry.artist = query.value(column++).toString();
		entry.album = query.value(column++).toString();
		entry.durationMs = query.value(column++).toInt();
		entry.licence = query.value(column++).toString();
		entry.licenceUrl = query.value(column++).toString();
		entry.attribution = query.value(column++).toString();
		entry.sourcePage = query.value(column++).toString();
		entry.status = query.value(column++).toString();
		entry.reason = query.value(column++).toString();
		entry.enabled = query.value(column++).toBool();
		entry.hidden = query.value(column++).toBool();
		entry.pinned = query.value(column++).toBool();
		entry.liked = query.value(column++).toInt();
		entry.lufs = query.value(column++).toDouble();
		entry.peak = query.value(column++).toDouble();
		entry.bpm = query.value(column++).toDouble();
		entry.energy = query.value(column++).toDouble();
		entry.vocal = query.value(column++).toDouble();
		entry.quality = query.value(column++).toDouble();
		entry.cluster = query.value(column++).toInt();
		entry.duplicateOf = query.value(column++).toLongLong();
		entry.fingerprint = query.value(column++).toByteArray();
		entry.file = query.value(column++).toString();
		entry.fileBytes = query.value(column++).toLongLong();
		entry.failedUntil = query.value(column++).toLongLong();
		entry.plays = query.value(column++).toInt();
		entry.completions = query.value(column++).toInt();
		entry.earlySkips = query.value(column++).toInt();
		entry.lastPlayed = query.value(column++).toLongLong();

		return entry;
	}
}

RadioLibrary::RadioLibrary()
{
	_connection = QStringLiteral("radio-library-%1").arg(quintptr(this), 0, 16);
}

RadioLibrary::~RadioLibrary()
{
	if (QSqlDatabase::contains(_connection))
	{
		{
			QSqlDatabase	database = QSqlDatabase::database(_connection, false);

			database.close();
		}

		QSqlDatabase::removeDatabase(_connection);
	}
}

bool	RadioLibrary::open(const QString &path)
{
	QDir().mkpath(QFileInfo(path).absolutePath());

	QSqlDatabase	database = QSqlDatabase::contains(_connection)
		? QSqlDatabase::database(_connection, false)
		: QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), _connection);

	database.setDatabaseName(path);

	if (!database.open())
	{
		_error = database.lastError().text();
		return false;
	}

	// WAL: a play recorded mid-song never blocks a read, and a crash loses at most the
	// last transaction rather than corrupting the file.
	exec(QStringLiteral("PRAGMA journal_mode=WAL"));
	exec(QStringLiteral("PRAGMA synchronous=NORMAL"));

	for (const char *statement : Schema)
	{
		if (!exec(QString::fromLatin1(statement)))
			return false;
	}

	return true;
}

bool	RadioLibrary::isOpen() const
{
	return QSqlDatabase::contains(_connection) && QSqlDatabase::database(_connection, false).isOpen();
}

QString	RadioLibrary::lastError() const
{
	return _error;
}

bool	RadioLibrary::exec(const QString &sql)
{
	QSqlQuery	query(QSqlDatabase::database(_connection, false));

	if (!query.exec(sql))
	{
		_error = query.lastError().text();
		qWarning("pomodoro: radio library: %s", qPrintable(_error));
		return false;
	}

	return true;
}

qint64	RadioLibrary::upsertDiscovered(const Entry &entry)
{
	QSqlDatabase	database = QSqlDatabase::database(_connection, false);
	QSqlQuery		query(database);

	query.prepare(QStringLiteral(
		"INSERT INTO tracks (source, source_key, url, title, artist, album, duration_ms,"
		" licence, licence_url, attribution, source_page, enabled, added_at)"
		" VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"
		" ON CONFLICT(source_key) DO UPDATE SET url = excluded.url, title = excluded.title,"
		" artist = excluded.artist, album = excluded.album, licence = excluded.licence,"
		" licence_url = excluded.licence_url, attribution = excluded.attribution,"
		" source_page = excluded.source_page,"
		" duration_ms = CASE WHEN tracks.duration_ms > 0 THEN tracks.duration_ms ELSE excluded.duration_ms END"));

	query.addBindValue(entry.source);
	query.addBindValue(entry.sourceKey);
	query.addBindValue(entry.url);
	query.addBindValue(entry.title);
	query.addBindValue(entry.artist);
	query.addBindValue(entry.album);
	query.addBindValue(entry.durationMs);
	query.addBindValue(entry.licence);
	query.addBindValue(entry.licenceUrl);
	query.addBindValue(entry.attribution);
	query.addBindValue(entry.sourcePage);
	query.addBindValue(entry.enabled ? 1 : 0);
	query.addBindValue(QDateTime::currentSecsSinceEpoch());

	if (!query.exec())
	{
		_error = query.lastError().text();
		return 0;
	}

	QSqlQuery	lookup(database);

	lookup.prepare(QStringLiteral("SELECT id FROM tracks WHERE source_key = ?"));
	lookup.addBindValue(entry.sourceKey);

	return lookup.exec() && lookup.next() ? lookup.value(0).toLongLong() : 0;
}

QVector<RadioLibrary::Entry>	RadioLibrary::entries() const
{
	QVector<Entry>	result;
	QSqlQuery		query(QSqlDatabase::database(_connection, false));

	if (!query.exec(QStringLiteral("SELECT %1 %2 ORDER BY t.id")
		.arg(QLatin1String(EntryColumns), QLatin1String(PlaysJoin))))
	{
		return result;
	}

	while (query.next())
		result.append(readEntry(query));

	return result;
}

RadioLibrary::Entry	RadioLibrary::entry(qint64 id) const
{
	QSqlQuery	query(QSqlDatabase::database(_connection, false));

	query.prepare(QStringLiteral("SELECT %1 %2 WHERE t.id = ?")
		.arg(QLatin1String(EntryColumns), QLatin1String(PlaysJoin)));
	query.addBindValue(id);

	if (query.exec() && query.next())
		return readEntry(query);

	return Entry();
}

namespace
{
	void	update(const QString &connection, const QString &sql, const QVariantList &values)
	{
		QSqlQuery	query(QSqlDatabase::database(connection, false));

		query.prepare(sql);

		for (const QVariant &value : values)
			query.addBindValue(value);

		if (!query.exec())
			qWarning("pomodoro: radio library: %s", qPrintable(query.lastError().text()));
	}
}

void	RadioLibrary::setEnabled(qint64 id, bool enabled)
{
	update(_connection, QStringLiteral("UPDATE tracks SET enabled = ? WHERE id = ?"), { enabled ? 1 : 0, id });
}

void	RadioLibrary::setStatus(qint64 id, const QString &status, const QString &reason)
{
	update(_connection, QStringLiteral("UPDATE tracks SET status = ?, reason = ? WHERE id = ?"),
		{ status, reason, id });
}

void	RadioLibrary::setLoudness(qint64 id, double lufs, double peak, double quality,
			const QByteArray &fingerprint, int durationMs)
{
	update(_connection, QStringLiteral(
		"UPDATE tracks SET lufs = ?, peak = ?, quality = ?, fingerprint = ?,"
		" duration_ms = CASE WHEN ? > 0 THEN ? ELSE duration_ms END WHERE id = ?"),
		{ lufs, peak, quality, fingerprint, durationMs, durationMs, id });
}

void	RadioLibrary::setMusic(qint64 id, double bpm, double energy, double vocal, int cluster)
{
	update(_connection, QStringLiteral("UPDATE tracks SET bpm = ?, energy = ?, vocal = ?, cluster = ? WHERE id = ?"),
		{ bpm, energy, vocal, cluster, id });
}

void	RadioLibrary::setDuplicateOf(qint64 id, qint64 original)
{
	update(_connection, QStringLiteral("UPDATE tracks SET duplicate_of = ? WHERE id = ?"), { original, id });
}

void	RadioLibrary::setFile(qint64 id, const QString &file, qint64 bytes)
{
	update(_connection, QStringLiteral("UPDATE tracks SET file = ?, file_bytes = ? WHERE id = ?"),
		{ file, bytes, id });
}

void	RadioLibrary::setLiked(qint64 id, int liked)
{
	update(_connection, QStringLiteral("UPDATE tracks SET liked = ? WHERE id = ?"), { qBound(-1, liked, 1), id });
}

void	RadioLibrary::setHidden(qint64 id, bool hidden)
{
	update(_connection, QStringLiteral("UPDATE tracks SET hidden = ? WHERE id = ?"), { hidden ? 1 : 0, id });
}

void	RadioLibrary::setPinned(qint64 id, bool pinned)
{
	update(_connection, QStringLiteral("UPDATE tracks SET pinned = ? WHERE id = ?"), { pinned ? 1 : 0, id });
}

void	RadioLibrary::setFailedUntil(qint64 id, qint64 until)
{
	update(_connection, QStringLiteral("UPDATE tracks SET failed_until = ? WHERE id = ?"), { until, id });
}

qint64	RadioLibrary::recordPlayStart(qint64 trackId, const QString &profile, qint64 at)
{
	QSqlQuery	query(QSqlDatabase::database(_connection, false));

	query.prepare(QStringLiteral("INSERT INTO plays (track_id, started_at, profile) VALUES (?, ?, ?)"));
	query.addBindValue(trackId);
	query.addBindValue(at);
	query.addBindValue(profile);

	return query.exec() ? query.lastInsertId().toLongLong() : 0;
}

void	RadioLibrary::recordPlayEnd(qint64 playId, int listenedMs, const QString &outcome)
{
	update(_connection, QStringLiteral("UPDATE plays SET listened_ms = ?, outcome = ? WHERE id = ?"),
		{ listenedMs, outcome, playId });
}

QVector<RadioPlay>	RadioLibrary::history() const
{
	QVector<RadioPlay>	result;
	QSqlQuery			query(QSqlDatabase::database(_connection, false));

	// A play that never got going is not something the listener heard.
	if (!query.exec(QStringLiteral("SELECT track_id, started_at FROM plays WHERE outcome != 'failed' ORDER BY id")))
		return result;

	while (query.next())
		result.append({ query.value(0).toLongLong(), query.value(1).toLongLong() });

	return result;
}

QVector<RadioLibrary::Play>	RadioLibrary::recentPlays(int count) const
{
	QVector<Play>	result;
	QSqlQuery		query(QSqlDatabase::database(_connection, false));

	query.prepare(QStringLiteral(
		"SELECT id, track_id, started_at, listened_ms, outcome, profile FROM plays"
		" WHERE outcome != 'failed' ORDER BY id DESC LIMIT ?"));
	query.addBindValue(count);

	if (!query.exec())
		return result;

	while (query.next())
	{
		Play	play;

		play.id = query.value(0).toLongLong();
		play.trackId = query.value(1).toLongLong();
		play.at = query.value(2).toLongLong();
		play.listenedMs = query.value(3).toInt();
		play.outcome = query.value(4).toString();
		play.profile = query.value(5).toString();

		result.append(play);
	}

	return result;
}

RadioLibrary::Stats	RadioLibrary::stats(qint64 now) const
{
	Stats		stats;
	QSqlQuery	query(QSqlDatabase::database(_connection, false));

	if (query.exec(QStringLiteral(
		"SELECT COUNT(*),"
		" SUM(enabled = 1 AND hidden = 0 AND duplicate_of = 0 AND status IN ('accepted', 'new')),"
		" SUM(status = 'accepted'), SUM(status = 'rejected'), SUM(status = 'review'),"
		" SUM(file IS NOT NULL AND file != ''), COALESCE(SUM(file_bytes), 0) FROM tracks"))
		&& query.next())
	{
		stats.known = query.value(0).toInt();
		stats.pool = query.value(1).toInt();
		stats.accepted = query.value(2).toInt();
		stats.rejected = query.value(3).toInt();
		stats.review = query.value(4).toInt();
		stats.cached = query.value(5).toInt();
		stats.cachedBytes = query.value(6).toLongLong();
	}

	QSqlQuery	plays(QSqlDatabase::database(_connection, false));

	plays.prepare(QStringLiteral(
		"SELECT COUNT(DISTINCT track_id), COALESCE(SUM(listened_ms), 0),"
		" (SELECT COUNT(*) FROM (SELECT track_id FROM plays WHERE outcome != 'failed'"
		"   GROUP BY track_id HAVING MIN(started_at) >= ?))"
		" FROM plays WHERE outcome != 'failed'"));
	plays.addBindValue(now - 7 * 86400);

	if (plays.exec() && plays.next())
	{
		stats.uniqueHeard = plays.value(0).toInt();
		stats.hoursListened = plays.value(1).toLongLong() / 3600000.0;
		stats.newThisWeek = plays.value(2).toInt();
	}

	return stats;
}

QString	RadioLibrary::state(const QString &key) const
{
	QSqlQuery	query(QSqlDatabase::database(_connection, false));

	query.prepare(QStringLiteral("SELECT value FROM state WHERE key = ?"));
	query.addBindValue(key);

	return query.exec() && query.next() ? query.value(0).toString() : QString();
}

void	RadioLibrary::setState(const QString &key, const QString &value)
{
	update(_connection, QStringLiteral("INSERT INTO state (key, value) VALUES (?, ?)"
		" ON CONFLICT(key) DO UPDATE SET value = excluded.value"), { key, value });
}

RadioTrack	RadioLibrary::toTrack(const Entry &entry)
{
	RadioTrack	track;

	track.id = entry.id;
	track.artist = entry.artist;
	track.album = entry.album;
	track.title = entry.title;
	track.durationSec = entry.durationMs > 0 ? entry.durationMs / 1000 : 180;
	track.energy = entry.energy;
	track.bpm = entry.bpm;
	track.quality = entry.quality;
	track.cluster = entry.cluster;
	track.plays = entry.plays;
	track.lastPlayed = entry.lastPlayed;
	track.cached = !entry.file.isEmpty();

	// A like or dislike is the listener saying so outright and wins. Otherwise taste is
	// read from behaviour: heard out nudges up a little, skipped early pulls down harder,
	// and neither can get as far as an explicit opinion.
	if (entry.liked > 0)
		track.preference = 1.0;
	else if (entry.liked < 0)
		track.preference = -1.0;
	else
		track.preference = qBound(-0.8, 0.05 * entry.completions - 0.25 * entry.earlySkips, 0.6);

	return track;
}
