#ifndef FOCUS_RADIO_HPP
#define FOCUS_RADIO_HPP

#include <QAudioDevice>
#include <QAudioOutput>
#include <QElapsedTimer>
#include <QMediaDevices>
#include <QMediaPlayer>
#include <QNetworkAccessManager>
#include <QObject>
#include <QRandomGenerator>
#include <QSet>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <QtQml/qqmlregistration.h>

#include "RadioAnalyzer.hpp"
#include "RadioDownloads.hpp"
#include "RadioLibrary.hpp"
#include "RadioSelector.hpp"

// Focus Radio: an endless lo-fi station built from openly licensed tracks, chosen by
// RadioSelector so that nothing comes back until it has had time to be forgotten.
//
// MusicPlayer owns one and hands it the controls when the "focus" source is picked, the
// way it hands Spotify to SpotifyClient. The rest of the app -- media keys, the title bar
// button, ducking for the alarm, the tray -- needs to know nothing else about it.
//
// Playback uses two decks so one track can fade into the next. The next track is chosen
// as soon as the current one starts, downloaded and analysed while it plays, and is
// waiting on disk well before it is needed; only the very first track of all waits for
// the network. Every file is played from the local cache.
class FocusRadio : public QObject
{
	Q_OBJECT
	QML_ELEMENT
	QML_UNCREATABLE("Reached through MusicPlayer.radio")

	Q_PROPERTY(State state READ state NOTIFY stateChanged)
	Q_PROPERTY(QString statusText READ statusText NOTIFY stateChanged)

	Q_PROPERTY(qint64 trackId READ trackId NOTIFY trackChanged)
	Q_PROPERTY(QString title READ title NOTIFY trackChanged)
	Q_PROPERTY(QString artist READ artist NOTIFY trackChanged)
	Q_PROPERTY(QString album READ album NOTIFY trackChanged)
	Q_PROPERTY(QString credit READ credit NOTIFY trackChanged)
	Q_PROPERTY(QString licence READ licence NOTIFY trackChanged)
	Q_PROPERTY(QString licenceUrl READ licenceUrl NOTIFY trackChanged)
	Q_PROPERTY(QString sourcePage READ sourcePage NOTIFY trackChanged)
	Q_PROPERTY(int liked READ liked NOTIFY trackChanged)
	Q_PROPERTY(QString pickReason READ pickReason NOTIFY trackChanged)

	// The album's artwork, as a local file URL once it is in the cache; empty until then
	// and for sources that publish none.
	Q_PROPERTY(QString artUrl READ artUrl NOTIFY trackChanged)

	// The mood picked by the listener: auto, deep, programming, studying, creative or
	// night. Auto follows the time of day. Breaks use their own profiles regardless.
	Q_PROPERTY(QString mood READ mood WRITE setMood NOTIFY moodChanged)

	// 0 focus, 1 short break, 2 long break: PomodoroTimer's mode, bound from Main.qml.
	Q_PROPERTY(int sessionMode READ sessionMode WRITE setSessionMode NOTIFY moodChanged)
	Q_PROPERTY(QString profile READ profile NOTIFY moodChanged)

	Q_PROPERTY(int crossfadeSeconds READ crossfadeSeconds WRITE setCrossfadeSeconds NOTIFY settingsChanged)
	Q_PROPERTY(int cacheLimitMb READ cacheLimitMb WRITE setCacheLimitMb NOTIFY settingsChanged)

	// starter: the curated first collection. full: everything the sources offer.
	Q_PROPERTY(QString scope READ scope WRITE setScope NOTIFY settingsChanged)

	Q_PROPERTY(QVariantMap stats READ stats NOTIFY statsChanged)
	Q_PROPERTY(QVariantList history READ history NOTIFY statsChanged)
	Q_PROPERTY(QVariantList credits READ credits NOTIFY statsChanged)
	Q_PROPERTY(QString sourceStatus READ sourceStatus NOTIFY statsChanged)

	public:
		enum State
		{
			Idle,
			Loading,
			Playing,
			Paused,
			Failed
		};
		Q_ENUM(State)

		explicit FocusRadio(QObject *parent = nullptr);
		~FocusRadio() override;

		// Opens the library at a path of the caller's choosing; the tests use a
		// temporary one. Without a call the first play opens the default location.
		bool	openLibrary(const QString &databasePath, const QString &cacheFolder);

		State	state() const;
		QString	statusText() const;

		qint64	trackId() const;
		QString	title() const;
		QString	artist() const;
		QString	album() const;
		QString	credit() const;
		QString	licence() const;
		QString	licenceUrl() const;
		QString	sourcePage() const;
		int		liked() const;
		QString	pickReason() const;
		QString	artUrl() const;

		QString	mood() const;
		void	setMood(const QString &mood);
		int		sessionMode() const;
		void	setSessionMode(int mode);
		QString	profile() const;

		int		crossfadeSeconds() const;
		void	setCrossfadeSeconds(int seconds);
		int		cacheLimitMb() const;
		void	setCacheLimitMb(int megabytes);
		QString	scope() const;
		void	setScope(const QString &scope);

		QVariantMap		stats() const;
		QVariantList	history() const;
		QVariantList	credits() const;
		QString			sourceStatus() const;

		qint64	positionMs() const;
		qint64	durationMs() const;

		void	setVolume(qreal volume);

		// The alarm's duck: the music sinks to a murmur for a while.
		void	setDucked(bool ducked);

		Q_INVOKABLE void	play();
		Q_INVOKABLE void	pause();
		Q_INVOKABLE void	stop();
		Q_INVOKABLE void	next();
		Q_INVOKABLE void	previous();
		Q_INVOKABLE void	seek(qint64 milliseconds);

		Q_INVOKABLE void	like();
		Q_INVOKABLE void	dislike();
		Q_INVOKABLE void	hide();

		// Plays a track from the history again, on purpose, bypassing every rule.
		Q_INVOKABLE void	replay(qint64 trackId);

		Q_INVOKABLE void	refreshSources();

		static constexpr double	TargetLufs = -16.0;
		static constexpr double	UnmeasuredGain = 0.7;
		static constexpr int	ProgressTickMs = 250;
		static constexpr int	FadeStepMs = 40;
		static constexpr int	SkipFadeMs = 1200;
		static constexpr int	MaximumFailuresInARow = 5;

		// Where a mood change mid-track crossfades early instead of waiting the track
		// out, and how long after the change it happens.
		static constexpr int	TransitionMinimumRemainingMs = 150000;
		static constexpr int	TransitionDelayMs = 15000;

		// How many tracks beyond the next are kept on disk, unplayed, so that the radio
		// can carry on through a dropped connection.
		static constexpr int	OfflineBuffer = 3;

		static constexpr int	SourceRefreshHours = 24;
		static constexpr qreal	DuckLevel = 0.15;

		// How long after the device list changes the default output is looked at again.
		static constexpr int	SettleMs = 1500;

	signals:
		void	stateChanged();
		void	trackChanged();
		void	positionChanged();
		void	moodChanged();
		void	settingsChanged();
		void	statsChanged();

	private:
		struct Deck
		{
			QMediaPlayer	*player = nullptr;
			QAudioOutput	*output = nullptr;
			qint64			trackId = 0;
			qint64			playId = 0;
			double			gain = UnmeasuredGain;
			double			fade = 1.0;
		};

		RadioLibrary			_library;
		QNetworkAccessManager	_network;
		RadioDownloads			*_downloads = nullptr;
		RadioAnalyzer			*_analyzer = nullptr;
		QMediaDevices			_devices;
		QTimer					_settle;
		QRandomGenerator		_random;

		Deck	_decks[2];
		int		_active = 0;
		bool	_libraryOpen = false;
		QString	_cacheFolder;

		State	_state = Idle;
		QString	_status;
		QString	_pickReason;
		QString	_artUrl;

		// Artwork downloads under way, by cache file, so two tracks of one album ask once.
		QSet<QString>	_artFetching;

		// The track chosen to follow, and the one wanted next to start (a skip, a
		// replay or the first track), which plays as soon as it is ready.
		qint64	_nextId = 0;
		qint64	_waitingFor = 0;
		QString	_nextReason;

		QTimer			_tick;
		QTimer			_fadeTimer;
		QElapsedTimer	_fadeClock;
		int				_fadeMs = 0;
		bool			_fading = false;
		qint64			_transitionAtMs = -1;
		qint64			_lastSaveMs = 0;
		int				_failuresInARow = 0;

		qreal	_volume = 0.5;
		bool	_ducked = false;

		QString	_mood = QStringLiteral("auto");
		int		_sessionMode = 0;
		int		_crossfadeSeconds = 6;
		int		_cacheLimitMb = 2048;
		QString	_scope = QStringLiteral("starter");

		QString	_sourceStatus;
		bool	_refreshing = false;
		qint64	_offlineUntil = 0;

		// The curated first collection, by source key, from the bundled starter list.
		QSet<QString>	_starterKeys;

		// What the panel shows, recomputed when something changes rather than queried
		// from the database every time a binding reads it.
		QVariantMap		_stats;
		QVariantList	_history;
		QVariantList	_credits;

		// A position to jump to once a deck has loaded its file: resuming after a restart.
		qint64	_pendingSeek[2] = { 0, 0 };

		bool	ensureLibrary();
		void	seedStarter();
		void	applyScope();

		bool	online() const;
		QVector<RadioTrack>	candidates(QVector<RadioLibrary::Entry> *entries) const;
		qint64	chooseNext(QString *reason);
		void	prepareNext();
		void	topUpBuffer();
		void	makeReady(qint64 trackId, bool urgent);
		bool	isReady(qint64 trackId) const;

		void	startTrack(qint64 trackId, int fadeMs, qint64 startAtMs = 0);
		void	beginFade(int fadeMs);
		void	finishFade();
		void	endPlay(Deck &deck, const QString &outcome);
		void	stopDeck(Deck &deck);
		void	rebuildDeck(Deck &deck);
		void	applyVolumes();
		void	followDefaultOutput();

		void	onTick();
		void	onDeckStatus(int deckIndex);
		void	onDeckError(int deckIndex, const QString &message);
		void	onDownloaded(qint64 trackId, const QString &file, qint64 bytes);
		void	onDownloadFailed(qint64 trackId, const QString &reason);
		void	onAnalysed(const RadioAnalyzer::Result &result);

		void	setState(State state, const QString &status = QString());
		void	refreshStats();
		void	advance(int fadeMs, const QString &outcome);
		void	saveResume();
		void	fetchArtwork(qint64 trackId);
		QString	artworkFile(const RadioLibrary::Entry &entry) const;
		void	trimCache();
		void	forget(qint64 trackId);

		static QString	describe(const RadioLibrary::Entry &entry, const QString &profile, bool exploring);

		Deck		&active();
		const Deck	&active() const;
		Deck		&standby();
};

#endif
