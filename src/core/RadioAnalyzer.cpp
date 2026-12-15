#include "RadioAnalyzer.hpp"

#include <QRegularExpression>
#include <QStandardPaths>
#include <QtEndian>

#include <cmath>

namespace
{
	// How much of the file each stage reads. Loudness wants the whole track; the
	// fingerprint only its first two minutes, which is plenty to recognise a recording.
	const char	*FingerprintSeconds = "120";

	// Below this a track is a sketch, not something to sit through a focus block with.
	constexpr int		MinimumDurationMs = 60000;

	// Loudness steps, in LU over three seconds, that are worth a look and that are out.
	constexpr double	JumpForReview = 12.0;
	constexpr double	JumpForReject = 18.0;

	constexpr double	SilenceForReview = 0.10;
	constexpr double	SilenceForReject = 0.25;

	int	popcount(quint32 value)
	{
		int	count = 0;

		while (value)
		{
			value &= value - 1;
			count++;
		}

		return count;
	}
}

RadioAnalyzer::RadioAnalyzer(QObject *parent)
	: QObject(parent)
{
	_ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
	_nice = QStandardPaths::findExecutable(QStringLiteral("nice"));
}

bool	RadioAnalyzer::available() const
{
	return !_ffmpeg.isEmpty();
}

bool	RadioAnalyzer::busy() const
{
	return _process != nullptr || !_queue.isEmpty();
}

void	RadioAnalyzer::analyse(qint64 trackId, const QString &file)
{
	for (const Job &job : std::as_const(_queue))
	{
		if (job.trackId == trackId)
			return;
	}

	if (_process && _current.trackId == trackId)
		return;

	_queue.enqueue({ trackId, file });

	if (!_process)
		startNext();
}

void	RadioAnalyzer::startNext()
{
	if (_queue.isEmpty())
		return;

	_current = _queue.dequeue();
	_result = Result();
	_result.trackId = _current.trackId;
	_stage = 0;

	if (!available())
	{
		// Played unmeasured rather than refused.
		_result.ok = true;
		_result.verdict = QStringLiteral("accepted");
		_result.reason = QStringLiteral("not measured: ffmpeg is not installed");
		emit finished(_result);
		startNext();
		return;
	}

	runStage();
}

void	RadioAnalyzer::runStage()
{
	QStringList	args;

	if (_stage == 0)
	{
		args = { QStringLiteral("-nostats"), QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"),
			QStringLiteral("-i"), _current.file,
			QStringLiteral("-af"), QStringLiteral("ebur128=peak=true:framelog=info,silencedetect=n=-50dB:d=2"),
			QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-") };
	}
	else
	{
		args = { QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-nostdin"),
			QStringLiteral("-i"), _current.file, QStringLiteral("-t"), QString::fromLatin1(FingerprintSeconds),
			QStringLiteral("-f"), QStringLiteral("chromaprint"), QStringLiteral("-fp_format"), QStringLiteral("raw"),
			QStringLiteral("-") };
	}

	_process = new QProcess(this);

	// Loudness writes its report to stderr; the fingerprint writes itself to stdout.
	_process->setProcessChannelMode(_stage == 0 ? QProcess::MergedChannels : QProcess::SeparateChannels);

	connect(_process, &QProcess::finished, this, &RadioAnalyzer::onProcessFinished);

	// Niced, so analysing in the background never competes with the timer or the music.
	if (!_nice.isEmpty())
		_process->start(_nice, QStringList { QStringLiteral("-n"), QStringLiteral("15"), _ffmpeg } + args);
	else
		_process->start(_ffmpeg, args);
}

void	RadioAnalyzer::onProcessFinished(int exitCode, QProcess::ExitStatus status)
{
	bool		clean = status == QProcess::NormalExit && exitCode == 0;

	// Bytes first: the fingerprint is binary and must not pass through a QString.
	QByteArray	output = _process->readAllStandardOutput();
	QString		log = _stage == 0 ? QString::fromUtf8(output) : QString();

	if (_stage == 1)
		_result.fingerprint = clean ? output : QByteArray();

	_process->deleteLater();
	_process = nullptr;

	if (_stage == 0)
	{
		qint64	trackId = _result.trackId;

		_result = parseLoudness(log, clean);
		_result.trackId = trackId;

		judge(_result);

		if (_result.verdict == QLatin1String("rejected"))
		{
			emit finished(_result);
			startNext();
			return;
		}

		_stage = 1;
		runStage();
		return;
	}

	emit finished(_result);
	startNext();
}

RadioAnalyzer::Result	RadioAnalyzer::parseLoudness(const QString &log, bool exitedCleanly)
{
	Result	result;

	static const QRegularExpression	frame(QStringLiteral("t:\\s*([0-9.]+)\\s.*?S:\\s*(-?[0-9.]+)"));
	static const QRegularExpression	integrated(QStringLiteral("^\\s*I:\\s*(-?[0-9.]+) LUFS"),
		QRegularExpression::MultilineOption);
	static const QRegularExpression	range(QStringLiteral("^\\s*LRA:\\s*(-?[0-9.]+) LU"),
		QRegularExpression::MultilineOption);
	static const QRegularExpression	peak(QStringLiteral("^\\s*Peak:\\s*(-?[0-9.inf]+) dBFS"),
		QRegularExpression::MultilineOption);
	static const QRegularExpression	silence(QStringLiteral("silence_duration:\\s*([0-9.]+)"));
	static const QRegularExpression	decodeError(QStringLiteral("(Error while decoding|Invalid data found|corrupt)"),
		QRegularExpression::CaseInsensitiveOption);

	// Short-term loudness once a second, from the 10 Hz frame log.
	QVector<double>	shortTerm;
	double			lastTime = 0.0;
	int				nextSecond = 1;

	auto	frames = frame.globalMatch(log);

	while (frames.hasNext())
	{
		auto	match = frames.next();
		double	time = match.captured(1).toDouble();

		lastTime = qMax(lastTime, time);

		if (time + 0.05 >= nextSecond)
		{
			shortTerm.append(match.captured(2).toDouble());
			nextSecond++;
		}
	}

	// The summary at the end, which follows the last frame line.
	int		summary = log.lastIndexOf(QLatin1String("Summary:"));
	QString	tail = summary >= 0 ? log.mid(summary) : QString();

	auto	integratedMatch = integrated.match(tail);
	auto	rangeMatch = range.match(tail);
	auto	peakMatch = peak.match(tail);

	result.durationMs = int(lastTime * 1000.0);

	double	silent = 0.0;
	auto	silences = silence.globalMatch(log);

	while (silences.hasNext())
		silent += silences.next().captured(1).toDouble();

	result.silenceRatio = lastTime > 0.0 ? qBound(0.0, silent / lastTime, 1.0) : 0.0;

	int	errors = 0;
	auto	errorMatches = decodeError.globalMatch(log);

	while (errorMatches.hasNext())
	{
		errorMatches.next();
		errors++;
	}

	if (!exitedCleanly || !integratedMatch.hasMatch() || errors > 5)
	{
		result.ok = false;
		result.verdict = QStringLiteral("rejected");
		result.reason = QStringLiteral("corrupt or unreadable");
		return result;
	}

	result.ok = true;
	result.lufs = integratedMatch.captured(1).toDouble();
	result.lra = rangeMatch.hasMatch() ? rangeMatch.captured(1).toDouble() : 0.0;

	bool	peakOk = false;

	result.peak = peakMatch.hasMatch() ? peakMatch.captured(1).toDouble(&peakOk) : 0.0;

	if (!peakOk)
		result.peak = -60.0;

	// The biggest rise in short-term loudness against the quietest of the three
	// seconds before it, ignoring the first and last eight seconds: fade-ins and a
	// final hit are expected, a jump in the middle of a track is not.
	for (int second = 8; second < shortTerm.size() - 8; second++)
	{
		double	before = qMin(qMin(shortTerm[second - 1], shortTerm[second - 2]), shortTerm[second - 3]);

		// Ignore rises out of silence, which silencedetect already accounts for.
		if (before < -50.0)
			continue;

		result.biggestJump = qMax(result.biggestJump, shortTerm[second] - before);
	}

	return result;
}

void	RadioAnalyzer::judge(Result &result)
{
	if (!result.ok)
		return;

	QStringList	concerns;

	result.verdict = QStringLiteral("accepted");

	auto	reject = [&result](const QString &why)
	{
		result.verdict = QStringLiteral("rejected");
		result.reason = why;
	};

	if (result.durationMs > 0 && result.durationMs < MinimumDurationMs)
	{
		reject(QStringLiteral("shorter than a minute"));
		return;
	}

	if (result.lufs < -40.0)
	{
		reject(QStringLiteral("almost silent"));
		return;
	}

	if (result.silenceRatio > SilenceForReject)
	{
		reject(QStringLiteral("%1% silence").arg(qRound(result.silenceRatio * 100)));
		return;
	}

	if (result.biggestJump > JumpForReject)
	{
		reject(QStringLiteral("sudden %1 LU jump in volume").arg(qRound(result.biggestJump)));
		return;
	}

	if (result.silenceRatio > SilenceForReview)
		concerns << QStringLiteral("%1% silence").arg(qRound(result.silenceRatio * 100));

	if (result.biggestJump > JumpForReview)
		concerns << QStringLiteral("%1 LU jump in volume").arg(qRound(result.biggestJump));

	if (!concerns.isEmpty())
	{
		result.verdict = QStringLiteral("review");
		result.reason = concerns.join(QStringLiteral(", "));
	}

	// Quality: a clean master scores high. Clipping past full scale and a very wide
	// loudness range (quiet passages that fall away, loud ones that leap out) both make
	// for worse background listening.
	double	quality = 0.85;

	if (result.peak > 0.5)
		quality -= qMin(0.25, (result.peak - 0.5) * 0.1);

	if (result.lra > 12.0)
		quality -= qMin(0.25, (result.lra - 12.0) * 0.04);

	quality -= result.silenceRatio;

	result.quality = qBound(0.1, quality, 1.0);
}

double	RadioAnalyzer::fingerprintSimilarity(const QByteArray &a, const QByteArray &b)
{
	int	countA = a.size() / 4;
	int	countB = b.size() / 4;

	if (countA < 30 || countB < 30)
		return 0.0;

	auto	at = [](const QByteArray &data, int index)
	{
		return qFromLittleEndian<quint32>(data.constData() + index * 4);
	};

	double	best = 0.0;

	// A re-encode can shift the start by a fraction of a second; a few items either way
	// covers that. Each item is about an eighth of a second.
	for (int offset = -16; offset <= 16; offset++)
	{
		int	compared = 0;
		int	differing = 0;

		for (int index = 0; index < countA; index++)
		{
			int	other = index + offset;

			if (other < 0 || other >= countB)
				continue;

			differing += popcount(at(a, index) ^ at(b, other));
			compared++;
		}

		if (compared < 30)
			continue;

		best = qMax(best, 1.0 - double(differing) / (32.0 * compared));
	}

	return best;
}
