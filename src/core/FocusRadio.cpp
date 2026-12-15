#include "FocusRadio.hpp"

#include "RadioSources.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInformation>
#include <QNetworkReply>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTime>

#include <algorithm>
#include <cmath>

namespace
{
	// The curated first collection: which tracks it holds, and what the offline analysis
	// tool measured of them. Bundled, so the starter works before the source has ever
	// been reached and every install shares the same measured metadata.
	const char	*StarterResource = ":/qt/qml/Pomodoro/assets/radio/starter.json";

	// A resume older than this starts fresh instead.
	constexpr qint64	ResumeWindowSecs = 12 * 3600;

	qint64	now()
	{
		return QDateTime::currentSecsSinceEpoch();
	}

	bool	eligible(const RadioLibrary::Entry &entry, qint64 at)
	{
		return entry.enabled && !entry.hidden && entry.duplicateOf == 0
			&& (entry.status == QLatin1String("accepted") || entry.status == QLatin1String("new"))
			&& entry.failedUntil <= at;
	}

	bool	cachedOnDisk(const RadioLibrary::Entry &entry)
	{
		return !entry.file.isEmpty() && QFileInfo::exists(entry.file);
	}

	QString	profileName(const QString &key)
	{
		if (key == QLatin1String("programming"))
			return QStringLiteral("programming");
		if (key == QLatin1String("studying"))
			return QStringLiteral("studying");
		if (key == QLatin1String("creative"))
			return QStringLiteral("creative work");
		if (key == QLatin1String("shortBreak"))
			return QStringLiteral("a short break");
		if (key == QLatin1String("longBreak"))
			return QStringLiteral("a long break");
		if (key == QLatin1String("night"))
			return QStringLiteral("late night");

		return QStringLiteral("deep work");
	}
}

FocusRadio::FocusRadio(QObject *parent)
	: QObject(parent)
	, _random(QRandomGenerator::global()->generate())
{
	_downloads = new RadioDownloads(&_network, this);
	_analyzer = new RadioAnalyzer(this);

	connect(_downloads, &RadioDownloads::finished, this, &FocusRadio::onDownloaded);
	connect(_downloads, &RadioDownloads::failed, this, &FocusRadio::onDownloadFailed);
	connect(_analyzer, &RadioAnalyzer::finished, this, &FocusRadio::onAnalysed);

	_tick.setInterval(ProgressTickMs);
	connect(&_tick, &QTimer::timeout, this, &FocusRadio::onTick);

	_fadeTimer.setInterval(FadeStepMs);
	connect(&_fadeTimer, &QTimer::timeout, this, [this]()
	{
		double	t = _fadeMs > 0 ? qMin(1.0, double(_fadeClock.elapsed()) / _fadeMs) : 1.0;

		// Equal power: the two together stay as loud as one, with no dip in the middle.
		active().fade = std::sin(t * 1.5707963267948966);
		standby().fade = std::cos(t * 1.5707963267948966);
		applyVolumes();

		if (t >= 1.0)
			finishFade();
	});

	// Headphones in or out: both decks follow the system's default output. Looked at
	// when the list changes, again once the desktop has had time to switch its default
	// over, and at the start of every track -- the default can change with no change to
	// the list at all, from the desktop's sound settings.
	_settle.setSingleShot(true);
	_settle.setInterval(SettleMs);

	connect(&_settle, &QTimer::timeout, this, &FocusRadio::followDefaultOutput);
	connect(&_devices, &QMediaDevices::audioOutputsChanged, this, [this]()
	{
		followDefaultOutput();
		_settle.start();
	});
}

FocusRadio::~FocusRadio()
{
	if (_libraryOpen)
	{
		saveResume();
		endPlay(active(), QStringLiteral("stopped"));
	}
}

void	FocusRadio::rebuildDeck(Deck &deck)
{
	int	index = &deck == &_decks[0] ? 0 : 1;

	deck.output = new QAudioOutput(QMediaDevices::defaultAudioOutput(), this);
	deck.player = new QMediaPlayer(this);
	deck.player->setAudioOutput(deck.output);
	deck.output->setVolume(0.0);

	connect(deck.player, &QMediaPlayer::mediaStatusChanged, this, [this, index]()
	{
		onDeckStatus(index);
	});
	connect(deck.player, &QMediaPlayer::errorOccurred, this, [this, index](QMediaPlayer::Error error,
		const QString &message)
	{
		if (error != QMediaPlayer::NoError)
			onDeckError(index, message);
	});
}

void	FocusRadio::followDefaultOutput()
{
	QAudioDevice	output = QMediaDevices::defaultAudioOutput();

	if (output.isNull())
		return;

	for (Deck &deck : _decks)
	{
		if (deck.output && deck.output->device().id() != output.id())
			deck.output->setDevice(output);
	}
}

FocusRadio::Deck	&FocusRadio::active()
{
	return _decks[_active];
}

const FocusRadio::Deck	&FocusRadio::active() const
{
	return _decks[_active];
}

FocusRadio::Deck	&FocusRadio::standby()
{
	return _decks[1 - _active];
}

// ------------------------------------------------------------------- library

bool	FocusRadio::openLibrary(const QString &databasePath, const QString &cacheFolder)
{
	_cacheFolder = cacheFolder;
	QDir().mkpath(_cacheFolder);

	// The players only exist once the radio is used: someone who never picks it pays
	// nothing for it.
	for (Deck &deck : _decks)
	{
		if (!deck.player)
			rebuildDeck(deck);
	}

	_libraryOpen = _library.open(databasePath);

	if (!_libraryOpen)
	{
		setState(Failed, QStringLiteral("The radio library could not be opened"));
		return false;
	}

	seedStarter();
	applyScope();

	// Tracks downloaded before the downloader stopped clipping their first few kilobytes
	// are fetched again rather than played with a damaged start.
	if (_library.state(QStringLiteral("cacheFormat")) != QLatin1String("2"))
	{
		for (const RadioLibrary::Entry &entry : _library.entries())
		{
			if (!entry.file.isEmpty())
				forget(entry.id);
		}

		_library.setState(QStringLiteral("cacheFormat"), QStringLiteral("2"));
	}

	// A track whose file went missing from the cache is simply not cached any more.
	for (const RadioLibrary::Entry &entry : _library.entries())
	{
		if (!entry.file.isEmpty() && !QFileInfo::exists(entry.file))
			_library.setFile(entry.id, QString(), 0);
	}

	QString	checked = _library.state(QStringLiteral("source:freelofi:status"));

	_sourceStatus = checked;
	refreshStats();

	return true;
}

bool	FocusRadio::ensureLibrary()
{
	if (_libraryOpen)
		return true;

	QString	data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
	QString	cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);

	return openLibrary(data + QStringLiteral("/radio/library.sqlite"), cache + QStringLiteral("/radio"));
}

void	FocusRadio::seedStarter()
{
	QFile	file(QString::fromLatin1(StarterResource));

	if (!file.open(QIODevice::ReadOnly))
		return;

	QJsonObject	root = QJsonDocument::fromJson(file.readAll()).object();
	QJsonArray	tracks = root.value(QStringLiteral("tracks")).toArray();

	for (const QJsonValue &value : std::as_const(tracks))
	{
		QJsonObject			track = value.toObject();
		RadioLibrary::Entry	entry;

		entry.source = root.value(QStringLiteral("source")).toString();
		entry.sourceKey = track.value(QStringLiteral("key")).toString();
		entry.url = track.value(QStringLiteral("url")).toString();
		entry.title = track.value(QStringLiteral("title")).toString();
		entry.artist = track.value(QStringLiteral("artist")).toString();
		entry.album = track.value(QStringLiteral("album")).toString();
		entry.durationMs = track.value(QStringLiteral("durationMs")).toInt();
		entry.licence = root.value(QStringLiteral("licence")).toString();
		entry.licenceUrl = root.value(QStringLiteral("licenceUrl")).toString();
		entry.attribution = root.value(QStringLiteral("attribution")).toString();
		entry.sourcePage = track.value(QStringLiteral("sourcePage")).toString();

		if (entry.sourceKey.isEmpty() || !RadioSources::licenceAllowed(entry.licence))
			continue;

		_starterKeys.insert(entry.sourceKey);

		qint64	id = _library.upsertDiscovered(entry);

		// The offline tool's measurements, written once; later runs of the tool on this
		// machine overwrite them with their own.
		if (id > 0 && _library.entry(id).bpm <= 0.0 && track.contains(QStringLiteral("bpm")))
		{
			_library.setMusic(id, track.value(QStringLiteral("bpm")).toDouble(),
				track.value(QStringLiteral("energy")).toDouble(-1.0),
				track.value(QStringLiteral("vocal")).toDouble(-1.0),
				track.value(QStringLiteral("cluster")).toInt(-1));
		}
	}
}

void	FocusRadio::applyScope()
{
	bool	full = _scope == QLatin1String("full");

	for (const RadioLibrary::Entry &entry : _library.entries())
	{
		bool	wanted = full || _starterKeys.contains(entry.sourceKey);

		if (entry.enabled != wanted)
			_library.setEnabled(entry.id, wanted);
	}
}

void	FocusRadio::refreshSources()
{
	if (!ensureLibrary() || _refreshing)
		return;

	_refreshing = true;

	RadioSources::discover(&_network, QStringLiteral("freelofi"),
		[this](const QVector<RadioLibrary::Entry> &entries, const QString &error)
	{
		_refreshing = false;

		QString	when = QDateTime::currentDateTime().toString(QStringLiteral("d MMM HH:mm"));

		if (entries.isEmpty())
		{
			// The source being down changes nothing for the listener: the library keeps
			// everything it already knew.
			_sourceStatus = QStringLiteral("freelofi.com unreachable (%1) at %2; playing from the library")
				.arg(error, when);
		}
		else
		{
			for (RadioLibrary::Entry entry : entries)
			{
				if (RadioSources::licenceAllowed(entry.licence))
					_library.upsertDiscovered(entry);
			}

			applyScope();

			_sourceStatus = QStringLiteral("freelofi.com: %1 tracks listed, checked %2").arg(entries.size()).arg(when);
			_library.setState(QStringLiteral("source:freelofi:checked"), QString::number(now()));
		}

		_library.setState(QStringLiteral("source:freelofi:status"), _sourceStatus);
		refreshStats();
	});
}

// ------------------------------------------------------------------- choosing

bool	FocusRadio::online() const
{
	if (now() < _offlineUntil)
		return false;

	QNetworkInformation	*network = QNetworkInformation::instance();

	return !network || network->reachability() != QNetworkInformation::Reachability::Disconnected;
}

QVector<RadioTrack>	FocusRadio::candidates(QVector<RadioLibrary::Entry> *entries) const
{
	QVector<RadioLibrary::Entry>	all = _library.entries();
	QVector<RadioTrack>				tracks;
	qint64							at = now();

	entries->clear();

	for (const RadioLibrary::Entry &entry : std::as_const(all))
	{
		if (!eligible(entry, at))
			continue;

		RadioTrack	track = RadioLibrary::toTrack(entry);

		track.cached = cachedOnDisk(entry);

		tracks.append(track);
		entries->append(entry);
	}

	return tracks;
}

qint64	FocusRadio::chooseNext(QString *reason)
{
	QVector<RadioLibrary::Entry>	entries;
	QVector<RadioTrack>				tracks = candidates(&entries);
	RadioSelector::Options			options;

	options.online = online();

	// The track playing now is never its own successor, whatever the history says.
	for (int index = tracks.size() - 1; index >= 0; index--)
	{
		if (tracks[index].id == active().trackId && tracks.size() > 1)
		{
			tracks.remove(index);
			entries.remove(index);
		}
	}

	RadioPick	pick = RadioSelector::pick(tracks, _library.history(), RadioProfile::forKey(profile()),
		now(), _random, options);

	if (pick.index < 0)
		return 0;

	if (reason)
	{
		*reason = describe(entries[pick.index], profile(), pick.exploring);

		if (pick.relaxLevel > 0)
			*reason += QStringLiteral(" · small pool: ") + RadioSelector::relaxStepName(pick.relaxLevel);
	}

	return tracks[pick.index].id;
}

QString	FocusRadio::describe(const RadioLibrary::Entry &entry, const QString &profile, bool exploring)
{
	QString	why;

	if (entry.plays == 0)
		why = QStringLiteral("New to you");
	else if (entry.liked > 0)
		why = QStringLiteral("One you liked");
	else
	{
		qint64	days = (now() - entry.lastPlayed) / 86400;

		why = days >= 1 ? QStringLiteral("Last heard %1 day%2 ago").arg(days).arg(days == 1 ? "" : "s")
			: QStringLiteral("Heard earlier today");
	}

	if (exploring && entry.plays > 0)
		why += QStringLiteral(" · exploring");

	return why + QStringLiteral(" · for ") + profileName(profile);
}

void	FocusRadio::prepareNext()
{
	_nextId = chooseNext(&_nextReason);

	if (_nextId != 0)
	{
		makeReady(_nextId, false);

		// The next album's artwork too, so it is there the moment the track starts.
		fetchArtwork(_nextId);
	}

	topUpBuffer();
}

void	FocusRadio::topUpBuffer()
{
	if (!online() || _downloads->queued() > 1)
		return;

	QVector<RadioLibrary::Entry>	entries;
	QVector<RadioTrack>				tracks = candidates(&entries);
	int								buffered = 0;

	for (const RadioTrack &track : std::as_const(tracks))
	{
		if (track.cached && track.plays == 0 && track.id != _nextId && track.id != active().trackId)
			buffered++;
	}

	if (buffered >= OfflineBuffer)
		return;

	// The selector's own next-but-one, as if the current and next had been played.
	QVector<RadioPlay>	history = _library.history();

	history.append({ active().trackId, now() });
	history.append({ _nextId, now() });

	for (int index = tracks.size() - 1; index >= 0; index--)
	{
		if (tracks[index].cached || tracks[index].id == _nextId)
			tracks.remove(index);
	}

	RadioPick	pick = RadioSelector::pick(tracks, history, RadioProfile::forKey(profile()), now(), _random);

	if (pick.index >= 0)
		makeReady(tracks[pick.index].id, false);
}

bool	FocusRadio::isReady(qint64 trackId) const
{
	if (trackId == 0)
		return false;

	RadioLibrary::Entry	entry = _library.entry(trackId);

	return cachedOnDisk(entry) && entry.status == QLatin1String("accepted");
}

void	FocusRadio::makeReady(qint64 trackId, bool urgent)
{
	RadioLibrary::Entry	entry = _library.entry(trackId);

	if (entry.id == 0)
		return;

	if (cachedOnDisk(entry))
	{
		if (entry.status == QLatin1String("new"))
			_analyzer->analyse(trackId, entry.file);

		return;
	}

	if (!online())
	{
		onDownloadFailed(trackId, QStringLiteral("offline"));
		return;
	}

	QString	suffix = QFileInfo(QUrl(entry.url).path()).suffix();

	_downloads->fetch(trackId, QUrl(entry.url),
		_cacheFolder + QStringLiteral("/%1.%2").arg(trackId).arg(suffix.isEmpty() ? QStringLiteral("mp3") : suffix),
		urgent);
}

// ------------------------------------------------------------------- playback

void	FocusRadio::play()
{
	if (!ensureLibrary())
		return;

	// Once a day the source is asked what is new; in the background, and only once the
	// listener has asked for music.
	qint64	checked = _library.state(QStringLiteral("source:freelofi:checked")).toLongLong();

	if (now() - checked > SourceRefreshHours * 3600)
		refreshSources();

	if (_state == Paused && active().trackId != 0)
	{
		active().player->play();
		_tick.start();
		setState(Playing);
		return;
	}

	if (_state == Playing || _state == Loading)
		return;

	_failuresInARow = 0;

	// Picking up where the last run stopped, if it was recently.
	QStringList	resume = _library.state(QStringLiteral("resume")).split(QLatin1Char('|'));

	if (resume.size() == 3 && now() - resume[2].toLongLong() < ResumeWindowSecs)
	{
		qint64				id = resume[0].toLongLong();
		RadioLibrary::Entry	entry = _library.entry(id);

		_library.setState(QStringLiteral("resume"), QString());

		if (entry.id != 0 && eligible(entry, now()))
		{
			_nextReason = QStringLiteral("Picking up where you left off");
			startTrack(id, 0, resume[1].toLongLong());
			return;
		}
	}

	qint64	id = chooseNext(&_nextReason);

	if (id == 0)
	{
		setState(Failed, online() ? QStringLiteral("Nothing left to play: the library is empty")
			: QStringLiteral("Offline, and nothing has been downloaded yet"));
		return;
	}

	startTrack(id, 0);
}

void	FocusRadio::pause()
{
	if (_state == Loading)
	{
		_waitingFor = 0;
		setState(active().trackId != 0 ? Paused : Idle);
		return;
	}

	if (_state != Playing)
		return;

	if (_fading)
		finishFade();

	active().player->pause();
	_tick.stop();
	saveResume();
	setState(Paused);
}

void	FocusRadio::stop()
{
	if (!_libraryOpen)
		return;

	saveResume();

	if (_fading)
		finishFade();

	endPlay(active(), QStringLiteral("stopped"));
	stopDeck(active());
	stopDeck(standby());

	_waitingFor = 0;
	_transitionAtMs = -1;
	_tick.stop();

	setState(Idle);
	emit trackChanged();
}

void	FocusRadio::next()
{
	if (!ensureLibrary())
		return;

	if (active().trackId == 0 || _state == Idle || _state == Failed)
	{
		play();
		return;
	}

	advance(SkipFadeMs, QStringLiteral("skipped"));
}

void	FocusRadio::advance(int fadeMs, const QString &outcome)
{
	_transitionAtMs = -1;

	if (_nextId == 0)
		_nextId = chooseNext(&_nextReason);

	if (_nextId == 0)
	{
		endPlay(active(), outcome);
		stopDeck(active());
		setState(Failed, QStringLiteral("Nothing left to play"));
		return;
	}

	endPlay(active(), outcome);
	startTrack(_nextId, fadeMs);
}

void	FocusRadio::previous()
{
	if (!ensureLibrary())
		return;

	// The track before the one playing now.
	QVector<RadioLibrary::Play>	recent = _library.recentPlays(4);

	for (const RadioLibrary::Play &play : std::as_const(recent))
	{
		if (play.trackId != active().trackId)
		{
			replay(play.trackId);
			return;
		}
	}
}

void	FocusRadio::replay(qint64 trackId)
{
	if (!ensureLibrary() || _library.entry(trackId).id == 0)
		return;

	if (active().trackId != 0 && (_state == Playing || _state == Paused))
		endPlay(active(), QStringLiteral("skipped"));

	_nextReason = QStringLiteral("Replayed on request");
	startTrack(trackId, _state == Playing ? SkipFadeMs : 0);
}

void	FocusRadio::seek(qint64 milliseconds)
{
	if (active().trackId != 0)
		active().player->setPosition(qBound(qint64(0), milliseconds, durationMs()));
}

void	FocusRadio::startTrack(qint64 trackId, int fadeMs, qint64 startAtMs)
{
	RadioLibrary::Entry	entry = _library.entry(trackId);

	if (!isReady(trackId))
	{
		_waitingFor = trackId;
		_pendingSeek[1 - _active] = startAtMs;
		setState(Loading, QStringLiteral("Fetching “%1”…").arg(entry.title));
		makeReady(trackId, true);
		return;
	}

	_waitingFor = 0;

	if (_fading)
		finishFade();

	followDefaultOutput();

	bool	crossfade = fadeMs > 0 && active().trackId != 0
		&& active().player->playbackState() == QMediaPlayer::PlayingState;

	// The track arrives on the standby deck either way; without a fade the outgoing one
	// simply stops first.
	if (!crossfade)
		stopDeck(active());

	Deck	&incoming = standby();

	incoming.trackId = trackId;
	incoming.gain = entry.lufs < 0.0
		? qBound(0.15, std::pow(10.0, (TargetLufs - entry.lufs) / 20.0), 1.0)
		: UnmeasuredGain;
	incoming.fade = crossfade ? 0.0 : 1.0;
	incoming.playId = _library.recordPlayStart(trackId, profile(), now());

	if (startAtMs <= 0)
		startAtMs = _pendingSeek[1 - _active];

	_pendingSeek[1 - _active] = startAtMs;

	incoming.player->setSource(QUrl::fromLocalFile(entry.file));
	incoming.player->play();

	_active = 1 - _active;

	if (crossfade)
		beginFade(fadeMs);

	applyVolumes();

	_pickReason = _nextReason;
	_nextReason.clear();
	_nextId = 0;

	_artUrl.clear();

	if (QString file = artworkFile(entry); !file.isEmpty() && QFileInfo::exists(file))
		_artUrl = QUrl::fromLocalFile(file).toString();
	else
		fetchArtwork(trackId);

	_tick.start();
	setState(Playing);
	emit trackChanged();

	// The next one is chosen now, with this one already in the history, and fetched
	// while this one plays.
	prepareNext();
	trimCache();
	refreshStats();
}

void	FocusRadio::beginFade(int fadeMs)
{
	_fadeMs = fadeMs;
	_fading = true;
	_fadeClock.start();
	_fadeTimer.start();
}

void	FocusRadio::finishFade()
{
	_fadeTimer.stop();
	_fading = false;

	active().fade = 1.0;
	stopDeck(standby());
	applyVolumes();
}

void	FocusRadio::endPlay(Deck &deck, const QString &outcome)
{
	if (deck.playId == 0)
		return;

	qint64	listened = deck.player->position();

	// "Completed" means heard through to the fade, whatever the exact last position.
	if (outcome == QLatin1String("completed") && deck.player->duration() > 0)
		listened = deck.player->duration();

	_library.recordPlayEnd(deck.playId, int(listened), outcome);
	deck.playId = 0;
}

void	FocusRadio::stopDeck(Deck &deck)
{
	deck.player->stop();
	deck.player->setSource(QUrl());
	deck.output->setVolume(0.0);
	deck.trackId = 0;
	deck.playId = 0;
	deck.fade = 1.0;
}

void	FocusRadio::applyVolumes()
{
	qreal	duck = _ducked ? DuckLevel : 1.0;

	for (Deck &deck : _decks)
	{
		if (deck.output)
			deck.output->setVolume(deck.trackId != 0 ? float(_volume * deck.gain * deck.fade * duck) : 0.0f);
	}
}

void	FocusRadio::setVolume(qreal volume)
{
	_volume = qBound(0.0, volume, 1.0);
	applyVolumes();
}

void	FocusRadio::setDucked(bool ducked)
{
	_ducked = ducked;
	applyVolumes();
}

void	FocusRadio::onTick()
{
	emit positionChanged();

	if (_state != Playing || _fading)
		return;

	qint64	position = active().player->position();
	qint64	duration = active().player->duration();

	if (position - _lastSaveMs > 10000 || position < _lastSaveMs)
	{
		_lastSaveMs = position;
		saveResume();
	}

	if (duration <= 0)
		return;

	qint64	remaining = duration - position;
	int		crossfadeMs = _crossfadeSeconds * 1000;

	// A mood change mid-track: a slower, longer fade, once the next track is ready.
	if (_transitionAtMs >= 0 && position >= _transitionAtMs && isReady(_nextId))
	{
		advance(8000, QStringLiteral("skipped"));
		return;
	}

	if (crossfadeMs > 0 && remaining <= crossfadeMs && isReady(_nextId))
		advance(int(qMax<qint64>(500, remaining)), QStringLiteral("completed"));
}

void	FocusRadio::onDeckStatus(int deckIndex)
{
	Deck	&deck = _decks[deckIndex];

	QMediaPlayer::MediaStatus	status = deck.player->mediaStatus();

	if ((status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) && _pendingSeek[deckIndex] > 0)
	{
		deck.player->setPosition(_pendingSeek[deckIndex]);
		_pendingSeek[deckIndex] = 0;
	}

	if (status == QMediaPlayer::BufferedMedia && deckIndex == _active)
		_failuresInARow = 0;

	if (status == QMediaPlayer::InvalidMedia)
	{
		onDeckError(deckIndex, QStringLiteral("the player could not open the file"));
		return;
	}

	// The end of a track with no crossfade (or the next not ready in time).
	if (status == QMediaPlayer::EndOfMedia && deckIndex == _active && deck.trackId != 0)
	{
		endPlay(deck, QStringLiteral("completed"));

		if (isReady(_nextId))
			startTrack(_nextId, 0);
		else
		{
			if (_nextId == 0)
				_nextId = chooseNext(&_nextReason);

			stopDeck(deck);

			if (_nextId == 0)
				setState(Failed, QStringLiteral("Nothing left to play"));
			else
				startTrack(_nextId, 0);
		}
	}
}

void	FocusRadio::onDeckError(int deckIndex, const QString &message)
{
	Deck	&deck = _decks[deckIndex];
	qint64	trackId = deck.trackId;

	if (trackId == 0)
		return;

	qWarning("pomodoro: focus radio: track %lld would not play: %s", trackId, qPrintable(message));

	// Not held against the file. The analyzer already decoded it end to end before it was
	// allowed to play, so a player error here is far more likely the machine -- no audio
	// device, a busy sound server -- than the track. It is only set aside for an hour;
	// a file that is really broken is caught, and removed, by the analysis instead.
	if (deck.playId != 0)
		_library.recordPlayEnd(deck.playId, 0, QStringLiteral("failed"));

	deck.playId = 0;
	_library.setFailedUntil(trackId, now() + 3600);
	stopDeck(deck);

	if (deckIndex != _active)
		return;

	if (++_failuresInARow >= MaximumFailuresInARow)
	{
		setState(Failed, QStringLiteral("Several tracks in a row would not play. Is a sound output available?"));
		return;
	}

	_nextId = chooseNext(&_nextReason);

	if (_nextId != 0)
		startTrack(_nextId, 0);
	else
		setState(Failed, QStringLiteral("Nothing left to play"));
}

void	FocusRadio::onDownloaded(qint64 trackId, const QString &file, qint64 bytes)
{
	_library.setFile(trackId, file, bytes);
	_analyzer->analyse(trackId, file);
}

void	FocusRadio::onDownloadFailed(qint64 trackId, const QString &reason)
{
	qWarning("pomodoro: focus radio: download of track %lld failed: %s", trackId, qPrintable(reason));

	// Set aside for a few hours rather than for good: sites have bad days.
	_library.setFailedUntil(trackId, now() + 6 * 3600);

	// Two failures close together read as the network, not the tracks: the radio plays
	// from the cache for a couple of minutes before trying again.
	_offlineUntil = now() + 120;

	if (trackId == _waitingFor)
	{
		_waitingFor = 0;

		if (++_failuresInARow >= MaximumFailuresInARow)
		{
			setState(Failed, QStringLiteral("Could not download any music: check the connection"));
			return;
		}

		qint64	other = chooseNext(&_nextReason);

		if (other != 0)
			startTrack(other, 0);
		else
			setState(Failed, QStringLiteral("Offline, and nothing else is downloaded"));
	}
	else if (trackId == _nextId)
		prepareNext();
}

void	FocusRadio::onAnalysed(const RadioAnalyzer::Result &result)
{
	qint64	trackId = result.trackId;
	QString	verdict = result.verdict;
	QString	reason = result.reason;

	if (verdict != QLatin1String("rejected") && !result.fingerprint.isEmpty())
	{
		// The same recording, already in the library under another name, is not a new track.
		for (const RadioLibrary::Entry &other : _library.entries())
		{
			if (other.id == trackId || other.duplicateOf != 0 || other.fingerprint.isEmpty()
				|| other.status == QLatin1String("rejected"))
			{
				continue;
			}

			if (RadioAnalyzer::fingerprintSimilarity(result.fingerprint, other.fingerprint)
				>= RadioAnalyzer::DuplicateSimilarity)
			{
				_library.setDuplicateOf(trackId, other.id);
				verdict = QStringLiteral("rejected");
				reason = QStringLiteral("the same recording as “%1”").arg(other.title);
				break;
			}
		}
	}

	if (result.ok)
		_library.setLoudness(trackId, result.lufs, result.peak, result.quality, result.fingerprint, result.durationMs);

	_library.setStatus(trackId, verdict, reason);

	if (verdict == QLatin1String("rejected"))
		forget(trackId);

	bool	accepted = verdict == QLatin1String("accepted");

	if (trackId == _waitingFor)
	{
		if (accepted)
			startTrack(trackId, active().trackId != 0 ? SkipFadeMs : 0);
		else
		{
			_waitingFor = 0;

			qint64	other = chooseNext(&_nextReason);

			if (other != 0)
				startTrack(other, 0);
			else
				setState(Failed, QStringLiteral("Nothing left to play"));
		}
	}
	else if (trackId == _nextId && !accepted)
		prepareNext();

	refreshStats();
}

void	FocusRadio::forget(qint64 trackId)
{
	RadioLibrary::Entry	entry = _library.entry(trackId);

	if (!entry.file.isEmpty())
		QFile::remove(entry.file);

	_library.setFile(trackId, QString(), 0);
}

void	FocusRadio::trimCache()
{
	qint64	limit = qint64(_cacheLimitMb) * 1024 * 1024;
	RadioLibrary::Stats	stats = _library.stats(now());

	if (stats.cachedBytes <= limit)
		return;

	QVector<RadioLibrary::Entry>	files;

	for (const RadioLibrary::Entry &entry : _library.entries())
	{
		// Never what is playing, what is about to, or what the listener asked to keep.
		if (entry.file.isEmpty() || entry.pinned || entry.liked > 0 || entry.id == active().trackId
			|| entry.id == _nextId || entry.id == _waitingFor)
		{
			continue;
		}

		files.append(entry);
	}

	// Heard tracks first, longest ago first; the unheard buffer last of all.
	std::sort(files.begin(), files.end(), [](const RadioLibrary::Entry &a, const RadioLibrary::Entry &b)
	{
		if ((a.plays > 0) != (b.plays > 0))
			return a.plays > 0;

		return a.lastPlayed < b.lastPlayed;
	});

	qint64	total = stats.cachedBytes;

	for (const RadioLibrary::Entry &entry : std::as_const(files))
	{
		if (total <= limit)
			break;

		total -= entry.fileBytes;
		forget(entry.id);
	}
}

void	FocusRadio::saveResume()
{
	if (!_libraryOpen)
		return;

	if (active().trackId == 0)
		return;

	_library.setState(QStringLiteral("resume"), QStringLiteral("%1|%2|%3")
		.arg(active().trackId).arg(active().player->position()).arg(now()));
}

void	FocusRadio::setState(State state, const QString &status)
{
	if (_state == state && _status == status)
		return;

	_state = state;
	_status = status;

	emit stateChanged();
}

// ------------------------------------------------------------------- feedback

void	FocusRadio::like()
{
	qint64	id = active().trackId;

	if (id == 0)
		return;

	bool	liking = _library.entry(id).liked <= 0;

	_library.setLiked(id, liking ? 1 : 0);
	_library.setPinned(id, liking);
	emit trackChanged();
	refreshStats();
}

void	FocusRadio::dislike()
{
	qint64	id = active().trackId;

	if (id == 0)
		return;

	_library.setLiked(id, -1);
	next();
}

void	FocusRadio::hide()
{
	qint64	id = active().trackId;

	if (id == 0)
		return;

	_library.setHidden(id, true);
	_library.setPinned(id, false);
	next();
}

// ------------------------------------------------------------------- properties

FocusRadio::State	FocusRadio::state() const
{
	return _state;
}

QString	FocusRadio::statusText() const
{
	if (!_status.isEmpty())
		return _status;

	switch (_state)
	{
		case Loading:
			return QStringLiteral("Loading…");
		case Playing:
			return QStringLiteral("Playing");
		case Paused:
			return QStringLiteral("Paused");
		case Failed:
			return QStringLiteral("Stopped");
		default:
			return QString();
	}
}

qint64	FocusRadio::trackId() const
{
	return active().trackId;
}

QString	FocusRadio::title() const
{
	return active().trackId ? _library.entry(active().trackId).title : QString();
}

QString	FocusRadio::artist() const
{
	return active().trackId ? _library.entry(active().trackId).artist : QString();
}

QString	FocusRadio::album() const
{
	return active().trackId ? _library.entry(active().trackId).album : QString();
}

QString	FocusRadio::credit() const
{
	return active().trackId ? _library.entry(active().trackId).attribution : QString();
}

QString	FocusRadio::licence() const
{
	return active().trackId ? _library.entry(active().trackId).licence : QString();
}

QString	FocusRadio::licenceUrl() const
{
	return active().trackId ? _library.entry(active().trackId).licenceUrl : QString();
}

QString	FocusRadio::sourcePage() const
{
	return active().trackId ? _library.entry(active().trackId).sourcePage : QString();
}

int	FocusRadio::liked() const
{
	return active().trackId ? _library.entry(active().trackId).liked : 0;
}

QString	FocusRadio::pickReason() const
{
	return _pickReason;
}

QString	FocusRadio::artUrl() const
{
	return active().trackId ? _artUrl : QString();
}

QString	FocusRadio::artworkFile(const RadioLibrary::Entry &entry) const
{
	QString	key = RadioSources::artworkKey(entry);

	return key.isEmpty() ? QString() : _cacheFolder + QStringLiteral("/art/") + key + QStringLiteral(".jpg");
}

void	FocusRadio::fetchArtwork(qint64 trackId)
{
	RadioLibrary::Entry	entry = _library.entry(trackId);
	QString				file = artworkFile(entry);
	QString				url = RadioSources::artworkUrl(entry);

	if (file.isEmpty() || url.isEmpty() || QFileInfo::exists(file) || _artFetching.contains(file) || !online())
		return;

	_artFetching.insert(file);

	QNetworkRequest	request{ QUrl(url) };

	request.setTransferTimeout(20000);
	request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Pomodoro-FocusRadio/1.0"));

	QNetworkReply	*reply = _network.get(request);

	connect(reply, &QNetworkReply::finished, this, [this, reply, file]()
	{
		reply->deleteLater();
		_artFetching.remove(file);

		QByteArray	data = reply->readAll();

		// A picture, and of a sane size: an error page or a runaway download is not kept.
		if (reply->error() != QNetworkReply::NoError
			|| !reply->header(QNetworkRequest::ContentTypeHeader).toString().startsWith(QLatin1String("image/"))
			|| data.size() > 2 * 1024 * 1024)
		{
			return;
		}

		QDir().mkpath(QFileInfo(file).absolutePath());

		QSaveFile	out(file);

		if (!out.open(QIODevice::WriteOnly))
			return;

		out.write(data);

		if (!out.commit())
			return;

		// Still the album playing: show it now.
		if (active().trackId != 0 && artworkFile(_library.entry(active().trackId)) == file)
		{
			_artUrl = QUrl::fromLocalFile(file).toString();
			emit trackChanged();
		}

		refreshStats();
	});
}

QString	FocusRadio::mood() const
{
	return _mood;
}

void	FocusRadio::setMood(const QString &mood)
{
	if (_mood == mood)
		return;

	QString	before = profile();

	_mood = mood;
	emit moodChanged();

	if (profile() != before && _state == Playing)
	{
		// The next pick follows the new mood; the track playing now fades out early
		// only if there is a good while of it left.
		prepareNext();

		if (durationMs() - positionMs() > TransitionMinimumRemainingMs)
			_transitionAtMs = positionMs() + 2000;
	}
}

int	FocusRadio::sessionMode() const
{
	return _sessionMode;
}

void	FocusRadio::setSessionMode(int mode)
{
	if (_sessionMode == mode)
		return;

	QString	before = profile();

	_sessionMode = mode;
	emit moodChanged();

	if (profile() != before && _state == Playing)
	{
		prepareNext();

		if (durationMs() - positionMs() > TransitionMinimumRemainingMs)
			_transitionAtMs = positionMs() + TransitionDelayMs;
	}
}

QString	FocusRadio::profile() const
{
	if (_sessionMode == 1)
		return QStringLiteral("shortBreak");

	if (_sessionMode == 2)
		return QStringLiteral("longBreak");

	if (_mood == QLatin1String("auto"))
	{
		int	hour = QTime::currentTime().hour();

		return hour >= 22 || hour < 6 ? QStringLiteral("night") : QStringLiteral("deep");
	}

	return _mood;
}

int	FocusRadio::crossfadeSeconds() const
{
	return _crossfadeSeconds;
}

void	FocusRadio::setCrossfadeSeconds(int seconds)
{
	seconds = qBound(0, seconds, 12);

	if (_crossfadeSeconds == seconds)
		return;

	_crossfadeSeconds = seconds;
	emit settingsChanged();
}

int	FocusRadio::cacheLimitMb() const
{
	return _cacheLimitMb;
}

void	FocusRadio::setCacheLimitMb(int megabytes)
{
	megabytes = qBound(200, megabytes, 100000);

	if (_cacheLimitMb == megabytes)
		return;

	_cacheLimitMb = megabytes;
	emit settingsChanged();

	if (_libraryOpen)
		trimCache();
}

QString	FocusRadio::scope() const
{
	return _scope;
}

void	FocusRadio::setScope(const QString &scope)
{
	QString	wanted = scope == QLatin1String("full") ? scope : QStringLiteral("starter");

	if (_scope == wanted)
		return;

	_scope = wanted;
	emit settingsChanged();

	if (_libraryOpen)
	{
		applyScope();

		// The full catalogue needs its listing; the starter has its own.
		if (_scope == QLatin1String("full"))
			refreshSources();

		if (_state == Playing)
			prepareNext();

		refreshStats();
	}
}

qint64	FocusRadio::positionMs() const
{
	return active().trackId ? active().player->position() : 0;
}

qint64	FocusRadio::durationMs() const
{
	return active().trackId ? active().player->duration() : 0;
}

QVariantMap	FocusRadio::stats() const
{
	return _stats;
}

QVariantList	FocusRadio::history() const
{
	return _history;
}

QVariantList	FocusRadio::credits() const
{
	return _credits;
}

QString	FocusRadio::sourceStatus() const
{
	return _sourceStatus;
}

void	FocusRadio::refreshStats()
{
	if (!_libraryOpen)
		return;

	RadioLibrary::Stats	stats = _library.stats(now());

	_stats = {
		{ QStringLiteral("pool"), stats.pool },
		{ QStringLiteral("known"), stats.known },
		{ QStringLiteral("uniqueHeard"), stats.uniqueHeard },
		{ QStringLiteral("hours"), stats.hoursListened },
		{ QStringLiteral("newThisWeek"), stats.newThisWeek },
		{ QStringLiteral("explored"), stats.pool > 0 ? qMin(100, qRound(100.0 * stats.uniqueHeard / stats.pool)) : 0 },
		{ QStringLiteral("cached"), stats.cached },
		{ QStringLiteral("cachedMb"), qRound(stats.cachedBytes / 1048576.0) },
		{ QStringLiteral("rejected"), stats.rejected },
		{ QStringLiteral("review"), stats.review },
	};

	QHash<qint64, RadioLibrary::Entry>	byId;
	QVector<RadioLibrary::Entry>		entries = _library.entries();

	for (const RadioLibrary::Entry &entry : std::as_const(entries))
		byId.insert(entry.id, entry);

	_history.clear();

	for (const RadioLibrary::Play &play : _library.recentPlays(40))
	{
		RadioLibrary::Entry	entry = byId.value(play.trackId);

		QString	art = artworkFile(entry);

		_history.append(QVariantMap {
			{ QStringLiteral("trackId"), play.trackId },
			{ QStringLiteral("art"), !art.isEmpty() && QFileInfo::exists(art) ? QUrl::fromLocalFile(art).toString() : QString() },
			{ QStringLiteral("title"), entry.title },
			{ QStringLiteral("artist"), entry.artist },
			{ QStringLiteral("album"), entry.album },
			{ QStringLiteral("at"), QDateTime::fromSecsSinceEpoch(play.at) },
			{ QStringLiteral("outcome"), play.outcome },
			{ QStringLiteral("liked"), entry.liked },
		});
	}

	// The credits: every album heard, with its licence and the credit line it asks for.
	_credits.clear();

	QMap<QString, QVariantMap>	albums;

	for (const RadioLibrary::Entry &entry : std::as_const(entries))
	{
		if (entry.plays == 0)
			continue;

		QString		key = entry.artist + QChar(0x1f) + entry.album;
		QVariantMap	&row = albums[key];

		row[QStringLiteral("artist")] = entry.artist;
		row[QStringLiteral("album")] = entry.album;
		row[QStringLiteral("licence")] = entry.licence;
		row[QStringLiteral("licenceUrl")] = entry.licenceUrl;
		row[QStringLiteral("attribution")] = entry.attribution;
		row[QStringLiteral("sourcePage")] = entry.sourcePage;
		row[QStringLiteral("tracks")] = row.value(QStringLiteral("tracks")).toInt() + 1;
	}

	for (const QVariantMap &row : std::as_const(albums))
		_credits.append(row);

	emit statsChanged();
}
