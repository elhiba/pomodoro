#include <QFile>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtEndian>
#include <QTest>

#include "RadioAnalyzer.hpp"
#include "RadioDownloads.hpp"
#include "RadioLibrary.hpp"
#include "RadioSelector.hpp"
#include "RadioSources.hpp"

namespace
{
	RadioTrack	track(qint64 id, const QString &artist, const QString &album, int plays = 0, qint64 lastPlayed = 0)
	{
		RadioTrack	t;

		t.id = id;
		t.artist = artist;
		t.album = album;
		t.title = QStringLiteral("t%1").arg(id);
		t.plays = plays;
		t.lastPlayed = lastPlayed;
		t.cached = true;

		return t;
	}

	// A tiny HTTP server for the download tests: serves one body, honours Range, and can
	// be told to cut the first connection off halfway, or to answer 404 or with HTML.
	class TestServer : public QTcpServer
	{
		public:
			QByteArray	body;
			bool		dropFirst = false;
			int			status = 200;
			QByteArray	type = "audio/mpeg";
			int			requests = 0;
			QList<QByteArray>	ranges;

		protected:
			void	incomingConnection(qintptr handle) override
			{
				auto	*socket = new QTcpSocket(this);

				socket->setSocketDescriptor(handle);

				connect(socket, &QTcpSocket::readyRead, socket, [this, socket]()
				{
					QByteArray	request = socket->readAll();
					qint64		from = 0;
					int			at = request.indexOf("Range: bytes=");

					requests++;

					if (at >= 0)
					{
						from = request.mid(at + 13, request.indexOf('-', at + 13) - at - 13).toLongLong();
						ranges.append(QByteArray::number(from));
					}

					if (status != 200)
					{
						socket->write("HTTP/1.1 " + QByteArray::number(status) + " Nope\r\nContent-Length: 0\r\n"
							"Connection: close\r\n\r\n");
						socket->disconnectFromHost();
						return;
					}

					QByteArray	part = body.mid(from);
					QByteArray	head = from > 0 ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";

					head += "Content-Type: " + type + "\r\nContent-Length: " + QByteArray::number(part.size())
						+ "\r\nConnection: close\r\n\r\n";

					socket->write(head);

					if (dropFirst && requests == 1)
					{
						// Half the body, then the connection closes. Closed rather than reset:
						// a reset makes the kernel throw away whatever the client had not read
						// yet, so on a busy machine the half never arrived and there was nothing
						// to resume. A close short of Content-Length is the same dropped
						// download to the client, and the half always gets there.
						socket->write(part.left(part.size() / 2));
						socket->disconnectFromHost();
						return;
					}

					socket->write(part);
					socket->disconnectFromHost();
				});
			}
	};

	bool	haveFfmpeg()
	{
		return !QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty();
	}

	bool	ffmpeg(const QStringList &args)
	{
		QProcess	process;

		process.start(QStringLiteral("ffmpeg"), QStringList { QStringLiteral("-v"), QStringLiteral("error"),
			QStringLiteral("-y") } + args);

		return process.waitForFinished(60000) && process.exitCode() == 0;
	}
}

class TestRadio : public QObject
{
	Q_OBJECT

	private slots:
		// ------------------------------------------------------------ selector

		void	prefersNeverPlayed()
		{
			QVector<RadioTrack>	tracks;

			for (int id = 1; id <= 20; id++)
				tracks.append(track(id, QStringLiteral("A%1").arg(id), QStringLiteral("x"), id == 7 ? 0 : 3, 1000));

			QRandomGenerator	random(1);
			RadioProfile		profile;

			profile.explore = 0.0;

			int	sevens = 0;

			for (int run = 0; run < 50; run++)
			{
				RadioPick	pick = RadioSelector::pick(tracks, {}, profile, 100000, random);

				sevens += tracks[pick.index].id == 7 ? 1 : 0;
			}

			// The only never-played track wins nearly every time.
			QVERIFY2(sevens >= 45, qPrintable(QString::number(sevens)));
		}

		void	neverRepeatsTheLastTrack()
		{
			QVector<RadioTrack>	tracks = { track(1, "a", "x"), track(2, "b", "y") };
			QRandomGenerator	random(2);

			for (int run = 0; run < 30; run++)
			{
				QVector<RadioPlay>	history = { { 1, 100 } };
				RadioPick			pick = RadioSelector::pick(tracks, history, RadioProfile(), 200, random);

				QCOMPARE(tracks[pick.index].id, qint64(2));
			}
		}

		void	avoidsTheSameArtistBackToBack()
		{
			QVector<RadioTrack>	tracks;

			// Four artists, three tracks each.
			for (int id = 1; id <= 12; id++)
				tracks.append(track(id, QStringLiteral("artist%1").arg((id - 1) / 3), QStringLiteral("al%1").arg(id)));

			QRandomGenerator	random(3);
			QVector<RadioPlay>	history;
			QString				previous;
			qint64				now = 1000;

			for (int step = 0; step < 40; step++)
			{
				RadioPick	pick = RadioSelector::pick(tracks, history, RadioProfile(), now, random);

				QVERIFY(pick.index >= 0);
				QVERIFY2(tracks[pick.index].artist != previous || pick.relaxLevel >= 3,
					qPrintable(QStringLiteral("step %1").arg(step)));

				previous = tracks[pick.index].artist;
				tracks[pick.index].plays++;
				tracks[pick.index].lastPlayed = now;
				history.append({ tracks[pick.index].id, now });
				now += 200;
			}
		}

		void	keepsMelodyTwinsApart()
		{
			QVector<RadioTrack>	tracks;

			for (int id = 1; id <= 40; id++)
				tracks.append(track(id, QStringLiteral("a%1").arg(id), QStringLiteral("x%1").arg(id)));

			// 1 and 2 are the same melody.
			tracks[0].cluster = 5;
			tracks[1].cluster = 5;

			QRandomGenerator	random(4);

			for (int run = 0; run < 30; run++)
			{
				QVector<RadioPlay>	history = { { 1, 100 } };
				RadioPick			pick = RadioSelector::pick(tracks, history, RadioProfile(), 200, random);

				QVERIFY(tracks[pick.index].id != 2);
			}
		}

		void	relaxesGracefullyOnTinyPools()
		{
			QRandomGenerator	random(5);

			// One track: it has to repeat, and says it relaxed everything.
			QVector<RadioTrack>	one = { track(1, "a", "x", 5, 100) };
			RadioPick			pick = RadioSelector::pick(one, { { 1, 100 } }, RadioProfile(), 200, random);

			QCOMPARE(pick.index, 0);
			QCOMPARE(pick.relaxLevel, RadioSelector::MaximumRelaxLevel);

			// Nothing at all.
			QCOMPARE(RadioSelector::pick({}, {}, RadioProfile(), 0, random).index, -1);
		}

		void	offlinePlaysOnlyWhatIsCached()
		{
			QVector<RadioTrack>	tracks = { track(1, "a", "x"), track(2, "b", "y"), track(3, "c", "z") };

			tracks[0].cached = false;
			tracks[2].cached = false;

			RadioSelector::Options	options;
			QRandomGenerator		random(6);

			options.online = false;

			for (int run = 0; run < 10; run++)
				QCOMPARE(tracks[RadioSelector::pick(tracks, {}, RadioProfile(), 0, random, options).index].id, qint64(2));

			for (RadioTrack &t : tracks)
				t.cached = false;

			QCOMPARE(RadioSelector::pick(tracks, {}, RadioProfile(), 0, random, options).index, -1);
		}

		void	sameSeedSameChoice()
		{
			QVector<RadioTrack>	tracks;

			for (int id = 1; id <= 30; id++)
				tracks.append(track(id, QStringLiteral("a%1").arg(id % 5), QStringLiteral("x")));

			QRandomGenerator	first(42);
			QRandomGenerator	second(42);

			for (int run = 0; run < 10; run++)
			{
				QCOMPARE(RadioSelector::pick(tracks, {}, RadioProfile(), 0, first).index,
					RadioSelector::pick(tracks, {}, RadioProfile(), 0, second).index);
			}
		}

		void	moodFitUsesEnergyAndTempo()
		{
			RadioProfile	night = RadioProfile::forKey(QStringLiteral("night"));
			RadioTrack		calm = track(1, "a", "x");
			RadioTrack		busy = track(2, "a", "x");

			calm.energy = 0.2;
			calm.bpm = 70;
			busy.energy = 0.9;
			busy.bpm = 128;

			// 128 bpm is allowed to read as a half-time 64, so only energy counts against it.
			QVERIFY(RadioSelector::moodFit(calm, night) >= RadioSelector::moodFit(busy, night) + 0.5);

			// Half-time tempo counts: 140 reads as 70.
			busy.energy = 0.2;
			busy.bpm = 140;
			QCOMPARE(RadioSelector::moodFit(busy, night), 1.0);
		}

		// ------------------------------------------------------------ library

		void	historySurvivesARestart()
		{
			QTemporaryDir	folder;
			QString			path = folder.filePath(QStringLiteral("library.sqlite"));
			qint64			first = 0;

			{
				RadioLibrary	library;

				QVERIFY(library.open(path));

				for (int n = 1; n <= 10; n++)
				{
					RadioLibrary::Entry	entry;

					entry.source = QStringLiteral("test");
					entry.sourceKey = QStringLiteral("test:%1").arg(n);
					entry.url = QStringLiteral("https://example.invalid/%1.mp3").arg(n);
					entry.title = QStringLiteral("Track %1").arg(n);
					entry.artist = QStringLiteral("Artist");
					entry.album = QStringLiteral("Album %1").arg(n % 3);
					entry.licence = QStringLiteral("CC0 1.0");
					entry.attribution = QStringLiteral("none needed");
					entry.enabled = true;

					qint64	id = library.upsertDiscovered(entry);

					if (n == 1)
						first = id;
				}

				qint64	play = library.recordPlayStart(first, QStringLiteral("deep"), 5000);

				library.recordPlayEnd(play, 180000, QStringLiteral("completed"));
				library.setLiked(first, 1);
				library.setStatus(first, QStringLiteral("accepted"));
			}

			// A new process, as far as the library can tell.
			RadioLibrary	reopened;

			QVERIFY(reopened.open(path));
			QCOMPARE(reopened.history().size(), 1);
			QCOMPARE(reopened.history().first().trackId, first);

			RadioLibrary::Entry	entry = reopened.entry(first);

			QCOMPARE(entry.plays, 1);
			QCOMPARE(entry.completions, 1);
			QCOMPARE(entry.liked, 1);
			QCOMPARE(RadioLibrary::toTrack(entry).preference, 1.0);

			// Rediscovering the same track keeps its status and taste.
			RadioLibrary::Entry	again = entry;

			again.title = QStringLiteral("Renamed");
			reopened.upsertDiscovered(again);
			QCOMPARE(reopened.entry(first).status, QStringLiteral("accepted"));
			QCOMPARE(reopened.entry(first).title, QStringLiteral("Renamed"));

			// And the selector, given the reopened history, does not play it again next.
			QVector<RadioTrack>	tracks;

			for (const RadioLibrary::Entry &row : reopened.entries())
				tracks.append(RadioLibrary::toTrack(row));

			QRandomGenerator	random(9);

			for (int run = 0; run < 20; run++)
			{
				RadioPick	pick = RadioSelector::pick(tracks, reopened.history(), RadioProfile(), 6000, random);

				QVERIFY(tracks[pick.index].id != first);
			}
		}

		void	earlySkipsLowerPreference()
		{
			RadioLibrary::Entry	entry;

			entry.earlySkips = 2;
			QVERIFY(RadioLibrary::toTrack(entry).preference < -0.4);

			entry.earlySkips = 0;
			entry.completions = 4;
			QVERIFY(RadioLibrary::toTrack(entry).preference > 0.1);
			QVERIFY(RadioLibrary::toTrack(entry).preference <= 0.6);
		}

		// ------------------------------------------------------------ sources

		void	parsesTheFreeLofiListing()
		{
			QByteArray	listing =
				"#EXTM3U\n"
				"#PLAYLIST:Purrple Cat - Free lofi music (freelofi.com)\n"
				"# Music by Purrple Cat (purrplecat.com), licensed under CC BY 4.0: creativecommons.org/licenses/by/4.0/\n"
				"#EXTINF:158,Purrple Cat - Endless Forest\n"
				"https://purrplecat-audio.pages.dev/audio/endless-forest/01-endless-forest.mp3\n"
				"#EXTINF:222,Purrple Cat - Ancient Trees\n"
				"https://purrplecat-audio.pages.dev/audio/endless-forest/02-ancient-trees.mp3\n"
				"#EXTINF:100,Someone - Not On The Catalogue Host\n"
				"http://elsewhere.example/x.mp3\n";

			QString	error;
			auto	entries = RadioSources::parseFreeLofi(listing, &error);

			QCOMPARE(entries.size(), 2);
			QCOMPARE(entries[1].title, QStringLiteral("Ancient Trees"));
			QCOMPARE(entries[1].artist, QStringLiteral("Purrple Cat"));
			QCOMPARE(entries[1].album, QStringLiteral("Endless Forest"));
			QCOMPARE(entries[1].durationMs, 222000);
			QCOMPARE(entries[1].licence, QStringLiteral("CC BY 4.0"));
			QVERIFY(entries[1].attribution.contains(QStringLiteral("Purrple Cat")));
			QCOMPARE(entries[1].sourceKey, QStringLiteral("freelofi:endless-forest/02-ancient-trees"));

			// No licence statement in the header: nothing is taken.
			QByteArray	unlicensed = listing;

			unlicensed.replace("CC BY 4.0", "all rights reserved");
			QVERIFY(RadioSources::parseFreeLofi(unlicensed, &error).isEmpty());
			QVERIFY(error.contains(QStringLiteral("licence")));
		}

		void	artworkComesFromTheAlbum()
		{
			RadioLibrary::Entry	entry;

			entry.source = QStringLiteral("freelofi");
			entry.sourcePage = QStringLiteral("https://freelofi.com/albums/city-nights-3/");

			QCOMPARE(RadioSources::artworkKey(entry), QStringLiteral("freelofi-city-nights-3"));
			QCOMPARE(RadioSources::artworkUrl(entry), QStringLiteral("https://freelofi.com/assets/og/city-nights-3.jpg"));

			entry.source = QStringLiteral("elsewhere");
			QVERIFY(RadioSources::artworkUrl(entry).isEmpty());
		}

		void	licencesAreChecked()
		{
			QVERIFY(RadioSources::licenceAllowed(QStringLiteral("CC0 1.0")));
			QVERIFY(RadioSources::licenceAllowed(QStringLiteral("CC BY 4.0")));
			QVERIFY(RadioSources::licenceAllowed(QStringLiteral("CC-BY-SA 3.0")));
			QVERIFY(!RadioSources::licenceAllowed(QStringLiteral("CC BY-NC 4.0")));
			QVERIFY(!RadioSources::licenceAllowed(QStringLiteral("CC BY-NC-ND 4.0")));
			QVERIFY(!RadioSources::licenceAllowed(QStringLiteral("All rights reserved")));
		}

		// ------------------------------------------------------------ analysis

		void	judgesLoudnessReports()
		{
			QString	log;

			for (int second = 1; second <= 120; second++)
			{
				// A 20 LU leap at 60 seconds.
				double	s = second == 60 ? -2.0 : -22.0;

				log += QStringLiteral("[Parsed_ebur128_0 @ 0x1] t: %1  TARGET:-23 LUFS    M: -22.0 S: %2     I: -22.0 LUFS\n")
					.arg(second).arg(s);
			}

			log += QStringLiteral("[Parsed_ebur128_0 @ 0x1] Summary:\n\n  Integrated loudness:\n    I:         -14.2 LUFS\n"
				"\n  Loudness range:\n    LRA:         6.0 LU\n\n  True peak:\n    Peak:      -1.0 dBFS\n");

			RadioAnalyzer::Result	result = RadioAnalyzer::parseLoudness(log, true);

			QVERIFY(result.ok);
			QCOMPARE(result.lufs, -14.2);
			QCOMPARE(result.durationMs, 120000);
			QVERIFY(result.biggestJump > 18.0);

			RadioAnalyzer::judge(result);
			QCOMPARE(result.verdict, QStringLiteral("rejected"));

			// Unreadable: no summary, ffmpeg failed.
			RadioAnalyzer::Result	broken = RadioAnalyzer::parseLoudness(QStringLiteral("Invalid data found"), false);

			QCOMPARE(broken.verdict, QStringLiteral("rejected"));
		}

		void	fingerprintsMatchTheSameRecording()
		{
			QByteArray	a(400 * 4, Qt::Uninitialized);
			QByteArray	b(400 * 4, Qt::Uninitialized);
			QRandomGenerator	random(1);

			for (int i = 0; i < 400; i++)
			{
				quint32	value = random.generate();

				qToLittleEndian<quint32>(value, a.data() + i * 4);
				qToLittleEndian<quint32>(random.generate(), b.data() + i * 4);
			}

			QCOMPARE(RadioAnalyzer::fingerprintSimilarity(a, a), 1.0);
			QVERIFY(RadioAnalyzer::fingerprintSimilarity(a, b) < 0.6);

			// Shifted by three items: still the same recording.
			QByteArray	shifted = a.mid(12);

			QVERIFY(RadioAnalyzer::fingerprintSimilarity(a, shifted) > 0.99);
		}

		void	analysesRealFiles()
		{
			if (!haveFfmpeg())
				QSKIP("ffmpeg is not installed");

			QTemporaryDir	folder;
			QString			music = folder.filePath(QStringLiteral("music.mp3"));
			QString			reencoded = folder.filePath(QStringLiteral("reencoded.ogg"));
			QString			other = folder.filePath(QStringLiteral("other.mp3"));
			QString			corrupt = folder.filePath(QStringLiteral("corrupt.mp3"));
			QString			shortFile = folder.filePath(QStringLiteral("short.mp3"));

			// Ninety seconds of a chord over soft noise, its re-encode, something else
			// entirely, a short sketch, and garbage with an .mp3 name.
			QVERIFY(ffmpeg({ "-f", "lavfi", "-i", "sine=f=220:d=90", "-f", "lavfi", "-i", "sine=f=330:d=90",
				"-f", "lavfi", "-i", "anoisesrc=d=90:a=0.03:c=pink:seed=11", "-filter_complex",
				"amix=inputs=3,volume=6dB,tremolo=f=0.5:d=0.6", "-ac", "2", "-b:a", "192k", music }));
			QVERIFY(ffmpeg({ "-i", music, "-c:a", "libvorbis", "-q:a", "2", reencoded }));
			QVERIFY(ffmpeg({ "-f", "lavfi", "-i", "anoisesrc=d=90:a=0.2:c=brown:seed=29", "-f", "lavfi", "-i",
				"sine=f=523:d=90", "-filter_complex", "amix=inputs=2,tremolo=f=3:d=0.9", "-ac", "2", other }));
			QVERIFY(ffmpeg({ "-f", "lavfi", "-i", "sine=f=440:d=20", "-ac", "2", shortFile }));

			QFile	garbage(corrupt);

			QVERIFY(garbage.open(QIODevice::WriteOnly));
			garbage.write(QByteArray(200000, '\x5a'));
			garbage.close();

			RadioAnalyzer	analyzer;
			QSignalSpy		spy(&analyzer, &RadioAnalyzer::finished);

			analyzer.analyse(1, music);
			analyzer.analyse(2, reencoded);
			analyzer.analyse(3, other);
			analyzer.analyse(4, corrupt);
			analyzer.analyse(5, shortFile);

			QTRY_COMPARE_WITH_TIMEOUT(spy.size(), 5, 60000);

			QHash<qint64, RadioAnalyzer::Result>	results;

			for (const QList<QVariant> &call : std::as_const(spy))
			{
				auto	result = call.first().value<RadioAnalyzer::Result>();

				results.insert(result.trackId, result);
			}

			QCOMPARE(results[1].verdict, QStringLiteral("accepted"));
			QVERIFY(results[1].lufs < -5.0 && results[1].lufs > -40.0);
			QVERIFY(!results[1].fingerprint.isEmpty());
			QCOMPARE(results[4].verdict, QStringLiteral("rejected"));
			QCOMPARE(results[5].verdict, QStringLiteral("rejected"));
			QCOMPARE(results[5].reason, QStringLiteral("shorter than a minute"));

			double	same = RadioAnalyzer::fingerprintSimilarity(results[1].fingerprint, results[2].fingerprint);
			double	different = RadioAnalyzer::fingerprintSimilarity(results[1].fingerprint, results[3].fingerprint);

			qInfo("fingerprint similarity: re-encode %.3f, unrelated %.3f", same, different);

			// Synthetic tones make degenerate fingerprints, so unrelated ones only have to
			// score clearly below the re-encode here. On real music the gap is wide: across
			// the 1,128 pairs of starter candidates the highest unrelated score was 0.59,
			// and a trimmed 96 kbps re-encode still scored 0.96 (docs/focus-radio).
			QVERIFY2(same >= RadioAnalyzer::DuplicateSimilarity, qPrintable(QString::number(same)));
			QVERIFY2(different < same - 0.1, qPrintable(QString::number(different)));
		}

		// ------------------------------------------------------------ downloads

		void	interruptedDownloadResumes()
		{
			TestServer	server;

			server.body = QByteArray(600000, '\0');

			for (int i = 0; i < server.body.size(); i++)
				server.body[i] = char(i * 7 % 251);

			server.dropFirst = true;
			QVERIFY(server.listen(QHostAddress::LocalHost));

			QTemporaryDir			folder;
			QNetworkAccessManager	network;
			RadioDownloads			downloads(&network);
			QSignalSpy				done(&downloads, &RadioDownloads::finished);
			QString					destination = folder.filePath(QStringLiteral("1.mp3"));

			downloads.setPolitenessMs(0);
			downloads.fetch(1, QUrl(QStringLiteral("http://127.0.0.1:%1/a.mp3").arg(server.serverPort())),
				destination, true);

			// The first attempt dies halfway; the retry asks for the rest only. Generous: the
			// retry waits out a 5 s backoff, and a loaded CI machine can add to that.
			QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 60000);
			QVERIFY(!server.ranges.isEmpty());
			QVERIFY(server.ranges.first().toLongLong() > 0);

			QFile	file(destination);

			QVERIFY(file.open(QIODevice::ReadOnly));
			QCOMPARE(file.readAll(), server.body);
			QVERIFY(!QFile::exists(destination + QStringLiteral(".part")));
		}

		void	ordinaryDownloadArrivesWhole()
		{
			TestServer	server;

			// Several megabytes, so it reaches the client in many pieces.
			server.body = QByteArray(3 * 1024 * 1024, '\0');

			for (int i = 0; i < server.body.size(); i++)
				server.body[i] = char(i * 13 % 253);

			QVERIFY(server.listen(QHostAddress::LocalHost));

			QTemporaryDir			folder;
			QNetworkAccessManager	network;
			RadioDownloads			downloads(&network);
			QSignalSpy				done(&downloads, &RadioDownloads::finished);
			QString					destination = folder.filePath(QStringLiteral("4.mp3"));

			downloads.setPolitenessMs(0);
			downloads.fetch(4, QUrl(QStringLiteral("http://127.0.0.1:%1/b.mp3").arg(server.serverPort())),
				destination, true);

			QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000);

			QFile	file(destination);

			QVERIFY(file.open(QIODevice::ReadOnly));
			QCOMPARE(file.size(), server.body.size());
			QVERIFY(file.readAll() == server.body);
		}

		void	missingFilesAndWebPagesFail()
		{
			TestServer	server;

			server.status = 404;
			QVERIFY(server.listen(QHostAddress::LocalHost));

			QTemporaryDir			folder;
			QNetworkAccessManager	network;
			RadioDownloads			downloads(&network);
			QSignalSpy				failed(&downloads, &RadioDownloads::failed);

			downloads.setPolitenessMs(0);
			downloads.fetch(2, QUrl(QStringLiteral("http://127.0.0.1:%1/gone.mp3").arg(server.serverPort())),
				folder.filePath(QStringLiteral("2.mp3")), false);

			// A 404 is final at once, not retried.
			QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 5000);
			QCOMPARE(server.requests, 1);

			TestServer	html;

			html.body = "<html>oops</html>";
			html.type = "text/html";
			QVERIFY(html.listen(QHostAddress::LocalHost));

			downloads.fetch(3, QUrl(QStringLiteral("http://127.0.0.1:%1/x.mp3").arg(html.serverPort())),
				folder.filePath(QStringLiteral("3.mp3")), false);

			QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 2, 5000);
			QVERIFY(!QFile::exists(folder.filePath(QStringLiteral("3.mp3"))));
		}
};

QTEST_GUILESS_MAIN(TestRadio)

#include "tst_radio.moc"
