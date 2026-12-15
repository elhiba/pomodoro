#ifndef RADIO_DOWNLOADS_HPP
#define RADIO_DOWNLOADS_HPP

#include <QElapsedTimer>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVector>

// The download queue behind Focus Radio. Polite and patient by design:
//
//   * one file at a time, and at least a couple of seconds between requests to the same
//     host, so the app is never a burden on a free site;
//   * a file arrives as name.part and is renamed only once complete, so a half-written
//     file is never mistaken for a track;
//   * an interrupted download resumes from where it stopped with an HTTP Range request;
//   * a failure is retried with a growing delay, then reported, and the radio moves on.
//
// Urgent requests -- the track about to play -- jump the queue.
class RadioDownloads : public QObject
{
	Q_OBJECT

	public:
		explicit RadioDownloads(QNetworkAccessManager *network, QObject *parent = nullptr);

		void	fetch(qint64 trackId, const QUrl &url, const QString &destination, bool urgent);
		void	cancel(qint64 trackId);
		bool	pending(qint64 trackId) const;
		int		queued() const;

		// For the tests: no pause between requests.
		void	setPolitenessMs(int milliseconds);

		static constexpr int	PolitenessMs = 2000;
		static constexpr int	MaximumAttempts = 3;
		static constexpr qint64	MaximumBytes = 40 * 1024 * 1024;

	signals:
		void	finished(qint64 trackId, const QString &file, qint64 bytes);
		void	failed(qint64 trackId, const QString &reason);

	private:
		struct Job
		{
			qint64	trackId = 0;
			QUrl	url;
			QString	destination;
			int		attempts = 0;
		};

		QNetworkAccessManager	*_network;
		QVector<Job>			_queue;
		Job						_current;
		QPointer<QNetworkReply>	_reply;
		QFile					_part;
		QTimer					_wait;
		QElapsedTimer			_sinceLast;
		int						_politenessMs = PolitenessMs;

		void	startNext();
		void	begin();
		void	onReadyRead();
		void	onFinished();
		void	retryOrFail(const QString &reason);
};

#endif
