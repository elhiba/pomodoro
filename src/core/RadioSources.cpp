#include "RadioSources.hpp"

#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>

namespace
{
	const char	*FreeLofiKey = "freelofi";
	const char	*FreeLofiListing = "https://freelofi.com/playlists/free-lofi-music.m3u8";
	const char	*FreeLofiLicence = "CC BY 4.0";
	const char	*FreeLofiLicenceUrl = "https://creativecommons.org/licenses/by/4.0/";
	const char	*FreeLofiCredit = "Music by Purrple Cat (purrplecat.com), licensed under CC BY 4.0";
}

QVector<RadioSources::Source>	RadioSources::all()
{
	return {
		{ QString::fromLatin1(FreeLofiKey), QStringLiteral("freelofi.com · Purrple Cat"),
			QString::fromLatin1(FreeLofiListing), QStringLiteral("https://freelofi.com") },
	};
}

QString	RadioSources::artworkKey(const RadioLibrary::Entry &entry)
{
	static const QRegularExpression	album(QStringLiteral("/albums/([a-z0-9-]+)/?$"));

	if (entry.source != QLatin1String(FreeLofiKey))
		return QString();

	auto	match = album.match(entry.sourcePage);

	return match.hasMatch() ? entry.source + QLatin1Char('-') + match.captured(1) : QString();
}

QString	RadioSources::artworkUrl(const RadioLibrary::Entry &entry)
{
	QString	key = artworkKey(entry);

	if (key.isEmpty())
		return QString();

	// Not the square covers beside it: those are WebP, which needs a Qt image plugin the
	// app does not ship. The wide JPEG is cropped square where a square is wanted.
	return QStringLiteral("https://freelofi.com/assets/og/%1.jpg").arg(key.section(QLatin1Char('-'), 1, -1));
}

QString	RadioSources::titleFromSlug(const QString &slug)
{
	QStringList	words = slug.split(QLatin1Char('-'), Qt::SkipEmptyParts);

	for (QString &word : words)
		word[0] = word[0].toUpper();

	return words.join(QLatin1Char(' '));
}

bool	RadioSources::licenceAllowed(const QString &licence)
{
	static const QRegularExpression	allowed(QStringLiteral("^CC(0| BY( SA)?) ?[0-9.]*$"),
		QRegularExpression::CaseInsensitiveOption);

	QString	normal = licence.trimmed();

	normal.replace(QLatin1Char('-'), QLatin1Char(' '));

	return allowed.match(normal).hasMatch();
}

QVector<RadioLibrary::Entry>	RadioSources::parseFreeLofi(const QByteArray &playlist, QString *error)
{
	QVector<RadioLibrary::Entry>	entries;
	QString							text = QString::fromUtf8(playlist);

	if (!text.startsWith(QLatin1String("#EXTM3U")))
	{
		if (error)
			*error = QStringLiteral("The listing is not a playlist");

		return entries;
	}

	// The licence statement sits in the playlist's own header comment.
	QString	header = text.left(1024);

	if (!header.contains(QLatin1String("CC BY 4.0")))
	{
		if (error)
			*error = QStringLiteral("The listing no longer states its licence; nothing was added");

		return entries;
	}

	static const QRegularExpression	extinf(QStringLiteral("^#EXTINF:(-?\\d+)\\s*,\\s*(.*?)\\s+-\\s+(.*)$"));
	static const QRegularExpression	path(QStringLiteral("/audio/([a-z0-9-]+)/([a-z0-9-]+)\\.mp3$"));

	int		duration = 0;
	QString	artist;
	QString	title;
	bool	pending = false;

	for (const QString &raw : text.split(QLatin1Char('\n')))
	{
		QString	line = raw.trimmed();

		auto	info = extinf.match(line);

		if (info.hasMatch())
		{
			duration = info.captured(1).toInt();
			artist = info.captured(2).trimmed();
			title = info.captured(3).trimmed();
			pending = true;
			continue;
		}

		if (!pending || line.isEmpty() || line.startsWith(QLatin1Char('#')))
			continue;

		pending = false;

		QUrl	url(line);
		auto	where = path.match(url.path());

		// Only plain HTTPS files on the catalogue's own audio host pattern. Anything else
		// in the listing is not part of the catalogue as published.
		if (url.scheme() != QLatin1String("https") || !where.hasMatch())
			continue;

		RadioLibrary::Entry	entry;
		QString				albumSlug = where.captured(1);

		entry.source = QString::fromLatin1(FreeLofiKey);
		entry.sourceKey = entry.source + QLatin1Char(':') + albumSlug + QLatin1Char('/') + where.captured(2);
		entry.url = url.toString();
		entry.title = title;
		entry.artist = artist;
		entry.album = titleFromSlug(albumSlug);
		entry.durationMs = qMax(0, duration) * 1000;
		entry.licence = QString::fromLatin1(FreeLofiLicence);
		entry.licenceUrl = QString::fromLatin1(FreeLofiLicenceUrl);
		entry.attribution = QString::fromLatin1(FreeLofiCredit);
		entry.sourcePage = QStringLiteral("https://freelofi.com/albums/%1/").arg(albumSlug);

		entries.append(entry);
	}

	if (entries.isEmpty() && error)
		*error = QStringLiteral("The listing had no tracks in it");

	return entries;
}

void	RadioSources::discover(QNetworkAccessManager *network, const QString &key, const Done &done)
{
	if (key != QLatin1String(FreeLofiKey))
	{
		done({}, QStringLiteral("Unknown source"));
		return;
	}

	QNetworkRequest	request{ QUrl(QString::fromLatin1(FreeLofiListing)) };

	request.setTransferTimeout(ListingTimeoutMs);
	request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Pomodoro-FocusRadio/1.0"));

	QNetworkReply	*reply = network->get(request);

	QObject::connect(reply, &QNetworkReply::finished, reply, [reply, done]()
	{
		reply->deleteLater();

		if (reply->error() != QNetworkReply::NoError)
		{
			done({}, reply->errorString());
			return;
		}

		QString							error;
		QVector<RadioLibrary::Entry>	entries = parseFreeLofi(reply->readAll(), &error);

		done(entries, error);
	});
}
