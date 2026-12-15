#include "SoundPlayer.hpp"

#include <QAudioDevice>
#include <QDebug>
#include <QUrl>

namespace
{
	// qt_add_qml_module puts the module's RESOURCES under this prefix. QML reaches them
	// with a relative path, C++ has to spell the whole thing out. If the module URI in
	// CMakeLists.txt ever changes, these two lines change with it.
	const char *const	AlarmSource = "qrc:/qt/qml/Pomodoro/assets/sounds/alarmWood.wav";
	const char *const	ClickSource = "qrc:/qt/qml/Pomodoro/assets/sounds/button.wav";
}

SoundPlayer::SoundPlayer(QObject *parent)
	: QObject(parent)
{
	connect(&_alarm, &QSoundEffect::statusChanged, this, &SoundPlayer::onStatusChanged);
	connect(&_click, &QSoundEffect::statusChanged, this, &SoundPlayer::onStatusChanged);

	// Loading is asynchronous. Setting the sources here rather than on the first play
	// means the samples are decoded long before the first session ends.
	_alarm.setSource(QUrl(QLatin1String(AlarmSource)));
	_click.setSource(QUrl(QLatin1String(ClickSource)));

	applyVolume();

	// The list changing is only half the story. Plugging in a headset changes the list
	// first and the system's default a moment later, and picking another output in the
	// desktop's sound settings changes the default without touching the list at all.
	// Either way the signal fired too early, or never, and the alarm stayed on the old
	// output while the music moved. So the list changing is followed by a second look
	// once the desktop has settled, and the alarm looks again every time it rings.
	_settle.setSingleShot(true);
	_settle.setInterval(SettleMs);

	connect(&_settle, &QTimer::timeout, this, &SoundPlayer::followDefaultOutput);
	connect(&_devices, &QMediaDevices::audioOutputsChanged, this, [this]()
	{
		followDefaultOutput();
		_settle.start();
	});

	followDefaultOutput();
}

void	SoundPlayer::followDefaultOutput()
{
	QAudioDevice	output = QMediaDevices::defaultAudioOutput();

	if (output.isNull())
		return;

	if (_alarm.audioDevice().id() != output.id())
		_alarm.setAudioDevice(output);

	if (_click.audioDevice().id() != output.id())
		_click.setAudioDevice(output);
}

qreal	SoundPlayer::volume() const
{
	return _volume;
}

void	SoundPlayer::setVolume(qreal volume)
{
	volume = qBound(0.0, volume, 1.0);

	if (qFuzzyCompare(_volume, volume))
		return;

	_volume = volume;
	applyVolume();

	emit volumeChanged();
}

void	SoundPlayer::playAlarm()
{
	if (qFuzzyIsNull(_volume))
		return;

	followDefaultOutput();
	_alarm.play();
}

void	SoundPlayer::playClick()
{
	if (qFuzzyIsNull(_volume))
		return;

	followDefaultOutput();

	// Restarting the sample keeps rapid clicks responsive instead of dropping them.
	_click.stop();
	_click.play();
}

void	SoundPlayer::onStatusChanged()
{
	QSoundEffect	*effect = qobject_cast<QSoundEffect *>(sender());

	if (effect && effect->status() == QSoundEffect::Error)
		qWarning() << "pomodoro: could not load sound" << effect->source();
}

void	SoundPlayer::applyVolume()
{
	_alarm.setVolume(_volume);
	_click.setVolume(_volume * ClickVolumeScale);
}
