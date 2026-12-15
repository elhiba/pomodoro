#ifndef SOUND_PLAYER_HPP
#define SOUND_PLAYER_HPP

#include <QObject>
#include <QMediaDevices>
#include <QSoundEffect>
#include <QTimer>

#include <QtQml/qqmlregistration.h>

// The short audio cues. QSoundEffect rather than QMediaPlayer on purpose: these are
// small uncompressed WAVs that have to fire the instant they are asked for, which is
// exactly what QSoundEffect is for. QMediaPlayer would add decoding latency.
//
// Registered as a singleton so the buttons scattered around the UI can ask for a click
// without the player being threaded down through every component.
class SoundPlayer : public QObject
{
	Q_OBJECT
	QML_ELEMENT
	QML_SINGLETON

	Q_PROPERTY(qreal volume READ volume WRITE setVolume NOTIFY volumeChanged)

	public:
		explicit SoundPlayer(QObject *parent = nullptr);

		qreal	volume() const;
		void	setVolume(qreal volume);

	public slots:
		void	playAlarm();
		void	playClick();

	signals:
		void	volumeChanged();

	private slots:
		void	onStatusChanged();

	private:
		// A click is a background cue rather than an event, so it sits below the alarm.
		static constexpr qreal	ClickVolumeScale = 0.5;

		QSoundEffect	_alarm;
		QSoundEffect	_click;

		// How long after the device list changes the default is looked at again: long
		// enough for the desktop to have switched over to a newly plugged-in headset.
		static constexpr int	SettleMs = 1500;

		// The cues follow the system's default output, like the music does.
		QMediaDevices	_devices;
		QTimer			_settle;

		qreal	_volume = 0.7;

		void	applyVolume();
		void	followDefaultOutput();
};

#endif
