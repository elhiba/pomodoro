#ifndef RADIO_SOURCES_HPP
#define RADIO_SOURCES_HPP

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

#include "RadioLibrary.hpp"

// Where Focus Radio finds music. Each source is an adapter that turns one site's own
// published listing into library rows, licence and credit included. Only listings the
// site publishes for this purpose are read -- no page scraping, nothing behind a login.
//
// A source that is down is not an error the listener should feel: discovery reports the
// failure, the library keeps everything already known, and playback carries on from it.
class RadioSources
{
	public:
		using Done = std::function<void(const QVector<RadioLibrary::Entry> &entries, const QString &error)>;

		struct Source
		{
			QString	key;
			QString	name;
			QString	listingUrl;
			QString	homepage;
		};

		static QVector<Source>	all();

		// Fetches and parses one source's listing. done runs once, on the network's thread.
		static void	discover(QNetworkAccessManager *network, const QString &key, const Done &done);

		// freelofi.com publishes its whole catalogue as one M3U8 playlist whose header
		// states the licence. The header is checked: a playlist that no longer says
		// CC BY 4.0 is refused, rather than ingested on the strength of what it said once.
		static QVector<RadioLibrary::Entry>	parseFreeLofi(const QByteArray &playlist, QString *error);

		// The album's artwork for a track, or empty when its source publishes none.
		// freelofi.com has one wide JPEG per album (1200x675), at a fixed address.
		static QString	artworkUrl(const RadioLibrary::Entry &entry);

		// A file name for a track's artwork in the cache: one per album, shared by its tracks.
		static QString	artworkKey(const RadioLibrary::Entry &entry);

		// "city-nights-3" -> "City Nights 3".
		static QString	titleFromSlug(const QString &slug);

		// Licences a track may carry and still be played and cached by the app. Anything
		// non-commercial or no-derivatives is refused: the app cannot promise to honour
		// those terms on the listener's behalf.
		static bool	licenceAllowed(const QString &licence);

		static constexpr int	ListingTimeoutMs = 20000;
};

#endif
