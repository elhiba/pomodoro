import QtQuick
import QtQuick.Controls

import Pomodoro

// The small floating timer that stands in for the main window while it is minimised
// (issue #1): the time left and nothing else, always on top, draggable anywhere, and a
// click brings the full window back.
//
// A separate top-level window rather than a shrunken main one, so minimising keeps its
// usual meaning to the desktop -- the app stays in the taskbar and Alt+Tab -- and this
// one stays out of both (Qt.Tool).
Window
{
	id: rootMini

	required property PomodoroTimer timer
	property color themeColor: "#12130F"

	// Asked to bring the main window back.
	signal restoreRequested()
	signal toggleRequested()

	// Sized from the digits, so a longer session ("100:00") or a wider font still fits.
	readonly property int wantedWidth: Math.max(168, Math.ceil(timeLabel.implicitWidth) + 72)
	readonly property int wantedHeight: 60

	width: rootMini.wantedWidth
	height: rootMini.wantedHeight

	// Moved to a monitor with a different scale, Windows can keep the window's old size
	// in pixels while the contents are drawn at the new scale, and the digits spill out
	// of a card that is suddenly too small. The size is put back once the move settles:
	// nudged by a pixel first, because asking for the size it already has does nothing.
	onScreenChanged: Qt.callLater(rootMini.reassertSize)

	function reassertSize()
	{
		rootMini.width = rootMini.wantedWidth + 1
		rootMini.height = rootMini.wantedHeight + 1
		rootMini.width = Qt.binding(() => rootMini.wantedWidth)
		rootMini.height = Qt.binding(() => rootMini.wantedHeight)
	}

	flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint | Qt.WindowDoesNotAcceptFocus

	// Under native Wayland only: a window of its own rather than a child of the main one.
	// Declared inside Main.qml it is made transient for the main window, and Wayland takes
	// a hidden window's transient children down with it, so the mini timer was destroyed
	// a fraction of a millisecond after it was created and never reached the screen.
	// Everywhere else it stays a child: on X11 that is part of what keeps it out of the
	// taskbar and Alt+Tab, which Wayland has no way to ask for at all.
	Component.onCompleted:
		if (Qt.platform.pluginName === "wayland")
			rootMini.transientParent = null

	// Transparent so the rounded card below is the window's real shape.
	color: "transparent"

	// How far the timer always stays from a screen's edges.
	readonly property int edgeMargin: 8

	// A stored position is only trusted if it still lands on a screen; a monitor that has
	// since been unplugged would otherwise strand the timer somewhere nobody can see.
	// Never placed, or placed off screen: bottom right, just above the taskbar. Not the
	// top right, where it would sit on every maximised window's close button.
	function place()
	{
		let x = AppSettings.miniTimerX
		let y = AppSettings.miniTimerY

		if (rootMini.screenAt(x + rootMini.width / 2, y + rootMini.height / 2) === null)
		{
			x = Screen.virtualX + Screen.desktopAvailableWidth - rootMini.width - 24
			y = Screen.virtualY + Screen.desktopAvailableHeight - rootMini.height - 24
		}

		rootMini.x = x
		rootMini.y = y
		rootMini.keepOnScreen()
	}

	// The screen a point is on, or null when it is on none of them.
	function screenAt(x, y)
	{
		// qmllint disable missing-property
		let screens = Qt.application.screens
		// qmllint enable missing-property

		for (let index = 0; index < screens.length; index++)
		{
			let screen = screens[index]

			if (x >= screen.virtualX && x < screen.virtualX + screen.width
				&& y >= screen.virtualY && y < screen.virtualY + screen.height)
			{
				return screen
			}
		}

		return null
	}

	// Pulls the whole timer back inside the screen it is mostly on -- or, dropped in a gap
	// between monitors of different sizes, the nearest one -- so no part of it is ever
	// past an edge. Run whenever it comes to rest, not during a drag, so the window
	// manager's own move is never fought mid-gesture.
	function keepOnScreen()
	{
		let centreX = rootMini.x + rootMini.width / 2
		let centreY = rootMini.y + rootMini.height / 2
		// qmllint disable missing-property
		let screens = Qt.application.screens
		// qmllint enable missing-property
		let target = null
		let nearest = Number.MAX_VALUE

		for (let index = 0; index < screens.length; index++)
		{
			let screen = screens[index]
			let dx = Math.max(screen.virtualX - centreX, 0, centreX - (screen.virtualX + screen.width))
			let dy = Math.max(screen.virtualY - centreY, 0, centreY - (screen.virtualY + screen.height))
			let distance = dx * dx + dy * dy

			if (distance < nearest)
			{
				nearest = distance
				target = screen
			}
		}

		if (target === null)
			return

		let x = Math.max(target.virtualX + rootMini.edgeMargin,
			Math.min(rootMini.x, target.virtualX + target.width - rootMini.width - rootMini.edgeMargin))
		let y = Math.max(target.virtualY + rootMini.edgeMargin,
			Math.min(rootMini.y, target.virtualY + target.height - rootMini.height - rootMini.edgeMargin))

		if (x !== rootMini.x)
			rootMini.x = x

		if (y !== rootMini.y)
			rootMini.y = y
	}

	onVisibleChanged:
		if (rootMini.visible)
			rootMini.place()

	Rectangle
	{
		id: card

		anchors.fill: parent

		radius: 14
		color: rootMini.themeColor
		border.color: Qt.rgba(1, 1, 1, 0.3)
		border.width: 1

		Behavior on color
		{
			ColorAnimation { duration: 500; easing.type: Easing.InOutQuad }
		}

		FontLoader
		{
			id: timerFont
			source: "assets/fonts/JetBrainsMono.ttf"
		}

		// A dot for the kind of session, dimmed while it is not counting down.
		Rectangle
		{
			id: stateDot

			anchors.left: parent.left
			anchors.leftMargin: 16
			anchors.verticalCenter: parent.verticalCenter

			width: 8
			height: 8
			radius: 4

			color: "white"
			opacity: rootMini.timer.state === PomodoroTimer.Running ? 0.95 : 0.35
		}

		// Measures the digits for the window's size; the clock below draws them, with
		// the same animation as the main window's.
		Text
		{
			id: timeLabel

			property bool ownFont: true

			visible: false
			text: rootMini.timer.displayTime
			font.family: AppSettings.appFont.length > 0 ? AppSettings.appFont : timerFont.name
			font.pixelSize: 30
			font.bold: true
		}

		AnimatedClock
		{
			anchors.centerIn: parent
			anchors.horizontalCenterOffset: 8

			text: rootMini.timer.displayTime
			font: timeLabel.font
			style: AppSettings.timerStyle
		}

		// The same progress as the main window's bar, along the bottom edge.
		Rectangle
		{
			anchors.left: parent.left
			anchors.bottom: parent.bottom
			anchors.leftMargin: card.radius
			anchors.bottomMargin: 6

			width: (parent.width - 2 * card.radius) * rootMini.timer.progress
			height: 3
			radius: 1.5

			color: "white"
			opacity: 0.7
		}
	}

	// Press and move to drag, press and release in place to restore. The drag is handed
	// to the window manager as soon as the pointer moves, which is what lets it snap and
	// cross monitors like any other window.
	MouseArea
	{
		id: dragArea

		anchors.fill: parent

		property point pressedAt
		property bool dragging: false

		cursorShape: Qt.PointingHandCursor

		onPressed: (mouse) =>
		{
			dragArea.pressedAt = Qt.point(mouse.x, mouse.y)
			dragArea.dragging = false
		}

		onPositionChanged: (mouse) =>
		{
			if (!dragArea.pressed || dragArea.dragging)
				return

			if (Math.abs(mouse.x - dragArea.pressedAt.x) + Math.abs(mouse.y - dragArea.pressedAt.y) > 4)
			{
				dragArea.dragging = true
				rootMini.startSystemMove()
			}
		}

		onReleased:
		{
			if (!dragArea.dragging)
				rootMini.restoreRequested()
		}
	}

	// Appears over the status dot without resizing the window under the pointer.
	HoverHandler { id: miniHover }
	Button
	{
		id: toggleButton
		anchors.left: parent.left
		anchors.leftMargin: 4
		anchors.verticalCenter: parent.verticalCenter
		width: 32
		height: 36
		visible: miniHover.hovered || hovered || pressed
		icon.source: rootMini.timer.state === PomodoroTimer.Running
			? "assets/icons/pauseSolid.svg" : "assets/icons/playSolid.svg"
		icon.color: "white"
		icon.width: 16
		icon.height: 16
		background: Rectangle
		{
			radius: 8
			color: toggleButton.hovered ? Qt.darker(rootMini.themeColor, 1.3) : rootMini.themeColor
		}
		Accessible.name: rootMini.timer.state === PomodoroTimer.Running ? "Pause timer" : "Start or resume timer"

		// No tooltip: the window is only 60 pixels tall, so one had nowhere to go but on
		// top of the button itself, covering it and swallowing the click it was meant to
		// explain. The icon says play or pause on its own.
		onClicked: rootMini.toggleRequested()
	}

	// Remembered once the window settles rather than on every pixel of a drag, which
	// would write the settings file dozens of times a second.
	Timer
	{
		id: savePosition

		interval: 500

		onTriggered:
		{
			rootMini.keepOnScreen()

			AppSettings.miniTimerX = rootMini.x
			AppSettings.miniTimerY = rootMini.y
		}
	}

	// Not under native Wayland, which never tells a window where it is: every position
	// read there is a made-up 0,0, and saving it would undo the corner the user picked.
	readonly property bool knowsItsPosition: Qt.platform.pluginName !== "wayland"

	onXChanged:
		if (rootMini.visible && rootMini.knowsItsPosition)
			savePosition.restart()

	onYChanged:
		if (rootMini.visible && rootMini.knowsItsPosition)
			savePosition.restart()

	// Growing digits ("100:00", a wider font) widen the window to the right, which could
	// push its edge off the screen it was snug against.
	onWidthChanged:
		if (rootMini.visible && rootMini.knowsItsPosition)
			savePosition.restart()
}
