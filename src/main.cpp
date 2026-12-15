#include <QApplication>
#include <QDir>
#include <QFont>
#include <QIcon>
#include <QLockFile>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QStandardPaths>

#include "AppFont.hpp"
#include "AppSettings.hpp"
#include "InstanceBridge.hpp"

#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
#include "ShellIdentity.hpp"
#endif

static QString	instanceLockPath()
{
	// The runtime directory is per user and cleared on logout, which is exactly the
	// lifetime a "one copy running" lock wants. Temp is the fallback for systems
	// that do not provide one.
	QString	directory = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);

	if (directory.isEmpty())
		directory = QDir::tempPath();

	return directory + QStringLiteral("/pomodoro.lock");
}

int main(int ac, char **av)
{
#ifdef Q_OS_WIN
	// DirectWrite rather than GDI for text, which is Qt's default only from 6.8 on. GDI
	// has no colour glyphs and a thin fallback, so a Discord name written in emoji or in
	// fancy Unicode letters (𝓝𝓪𝓶𝓮) came out as black outlines or empty boxes; DirectWrite
	// draws emoji in colour and finds a font for every character Windows has one for.
	// Left alone when QT_QPA_PLATFORM is already set, so it can still be overridden.
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
		qputenv("QT_QPA_PLATFORM", "windows:fontengine=directwrite");
#endif

#if defined(Q_OS_LINUX)
	// Through XWayland on a Wayland desktop, as the release AppImage already runs. Wayland
	// does not let an app place its own windows, keep one above the others, or learn that
	// it was minimised -- and the mini timer needs all three: it is meant to float in a
	// corner of the user's choosing, on top, while the main window is away. Natively it
	// appeared wherever GNOME put it, could be buried under other windows, and could not
	// remember where it was dragged. Left alone when QT_QPA_PLATFORM is set, so native
	// Wayland is still one variable away, and when there is no X server to talk to.
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")
		&& qgetenv("XDG_SESSION_TYPE") == "wayland" && !qEnvironmentVariableIsEmpty("DISPLAY"))
	{
		qputenv("QT_QPA_PLATFORM", "xcb");
	}
#endif

	// QApplication rather than QGuiApplication: QSystemTrayIcon and QMenu come from Qt
	// Widgets, and there is no Qt Quick equivalent for a system tray entry.
	QApplication	pomodoro(ac, av);

	// The window is hidden to the tray rather than closed, and quitting is explicit
	// (Ctrl+Q, the tray menu, or the settings drawer). Leaving this on would let a
	// hidden window take the application down with it.
	QApplication::setQuitOnLastWindowClosed(false);

	// Set before anything touches QSettings: these decide where the
	// configuration file lands (~/.config/elhiba/pomodoro.conf).
	QApplication::setOrganizationName("elhiba");
	QApplication::setApplicationName("pomodoro");
	QApplication::setApplicationVersion(QStringLiteral(POMODORO_VERSION_STRING));
	QApplication::setDesktopFileName("pomodoro");

#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
	// Introduces the app to the desktop it is running on. On Windows that is the
	// AppUserModelID and a Start menu entry, without which the media flyout calls it
	// "Unknown app"; on Linux it is a .desktop file under ~/.local/share, without which
	// an AppImage never appears in the launcher at all. Both are per-user and need no
	// administrator.
	registerShellIdentity();
#endif

	// What the task switcher and the dock show while the window is minimised. On Wayland
	// the compositor prefers the desktop entry named above, which only resolves once the
	// app is installed, so this is the fallback that makes an uninstalled build look
	// right too.
	QApplication::setWindowIcon(
		QIcon(QStringLiteral(":/qt/qml/Pomodoro/assets/icons/pomodoroLogoTransport.png")));

	// A second copy would fight the first over tasks.json, sessions.json and the settings
	// file, and two timers counting at once is nobody's idea of focus.
	//
	// QLockFile rather than QSharedMemory: a shared memory segment survives a process
	// that is killed or crashes, so one bad exit would leave the app permanently
	// convinced it is already running. QLockFile records the owning pid and reclaims
	// the lock once that process is gone.
	QLockFile	instanceLock(instanceLockPath());

	instanceLock.setStaleLockTime(0);

	if (!instanceLock.tryLock(100))
	{
		// Closing the window only minimises it by default, so the copy already running
		// is very likely sitting in the dock. Bring it back rather than exiting without
		// anything appearing to happen.
		if (InstanceBridge::askRunningInstanceToRaise())
			qInfo("pomodoro is already running, raising the existing window");
		else
			qWarning("pomodoro is already running");

		return EXIT_SUCCESS;
	}

	// Qt Quick Controls picks the platform's native style by default from Qt 6.7 on
	// (Windows/FluentWinUI3 on Windows, macOS on Mac), and a native style refuses every
	// "background:" and "contentItem:" this UI sets -- so the buttons drew their native
	// square behind the custom one, the scroll bars came out oversized, and the icons
	// were tinted with the system palette, turning black under a light Windows theme.
	// Basic honours all of it, so the app looks the same everywhere and owes nothing to
	// the desktop's theme. Must be set before the first QML file is loaded.
	QQuickStyle::setStyle(QStringLiteral("Basic"));

	// Draw on the CPU rather than through Direct3D/OpenGL. This is a handful of
	// rectangles, some text and a few SVG icons -- nothing the GPU pipeline buys
	// anything for -- and going through it costs a 3D context, about sixty megabytes of
	// driver allocations, and enough GPU activity that NVIDIA's overlay mistakes a
	// pomodoro timer for a game. Software rendering is pixel for pixel the same here,
	// measurably cheaper, and works on machines whose graphics drivers are old, broken
	// or virtualised.
	//
	// Skipped when QT_QUICK_BACKEND is already set, so anyone who wants the GPU path
	// back can ask for it without a rebuild.
	if (qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND"))
		QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);

	// The font chosen in the settings goes on before the first window is built; AppFont,
	// below, carries later changes to what is already on screen.
	QString	systemFamily = QGuiApplication::font().family();

	AppFont::applyAtStartup(QSettings().value(QStringLiteral("appearance/font")).toString());

	QQmlApplicationEngine	engine;

	QObject::connect(
		&engine, &QQmlApplicationEngine::objectCreationFailed,
		&pomodoro, []() { QCoreApplication::exit(EXIT_FAILURE); },
		Qt::QueuedConnection
	);

	engine.loadFromModule("Pomodoro", "Main");

	AppFont	appFont(engine.singletonInstance<AppSettings *>("Pomodoro", "AppSettings"), systemFamily);

	return pomodoro.exec();
}
