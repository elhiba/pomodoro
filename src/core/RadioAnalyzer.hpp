#ifndef RADIO_ANALYZER_HPP
#define RADIO_ANALYZER_HPP

#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <QQueue>
#include <QString>

// The in-app half of the analysis pipeline. Runs ffmpeg over a freshly downloaded file,
// once, at low priority, one file at a time, before it is ever played:
//
//   * EBU R128 integrated loudness and true peak, for loudness normalisation;
//   * short-term loudness over time, to catch sudden jumps that would jolt a listener;
//   * silence, to catch tracks that are mostly dead air;
//   * decoding itself, which is what catches a corrupt or truncated file;
//   * a Chromaprint fingerprint of the first two minutes, to catch the same recording
//     arriving twice under different names.
//
// Tempo, energy, vocals and melody similarity need real signal analysis and live in the
// offline tool (tools/radio-analysis), which writes its findings into the same library.
//
// Without an ffmpeg binary the analyzer reports itself unavailable and tracks are played
// unmeasured, at a conservative fixed gain, rather than not at all.
class RadioAnalyzer : public QObject
{
	Q_OBJECT

	public:
		struct Result
		{
			qint64		trackId = 0;
			bool		ok = false;

			// accepted, review or rejected, and why for the last two.
			QString		verdict;
			QString		reason;

			double		lufs = 0.0;
			double		peak = 0.0;
			double		lra = 0.0;
			double		silenceRatio = 0.0;
			double		biggestJump = 0.0;
			int			durationMs = 0;
			double		quality = 0.7;
			QByteArray	fingerprint;
		};

		explicit RadioAnalyzer(QObject *parent = nullptr);

		bool	available() const;

		void	analyse(qint64 trackId, const QString &file);
		bool	busy() const;

		// The pieces, separated from the processes so they can be tested on captured text.
		static Result	parseLoudness(const QString &ffmpegLog, bool exitedCleanly);
		static void		judge(Result &result);

		// 0..1: the share of fingerprint bits that agree at the best alignment. Unrelated
		// recordings sit near 0.5; the same recording, re-encoded, above 0.85.
		static double	fingerprintSimilarity(const QByteArray &a, const QByteArray &b);

		static constexpr double	DuplicateSimilarity = 0.85;

	signals:
		void	finished(const RadioAnalyzer::Result &result);

	private:
		struct Job
		{
			qint64	trackId;
			QString	file;
		};

		QString		_ffmpeg;
		QString		_nice;
		QQueue<Job>	_queue;
		QProcess	*_process = nullptr;
		Job			_current;
		Result		_result;
		int			_stage = 0;

		void	startNext();
		void	runStage();
		void	onProcessFinished(int exitCode, QProcess::ExitStatus status);
};

Q_DECLARE_METATYPE(RadioAnalyzer::Result)

#endif
