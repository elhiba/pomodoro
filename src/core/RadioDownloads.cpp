#include "RadioDownloads.hpp"

#include <QDir>
#include <QFileInfo>
#include <QNetworkRequest>

namespace
{
	// 5 s, then 20 s, between attempts.
	int	backoffMs(int attempts)
	{
		return attempts <= 1 ? 5000 : 20000;
	}
}

RadioDownloads::RadioDownloads(QNetworkAccessManager *network, QObject *parent)
	: QObject(parent)
	, _network(network)
{
	_wait.setSingleShot(true);
	connect(&_wait, &QTimer::timeout, this, &RadioDownloads::begin);
}

void	RadioDownloads::setPolitenessMs(int milliseconds)
{
	_politenessMs = qMax(0, milliseconds);
}

bool	RadioDownloads::pending(qint64 trackId) const
{
	if (_current.trackId == trackId)
		return true;

	for (const Job &job : _queue)
	{
		if (job.trackId == trackId)
			return true;
	}

	return false;
}

int	RadioDownloads::queued() const
{
	return _queue.size() + (_current.trackId != 0 ? 1 : 0);
}

void	RadioDownloads::fetch(qint64 trackId, const QUrl &url, const QString &destination, bool urgent)
{
	if (_current.trackId == trackId)
		return;

	for (int index = 0; index < _queue.size(); index++)
	{
		if (_queue[index].trackId != trackId)
			continue;

		// Already waiting: an urgent request moves it to the front.
		if (urgent && index > 0)
			_queue.move(index, 0);

		return;
	}

	Job	job;

	job.trackId = trackId;
	job.url = url;
	job.destination = destination;

	if (urgent)
		_queue.prepend(job);
	else
		_queue.append(job);

	if (_current.trackId == 0 && !_wait.isActive())
		startNext();
}

void	RadioDownloads::cancel(qint64 trackId)
{
	for (int index = _queue.size() - 1; index >= 0; index--)
	{
		if (_queue[index].trackId == trackId)
			_queue.remove(index);
	}

	// The current download is left to finish: it is already most of the way there, and
	// the .part keeps what arrived either way.
}

void	RadioDownloads::startNext()
{
	if (_current.trackId != 0 || _queue.isEmpty())
		return;

	_current = _queue.takeFirst();

	// Spaced out from the last request rather than fired straight after it.
	qint64	since = _sinceLast.isValid() ? _sinceLast.elapsed() : _politenessMs;
	int		wait = int(qMax<qint64>(0, _politenessMs - since));

	_wait.start(wait);
}

void	RadioDownloads::begin()
{
	if (_current.trackId == 0)
		return;

	QDir().mkpath(QFileInfo(_current.destination).absolutePath());

	_part.setFileName(_current.destination + QStringLiteral(".part"));

	// Whatever a previous attempt left behind is kept and continued.
	if (!_part.open(QIODevice::Append))
	{
		Job	job = _current;

		_current = Job();
		emit failed(job.trackId, QStringLiteral("Cannot write to the cache folder"));
		startNext();
		return;
	}

	QNetworkRequest	request(_current.url);

	request.setTransferTimeout(30000);
	request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Pomodoro-FocusRadio/1.0"));
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

	if (_part.size() > 0)
		request.setRawHeader("Range", "bytes=" + QByteArray::number(_part.size()) + "-");

	_sinceLast.start();
	_reply = _network->get(request);

	// What this request asked to resume from, for the one check on its first data.
	_reply->setProperty("resumeFrom", _part.size());

	connect(_reply, &QNetworkReply::readyRead, this, &RadioDownloads::onReadyRead);
	connect(_reply, &QNetworkReply::finished, this, &RadioDownloads::onFinished);
}

void	RadioDownloads::onReadyRead()
{
	if (!_reply)
		return;

	int	statusCode = _reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

	// Asked to resume and the server sent the whole file instead: start the file over.
	// Decided once, on the reply's first data, and only for a request that did ask to
	// resume. Checked on every piece, it used to fire on the second piece of a perfectly
	// ordinary download and throw the first piece away, so every track arrived with its
	// first few kilobytes missing.
	if (!_reply->property("checked").toBool())
	{
		_reply->setProperty("checked", true);

		if (statusCode == 200 && _reply->property("resumeFrom").toLongLong() > 0)
		{
			_part.resize(0);
			_part.seek(0);
		}
	}

	if (statusCode != 200 && statusCode != 206)
		return;

	QByteArray	data = _reply->readAll();

	_part.write(data);
	_reply->setProperty("received", _reply->property("received").toLongLong() + data.size());

	if (_part.size() > MaximumBytes)
		_reply->abort();
}

void	RadioDownloads::onFinished()
{
	QNetworkReply	*reply = _reply;

	_reply.clear();

	if (!reply)
		return;

	reply->deleteLater();

	int		statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	QString	type = reply->header(QNetworkRequest::ContentTypeHeader).toString();

	if (reply->error() == QNetworkReply::NoError && (statusCode == 200 || statusCode == 206))
	{
		QByteArray	rest = reply->readAll();

		_part.write(rest);
		reply->setProperty("received", reply->property("received").toLongLong() + rest.size());
	}

	// Fewer bytes than the server announced is a dropped connection, whatever the reply
	// says. Some Qt versions report a connection closed mid-body as a clean finish, which
	// would have kept half a track as if it were the whole of it.
	bool		ok = false;
	qint64		announced = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong(&ok);
	bool		truncated = ok && announced > 0 && reply->property("received").toLongLong() < announced;

	_part.close();

	if (_part.size() > MaximumBytes)
	{
		_part.remove();
		retryOrFail(QStringLiteral("The file is far too large for a track"));
		return;
	}

	// 416: the .part was already complete, and the server says there is nothing left.
	bool	complete = (reply->error() == QNetworkReply::NoError && (statusCode == 200 || statusCode == 206)
			&& !truncated)
		|| statusCode == 416;

	if (!complete)
	{
		// A 404 or 410 is not going to fix itself.
		if (statusCode == 404 || statusCode == 410)
		{
			_part.remove();
			_current.attempts = MaximumAttempts;
		}

		retryOrFail(reply->errorString());
		return;
	}

	// Plainly not audio -- an HTML error page served with 200 -- is not kept.
	if (type.startsWith(QLatin1String("text/")))
	{
		_part.remove();
		_current.attempts = MaximumAttempts;
		retryOrFail(QStringLiteral("The server sent a web page instead of audio"));
		return;
	}

	QFile::remove(_current.destination);

	if (!QFile::rename(_part.fileName(), _current.destination))
	{
		retryOrFail(QStringLiteral("Cannot write to the cache folder"));
		return;
	}

	Job	job = _current;

	_current = Job();

	emit finished(job.trackId, job.destination, QFileInfo(job.destination).size());

	startNext();
}

void	RadioDownloads::retryOrFail(const QString &reason)
{
	Job	job = _current;

	_current = Job();
	job.attempts++;

	if (job.attempts < MaximumAttempts)
	{
		// Back of the line, after a pause, keeping the .part for the resume.
		QTimer::singleShot(backoffMs(job.attempts), this, [this, job]()
		{
			if (pending(job.trackId))
				return;

			_queue.append(job);

			if (_current.trackId == 0 && !_wait.isActive())
				startNext();
		});
	}
	else
		emit failed(job.trackId, reason);

	startNext();
}
