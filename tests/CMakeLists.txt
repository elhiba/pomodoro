# Only the pure-logic classes are built into the test binary, straight from source.
# Linking the tests against the app target is not an option: qt_add_executable produces
# an executable, not a library, and the QML module resources would come along with it.
find_package(Qt6 6.5 REQUIRED COMPONENTS Test Qml Network Gui Sql)

qt_add_executable(tst_pomodorotimer
	tst_pomodorotimer.cpp
	../src/core/PomodoroTimer.cpp
)

target_include_directories(tst_pomodorotimer PRIVATE ../src/core)

target_link_libraries(tst_pomodorotimer PRIVATE
	Qt6::Core
	Qt6::Qml
	Qt6::Test
)

add_test(NAME PomodoroTimer COMMAND tst_pomodorotimer)

# The test never opens a window, but QTest still spins up a QCoreApplication; forcing the
# offscreen platform means it also cannot trip over a runner with no display attached.
set_tests_properties(PomodoroTimer PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

qt_add_executable(tst_tasklist
	tst_tasklist.cpp
	../src/core/TaskList.cpp
)

target_include_directories(tst_tasklist PRIVATE ../src/core)

target_link_libraries(tst_tasklist PRIVATE
	Qt6::Core
	Qt6::Qml
	Qt6::Test
)

add_test(NAME TaskList COMMAND tst_tasklist)
set_tests_properties(TaskList PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

qt_add_executable(tst_musicsources
	tst_musicsources.cpp
	../src/core/YtDlp.cpp
	../src/core/SpotifyClient.cpp
	../src/core/SpotifyEngine.cpp
	../src/core/StationProbe.cpp
)

target_include_directories(tst_musicsources PRIVATE ../src/core)

target_link_libraries(tst_musicsources PRIVATE
	Qt6::Core
	Qt6::Gui
	Qt6::Network
	Qt6::Qml
	Qt6::Test
)

add_test(NAME MusicSources COMMAND tst_musicsources)
set_tests_properties(MusicSources PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

qt_add_executable(tst_trayicon tst_trayicon.cpp ../src/core/TrayIcon.cpp)
target_include_directories(tst_trayicon PRIVATE ../src/core)
target_link_libraries(tst_trayicon PRIVATE Qt6::Widgets Qt6::Quick Qt6::Qml Qt6::Test)
add_test(NAME TrayIcon COMMAND tst_trayicon)
set_tests_properties(TrayIcon PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Exercise Cocoa and its native tray menu in CI, not only the offscreen backend.
if(APPLE)
	add_test(NAME TrayIconCocoa COMMAND tst_trayicon)
	set_tests_properties(TrayIconCocoa PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=cocoa;QT_QUICK_BACKEND=software")
endif()

# The Focus Radio's selector, and the listening simulation built on it. radiosim on its
# own prints the full report; with --check it is a pass/fail test on the thresholds.
qt_add_executable(tst_radio
	tst_radio.cpp
	../src/core/RadioSelector.cpp
	../src/core/RadioLibrary.cpp
	../src/core/RadioSources.cpp
	../src/core/RadioAnalyzer.cpp
	../src/core/RadioDownloads.cpp
)

target_include_directories(tst_radio PRIVATE ../src/core)

target_link_libraries(tst_radio PRIVATE
	Qt6::Core
	Qt6::Network
	Qt6::Sql
	Qt6::Test
)

add_test(NAME Radio COMMAND tst_radio)
set_tests_properties(Radio PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

qt_add_executable(radiosim
	radiosim.cpp
	../src/core/RadioSelector.cpp
)

target_include_directories(radiosim PRIVATE ../src/core)
target_link_libraries(radiosim PRIVATE Qt6::Core)

add_test(NAME RadioSimulation COMMAND radiosim --check)
