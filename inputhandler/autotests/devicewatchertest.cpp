// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "../devicewatcher.h"
#include "../processidentity.h"
#include "../windowfocustracker.h"
#include "window-management-server.h"

#include <KService>
#include <KSycoca>

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <array>
#include <memory>
#include <pty.h>
#include <unistd.h>
#include <wayland-server-core.h>

using namespace Qt::StringLiterals;

class PseudoTerminal
{
public:
    ~PseudoTerminal()
    {
        if (m_master >= 0) {
            close(m_master);
        }
    }

    QString open()
    {
        int slave;
        if (openpty(&m_master, &slave, nullptr, nullptr, nullptr) != 0) {
            return {};
        }
        const auto path = QString::fromLocal8Bit(ttyname(slave));
        close(slave);
        return path;
    }

private:
    int m_master = -1;
};

class FocusServer
{
public:
    struct Window {
        const char *appId;
        uint32_t pid;
        wl_resource *resource = nullptr;
    };

    explicit FocusServer(std::array<Window, 3> windows)
        : m_windows{windows[0], windows[1], windows[2], {"org.example.Pending", uint32_t(QCoreApplication::applicationPid())}}
    {
    }

    bool start()
    {
        if (!m_display || wl_display_add_socket(m_display.get(), "test-wayland") < 0) {
            return false;
        }
        auto *loop = wl_display_get_event_loop(m_display.get());
        m_notifier.setSocket(wl_event_loop_get_fd(loop));
        m_notifier.setEnabled(true);
        QObject::connect(&m_notifier, &QSocketNotifier::activated, &m_notifier, [this, loop] {
            wl_event_loop_dispatch(loop, 0);
            wl_display_flush_clients(m_display.get());
        });
        return restore();
    }

    ~FocusServer()
    {
        if (m_display) {
            wl_display_destroy_clients(m_display.get());
        }
    }

    void focus(int index)
    {
        m_active = index;
        for (size_t i = 0; i < m_windows.size(); ++i) {
            if (auto *resource = m_windows[i].resource) {
                org_kde_plasma_window_send_state_changed(resource, state(i));
            }
        }
        wl_display_flush_clients(m_display.get());
    }

    void setAppId(size_t index, const char *id)
    {
        auto &window = m_windows.at(index);
        window.appId = id;
        org_kde_plasma_window_send_app_id_changed(window.resource, id);
        wl_display_flush_clients(m_display.get());
    }

    void announceReaderSibling()
    {
        m_windows.back().pid = m_windows.front().pid;
        m_windows.back().appId = "";
        m_pendingInitialized = true;
        announcePendingWindow();
    }

    void identifyReaderSibling()
    {
        setAppId(m_windows.size() - 1, m_windows.front().appId);
    }

    void announcePendingWindow()
    {
        m_pendingAnnounced = true;
        org_kde_plasma_window_management_send_window(m_management, m_windows.size() - 1);
        wl_display_flush_clients(m_display.get());
    }

    bool pendingWindowRequested() const
    {
        return m_windows.back().resource;
    }

    void completePendingWindow()
    {
        m_pendingInitialized = true;
        org_kde_plasma_window_send_initial_state(m_windows.back().resource);
        wl_display_flush_clients(m_display.get());
    }

    void remove()
    {
        wl_global_destroy(m_global);
        m_global = nullptr;
        wl_display_flush_clients(m_display.get());
    }

    bool restore()
    {
        // Version 8 supplies PIDs and uses numeric window IDs.
        m_global = wl_global_create(m_display.get(), &org_kde_plasma_window_management_interface, 8, this, bind);
        wl_display_flush_clients(m_display.get());
        return m_global;
    }

private:
    uint32_t state(size_t index) const
    {
        return int(index) == m_active ? ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE : 0;
    }

    static void bind(wl_client *client, void *data, uint32_t version, uint32_t id)
    {
        static const auto management = [] {
            struct org_kde_plasma_window_management_interface implementation = {};
            implementation.get_window = getWindow;
            return implementation;
        }();
        auto *server = static_cast<FocusServer *>(data);
        auto *resource = wl_resource_create(client, &org_kde_plasma_window_management_interface, version, id);
        wl_resource_set_implementation(resource, &management, server, nullptr);
        server->m_management = resource;
        const auto count = server->m_windows.size() - (server->m_pendingAnnounced ? 0 : 1);
        for (size_t i = 0; i < count; ++i) {
            org_kde_plasma_window_management_send_window(resource, i);
        }
    }

    static void getWindow(wl_client *client, wl_resource *management, uint32_t id, uint32_t index)
    {
        static const auto window = [] {
            struct org_kde_plasma_window_interface implementation = {};
            implementation.destroy = [](wl_client *, wl_resource *resource) {
                wl_resource_destroy(resource);
            };
            return implementation;
        }();
        auto *server = static_cast<FocusServer *>(wl_resource_get_user_data(management));
        auto &entry = server->m_windows.at(index);
        auto *resource = wl_resource_create(client, &org_kde_plasma_window_interface, wl_resource_get_version(management), id);
        entry.resource = resource;
        wl_resource_set_implementation(resource, &window, &entry, [](wl_resource *destroyed) {
            auto *entry = static_cast<Window *>(wl_resource_get_user_data(destroyed));
            if (entry->resource == destroyed) {
                entry->resource = nullptr;
            }
        });
        org_kde_plasma_window_send_app_id_changed(resource, entry.appId);
        org_kde_plasma_window_send_pid_changed(resource, entry.pid);
        org_kde_plasma_window_send_state_changed(resource, server->state(index));
        if (&entry != &server->m_windows.back() || server->m_pendingInitialized) {
            org_kde_plasma_window_send_initial_state(resource);
        }
    }

    std::array<Window, 4> m_windows;
    wl_resource *m_management = nullptr;
    bool m_pendingAnnounced = false;
    bool m_pendingInitialized = false;
    std::unique_ptr<wl_display, decltype(&wl_display_destroy)> m_display{wl_display_create(), wl_display_destroy};
    wl_global *m_global = nullptr;
    QSocketNotifier m_notifier{QSocketNotifier::Read};
    int m_active = 2;
};

class DeviceWatcherTest : public QObject
{
    Q_OBJECT

    void startReader(QProcess &process, const QString &path)
    {
        process.start(u"sh"_s, {u"-c"_s, uR"(exec 3<"$1" || exit; echo ready
            while read -r action; do
                case "$action" in
                    close) exec 3<&- ;;
                    open) exec 3<"$1" || exit ;;
                esac
                echo "$action"
            done)"_s, u"reader"_s, path});
        QVERIFY(process.waitForReadyRead());
        QCOMPARE(process.readLine(), QByteArray("ready\n"));
    }

    void writeEntry(const QString &path, const QByteArray &type = "Application")
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("[Desktop Entry]\nType=" + type + "\nName=Reader\nExec=sh\n") > 0);
    }

    void rebuildDatabase()
    {
        QCOMPARE(QProcess::execute(u"kbuildsycoca6"_s, {u"--noincremental"_s}), 0);
    }

    QTemporaryDir sandbox;

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(sandbox.isValid());
        const auto home = sandbox.path().toLocal8Bit();
        qputenv("XDG_RUNTIME_DIR", home);
        qputenv("XDG_DATA_HOME", home);
        qputenv("XDG_CONFIG_HOME", home);
        qputenv("XDG_CACHE_HOME", home);
        qputenv("XDG_DATA_DIRS", home);
        qputenv("XDG_CONFIG_DIRS", home);
        qputenv("WAYLAND_DISPLAY", "test-wayland");
        qunsetenv("DISPLAY");
        qunsetenv("WAYLAND_SOCKET");

        QVERIFY(QDir(sandbox.path()).mkdir(u"applications"_s));
    }

    void sharedLauncher_data()
    {
        QTest::addColumn<bool>("alphaInstalled");
        QTest::newRow("both-installed") << true;
        QTest::newRow("only-beta-installed") << false;
    }

    void sharedLauncher()
    {
        QFETCH(bool, alphaInstalled);
        const auto executable = QCoreApplication::applicationFilePath();
        const auto writeLauncher = [&](const QString &id, const QByteArray &mode) {
            QFile entry(sandbox.filePath(u"applications/"_s + id + u".desktop"_s));
            QVERIFY(entry.open(QIODevice::WriteOnly));
            QVERIFY(entry.write("[Desktop Entry]\nType=Application\nName=Launcher\nExec=\"" + executable.toUtf8() + "\" " + mode + "\n") > 0);
        };
        if (alphaInstalled) {
            writeLauncher(u"org.example.Alpha"_s, "--alpha");
        } else {
            QFile alphaEntry(sandbox.filePath(u"applications/org.example.Alpha.desktop"_s));
            QVERIFY(!alphaEntry.exists() || alphaEntry.remove());
        }
        const auto beta = u"org.example.Beta"_s;
        writeLauncher(beta, "--beta");
        const auto second = u"org.example.Second"_s;
        writeEntry(sandbox.filePath(u"applications/org.example.Second.desktop"_s));
        rebuildDatabase();

        PseudoTerminal firstTerminal;
        PseudoTerminal secondTerminal;
        const auto firstPath = firstTerminal.open();
        const auto secondPath = secondTerminal.open();
        QVERIFY(!firstPath.isEmpty() && !secondPath.isEmpty());
        QProcess alpha;
        alpha.start(executable, {u"--alpha"_s, firstPath});
        QVERIFY(alpha.waitForReadyRead());
        const auto betaPid = alpha.readLine().trimmed().toUInt();
        QVERIFY(betaPid);
        QProcess secondReader;
        startReader(secondReader, secondPath);

        FocusServer server({{
            {"org.example.Beta", betaPid},
            {"org.example.Second", uint32_t(secondReader.processId())},
            {"org.example.Other", uint32_t(QCoreApplication::applicationPid())},
        }});
        QVERIFY(server.start());

        DeviceWatcher watcher;
        SuppressionPolicy policy;
        policy.update(AutomaticDestination::System, {});
        QList<std::pair<bool, bool>> decisions;
        connect(&watcher, &DeviceWatcher::destinationChanged, this, [&](AutomaticDestination destination) {
            const auto result = policy.update(destination, {});
            decisions.emplaceBack(result.suppressed, result.announce);
        });
        watcher.setFocusRules({beta, second});
        QSignalSpy observations(&watcher, &DeviceWatcher::applicationsObserved);
        watcher.addDevicePath(firstPath);
        watcher.addDevicePath(secondPath);
        // A direct observation from the second reader proves the snapshot is complete.
        QTRY_VERIFY(!observations.isEmpty());
        QStringList observed;
        for (const auto &observation : observations) {
            observed.append(observation.first().toStringList());
        }
        const auto destination = watcher.destination();

        const QList<WindowFocus> windows{{betaPid, processStartTime(betaPid), beta, false, false}};
        const auto applications = readerApplications(windows);
        const auto showDesktop = automaticDestination({{alpha.processId(), processStartTime(alpha.processId())}}, {beta}, applications, windows, true);
        const bool attributed = applications.contains(alpha.processId());

        alpha.closeWriteChannel();
        QVERIFY(alpha.waitForFinished());
        secondReader.closeWriteChannel();
        QVERIFY(secondReader.waitForFinished());
        QCOMPARE(destination, AutomaticDestination::Unresolved);
        QCOMPARE(observed, QStringList{second});
        QCOMPARE(decisions, (QList<std::pair<bool, bool>>{{true, false}}));
        QVERIFY(!attributed);
        QCOMPARE(showDesktop, AutomaticDestination::Unresolved);
    }

    void launchTarget_data()
    {
        QTest::addColumn<bool>("alphaInstalled");
        QTest::addColumn<QString>("launch");
        QTest::newRow("both-relative") << true << u"relative"_s;
        QTest::newRow("only-beta-relative") << false << u"relative"_s;
        QTest::newRow("both-absolute") << true << u"absolute"_s;
        QTest::newRow("reader-changed-directory") << true << u"chdir"_s;
        QTest::newRow("same-directory-different-argument") << false << u"different-argument"_s;
        QTest::newRow("same-directory-matching-argument") << false << u"matching-argument"_s;
        QTest::newRow("contradictory-working-directory") << false << u"different-directory"_s;
    }

    void launchTarget()
    {
        using enum AutomaticDestination;
        QFETCH(bool, alphaInstalled);
        QFETCH(QString, launch);
        const bool verified = launch == u"matching-argument";
        const bool contradictsPath = launch == u"different-directory";
        const bool sameDirectory = verified || contradictsPath || launch == u"different-argument";
        const bool absoluteTarget = sameDirectory || launch == u"absolute";
        QTemporaryDir layout(sandbox.filePath(u"relative-launch.XXXXXX"_s));
        QVERIFY(layout.isValid());
        const auto alphaDir = layout.filePath(u"alpha"_s);
        const auto betaDir = sameDirectory ? alphaDir : layout.filePath(u"beta"_s);
        QVERIFY(QDir().mkpath(alphaDir));
        QVERIFY(QDir().mkpath(betaDir));
        const auto shell = QStandardPaths::findExecutable(u"sh"_s);
        QVERIFY(!shell.isEmpty());
        const auto alphaScript = sameDirectory ? u"read.sh"_s : u"app.sh"_s;
        const auto betaScript = sameDirectory ? u"idle.sh"_s : u"app.sh"_s;
        const auto alphaTarget = absoluteTarget ? alphaDir + u'/' + alphaScript : alphaScript;
        const auto betaTarget = absoluteTarget ? betaDir + u'/' + betaScript : betaScript;
        const auto writeFile = [](const QString &path, const QByteArray &contents) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
        };
        const auto writeLauncher = [&](const QString &id, const QString &directory, const QString &target) {
            return writeFile(sandbox.filePath(u"applications/"_s + id + u".desktop"_s),
                             "[Desktop Entry]\nType=Application\nName=Relative launch fixture\nExec=\"" + shell.toUtf8() + "\" \""
                                 + target.toUtf8() + "\"\nPath=" + directory.toUtf8() + '\n');
        };
        const auto alphaEntry = sandbox.filePath(u"applications/org.example.RelativeAlpha.desktop"_s);
        const auto beta = u"org.example.RelativeBeta"_s;
        if (alphaInstalled) {
            QVERIFY(writeLauncher(u"org.example.RelativeAlpha"_s, alphaDir, alphaTarget));
        } else {
            QVERIFY(!QFile::exists(alphaEntry) || QFile::remove(alphaEntry));
        }
        const auto declaredBetaDirectory = contradictsPath ? layout.path() : betaDir;
        QVERIFY(writeLauncher(beta, declaredBetaDirectory, (verified || contradictsPath) ? alphaTarget : betaTarget));
        QVERIFY(writeFile(betaDir + u'/' + betaScript, "echo ready; read -r stop <&4\n"));
        QVERIFY(writeFile(alphaDir + u'/' + alphaScript, R"(exec 3<"$TEST_CONTROLLER" 4<&0 || exit 1
            if [ "$TEST_CHANGE_DIR" = 1 ]; then
                cd "$TEST_BETA_DIR" || exit 1
            fi
            (
                cd "$TEST_BETA_DIR" || exit 1
                exec "$TEST_SHELL" "$TEST_BETA_TARGET" 3<&-
            ) &
            echo "$!"
            wait
        )"));
        const auto second = u"org.example.Second"_s;
        writeEntry(sandbox.filePath(u"applications/org.example.Second.desktop"_s));
        rebuildDatabase();
        QTRY_VERIFY(KService::serviceByDesktopName(beta) && KService::serviceByDesktopName(beta)->workingDirectory() == declaredBetaDirectory);

        PseudoTerminal terminal;
        PseudoTerminal secondTerminal;
        const auto path = terminal.open();
        const auto secondPath = secondTerminal.open();
        QVERIFY(!path.isEmpty() && !secondPath.isEmpty());
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(u"TEST_CONTROLLER"_s, path);
        environment.insert(u"TEST_BETA_DIR"_s, betaDir);
        environment.insert(u"TEST_BETA_TARGET"_s, betaTarget);
        environment.insert(u"TEST_SHELL"_s, shell);
        environment.insert(u"TEST_CHANGE_DIR"_s, launch == u"chdir" ? u"1"_s : u"0"_s);
        QProcess alpha;
        alpha.setProcessEnvironment(environment);
        alpha.setWorkingDirectory(alphaDir);
        alpha.start(shell, {alphaTarget});
        QByteArray launchOutput;
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            launchOutput += alpha.readAllStandardOutput();
            return launchOutput.count('\n') >= 2;
        }()), 5000);
        auto lines = launchOutput.trimmed().split('\n');
        QVERIFY(lines.removeOne("ready"));
        const auto betaPid = lines.value(0).toUInt();
        QVERIFY(betaPid);
        QProcess secondReader;
        startReader(secondReader, secondPath);
        FocusServer server({{
            {"org.example.RelativeBeta", betaPid},
            {"org.example.Second", uint32_t(secondReader.processId())},
            {"org.example.Other", uint32_t(QCoreApplication::applicationPid())},
        }});
        QVERIFY(server.start());

        DeviceWatcher watcher;
        SuppressionPolicy policy;
        policy.update(System, {});
        QList<std::pair<bool, bool>> decisions;
        connect(&watcher, &DeviceWatcher::destinationChanged, this, [&](AutomaticDestination destination) {
            const auto result = policy.update(destination, {});
            decisions.emplaceBack(result.suppressed, result.announce);
        });
        watcher.setFocusRules({beta, second});
        QSignalSpy observations(&watcher, &DeviceWatcher::applicationsObserved);
        watcher.addDevicePath(path);
        watcher.addDevicePath(secondPath);
        QTRY_COMPARE(observations.size(), 1);
        auto observed = observations.first().first().toStringList();
        observed.sort();
        const auto destination = watcher.destination();

        const QList<WindowFocus> windows{{betaPid, processStartTime(betaPid), beta, false, false}};
        const auto applications = readerApplications(windows);
        const auto alphaPid = alpha.processId();
        const auto showDesktop = automaticDestination({{alphaPid, processStartTime(alphaPid)}}, {beta}, applications, windows, true);

        alpha.closeWriteChannel();
        QVERIFY(alpha.waitForFinished());
        secondReader.closeWriteChannel();
        QVERIFY(secondReader.waitForFinished());
        QCOMPARE(destination, verified ? System : Unresolved);
        QCOMPARE(observed, verified ? (QStringList{beta, second}) : QStringList{second});
        QList<std::pair<bool, bool>> expectedDecisions{{true, false}};
        if (verified) {
            expectedDecisions.append({false, false});
        }
        QCOMPARE(decisions, expectedDecisions);
        QCOMPARE(applications.value(alphaPid).id, verified ? beta : QString{});
        QCOMPARE(showDesktop, verified ? System : Unresolved);
    }

    void wrapperIdentity_data()
    {
        QTest::addColumn<bool>("launchedByWrapper");
        QTest::newRow("wrapper-target") << true;
        QTest::newRow("same-name-collision") << false;
    }

    void wrapperIdentity()
    {
        QFETCH(bool, launchedByWrapper);
        QTemporaryDir layout(sandbox.filePath(u"wrapper-test.XXXXXX"_s));
        QVERIFY(layout.isValid());
        const QDir directory(layout.path());
        QVERIFY(directory.mkdir(u"launcher"_s));
        QVERIFY(directory.mkdir(u"genuine"_s));
        QVERIFY(directory.mkdir(u"unrelated"_s));

        const auto executable = QCoreApplication::applicationFilePath();
        const auto target = layout.filePath(u"genuine/runner"_s);
        const auto collision = layout.filePath(u"unrelated/runner"_s);
        QVERIFY(QFile::copy(executable, target));
        QVERIFY(QFile::copy(executable, collision));

        const auto wrapper = layout.filePath(u"launcher/runner"_s);
        QFile script(wrapper);
        QVERIFY(script.open(QIODevice::WriteOnly));
        QVERIFY(script.write("#!/bin/sh\nexec \"$(dirname \"$0\")/../genuine/runner\" \"$@\"\n") > 0);
        QVERIFY(script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        script.close();

        const auto id = u"org.example.Wrapped"_s;
        QFile entry(sandbox.filePath(u"applications/"_s + id + u".desktop"_s));
        QVERIFY(entry.open(QIODevice::WriteOnly));
        QVERIFY(entry.write("[Desktop Entry]\nType=Application\nName=Wrapped reader\nExec=\"" + wrapper.toUtf8() + "\" %U\n") > 0);
        entry.close();
        rebuildDatabase();
        QTRY_VERIFY(KService::serviceByDesktopName(id));

        PseudoTerminal terminal;
        const auto path = terminal.open();
        QVERIFY(!path.isEmpty());
        QProcess reader;
        reader.start(launchedByWrapper ? wrapper : collision, {u"--alpha"_s, path});
        QVERIFY(reader.waitForReadyRead());
        const auto helper = reader.readLine().trimmed().toUInt();
        QVERIFY(helper);

        const auto pid = reader.processId();
        const auto startTime = processStartTime(pid);
        const auto helperStartTime = processStartTime(helper);
        QVERIFY(helperStartTime);
        const QList<WindowFocus> windows{{helper, helperStartTime, id, false, false}};
        const auto applications = readerApplications(windows);
        const auto destination = automaticDestination({{pid, startTime}}, {id}, applications, windows, true);

        reader.closeWriteChannel();
        QVERIFY(reader.waitForFinished());
        QCOMPARE(applications.value(helper).id, id);
        QVERIFY(!applications.contains(pid));
        QCOMPARE(destination, AutomaticDestination::Unresolved);
        SuppressionPolicy policy;
        const auto decision = policy.update(destination, {});
        QVERIFY(decision.suppressed);
        QVERIFY(!decision.announce);
    }

    void historyAcrossIncompleteSnapshot_data()
    {
        QTest::addColumn<bool>("useRule");
        QTest::addColumn<bool>("reopen");
        QTest::addColumn<QString>("gap");
        for (const auto &gap : {u"pending"_s, u"missing-id"_s, u"sibling-id"_s}) {
            for (const bool useRule : {true, false}) {
                for (const bool reopen : {false, true}) {
                    const QByteArray name = gap.toLatin1() + (useRule ? "-rule" : "-no-rule") + (reopen ? "-reopen" : "-continuous");
                    QTest::newRow(name.constData()) << useRule << reopen << gap;
                }
            }
        }
    }

    void historyAcrossIncompleteSnapshot()
    {
        using enum AutomaticDestination;
        QFETCH(bool, useRule);
        QFETCH(bool, reopen);
        QFETCH(QString, gap);
        const auto first = u"org.example.Reader"_s;
        const auto second = u"org.example.Second"_s;
        writeEntry(sandbox.filePath(u"applications/org.example.Reader.desktop"_s));
        writeEntry(sandbox.filePath(u"applications/org.example.Second.desktop"_s));
        rebuildDatabase();

        PseudoTerminal firstTerminal;
        PseudoTerminal secondTerminal;
        const auto firstPath = firstTerminal.open();
        const auto secondPath = secondTerminal.open();
        QVERIFY(!firstPath.isEmpty() && !secondPath.isEmpty());
        QProcess firstReader;
        QProcess secondReader;
        startReader(firstReader, firstPath);
        startReader(secondReader, secondPath);
        FocusServer server({{
            {"org.example.Reader", uint32_t(firstReader.processId())},
            {"org.example.Second", uint32_t(secondReader.processId())},
            {"org.example.Other", uint32_t(QCoreApplication::applicationPid())},
        }});
        QVERIFY(server.start());

        DeviceWatcher watcher;
        if (useRule) {
            watcher.setFocusRules({first, second});
        }
        QSignalSpy observations(&watcher, &DeviceWatcher::applicationsObserved);
        watcher.addDevicePath(firstPath);
        QTRY_COMPARE(observations.size(), 1);
        QCOMPARE(observations.takeFirst().first().toStringList(), QStringList{first});
        QCOMPARE(watcher.destination(), useRule ? System : Application);

        auto *tracker = watcher.findChild<WindowFocusTracker *>();
        QVERIFY(tracker);
        QSignalSpy windowChanges(tracker, &WindowFocusTracker::changed);
        SuppressionPolicy policy;
        policy.update(watcher.destination(), {});
        QList<SuppressionPolicy::Decision> decisions;
        connect(&watcher, &DeviceWatcher::destinationChanged, this, [&](AutomaticDestination destination) {
            decisions.append(policy.update(destination, {}));
        });
        if (gap == u"pending") {
            server.announcePendingWindow();
            QTRY_VERIFY(server.pendingWindowRequested());
            QTRY_VERIFY(!tracker->snapshot().has_value());
        } else if (gap == u"missing-id") {
            server.setAppId(0, "");
            QTRY_VERIFY(!windowChanges.isEmpty());
            QVERIFY(tracker->snapshot().has_value());
        } else {
            server.announceReaderSibling();
            QTRY_VERIFY(server.pendingWindowRequested());
            QTRY_VERIFY(tracker->snapshot().value_or(QList<WindowFocus>{}).size() == 4);
        }
        QCOMPARE(watcher.destination(), useRule ? Unresolved : Application);
        QVERIFY(observations.isEmpty());
        watcher.addDevicePath(secondPath);
        if (gap == u"pending") {
            QVERIFY(observations.isEmpty());
        } else {
            QCOMPARE(observations.size(), 1);
            QCOMPARE(observations.takeFirst().first().toStringList(), QStringList{second});
        }
        if (reopen) {
            firstReader.write("close\n");
            QVERIFY(firstReader.waitForReadyRead());
            QCOMPARE(firstReader.readLine(), QByteArray("close\n"));
            // The second reader stays open, so the destination need not change.
            watcher.recheck();
            firstReader.write("open\n");
            QVERIFY(firstReader.waitForReadyRead());
            QCOMPARE(firstReader.readLine(), QByteArray("open\n"));
            watcher.recheck();
        }
        windowChanges.clear();
        if (gap == u"pending") {
            server.completePendingWindow();
        } else if (gap == u"missing-id") {
            server.setAppId(0, "org.example.Reader");
        } else {
            server.identifyReaderSibling();
        }
        // The tracker emits after dispatch and the watcher is connected first.
        QTRY_VERIFY(!windowChanges.isEmpty());
        QCOMPARE(watcher.destination(), useRule ? System : Application);
        const int expectedDecisions = useRule ? (reopen && gap != u"pending" ? 4 : 2) : 0;
        QCOMPARE(decisions.size(), expectedDecisions);
        for (qsizetype i = 0; i < decisions.size(); ++i) {
            QCOMPARE(decisions[i].suppressed, i % 2 == 0);
            QVERIFY(!decisions[i].announce);
        }

        QStringList expected;
        if (reopen) {
            expected.append(first);
        }
        if (gap == u"pending") {
            expected.append(second);
        }
        QCOMPARE(observations.size(), expected.isEmpty() ? 0 : 1);
        if (!expected.isEmpty()) {
            auto observed = observations.takeFirst().first().toStringList();
            observed.sort();
            QCOMPARE(observed, expected);
        }

        watcher.removeDevicePath(firstPath);
        watcher.removeDevicePath(secondPath);
        QCOMPARE(watcher.destination(), System);
        watcher.addDevicePath(firstPath);
        QTRY_COMPARE(observations.size(), 1);
        QCOMPARE(observations.takeFirst().first().toStringList(), QStringList{first});
        QCOMPARE(watcher.destination(), useRule ? System : Application);

        firstReader.closeWriteChannel();
        QVERIFY(firstReader.waitForFinished());
        secondReader.closeWriteChannel();
        QVERIFY(secondReader.waitForFinished());
    }

    void routingAndDatabaseChanges()
    {
        using enum AutomaticDestination;
        const auto readerEntry = sandbox.filePath(u"applications/org.example.Reader.desktop"_s);
        writeEntry(readerEntry);
        writeEntry(sandbox.filePath(u"applications/org.example.Second.desktop"_s));
        rebuildDatabase();
        PseudoTerminal firstTerminal;
        PseudoTerminal secondTerminal;
        const auto firstPath = firstTerminal.open();
        const auto secondPath = secondTerminal.open();
        QVERIFY(!firstPath.isEmpty() && !secondPath.isEmpty());

        QProcess firstReader;
        QProcess secondReader;
        startReader(firstReader, firstPath);
        startReader(secondReader, secondPath);
        FocusServer server({{
            {"org.example.Reader", uint32_t(firstReader.processId())},
            {"org.example.Second", uint32_t(secondReader.processId())},
            {"org.example.Other", uint32_t(QCoreApplication::applicationPid())},
        }});
        QVERIFY(server.start());

        DeviceWatcher watcher;
        SuppressionPolicy policy;
        QList<std::pair<bool, bool>> decisions;
        connect(&watcher, &DeviceWatcher::destinationChanged, this, [&](AutomaticDestination destination) {
            const auto result = policy.update(destination, {});
            decisions.emplaceBack(result.suppressed, result.announce);
        });
        const auto check = [&](AutomaticDestination destination, bool suppressed, bool announce) {
            QTRY_COMPARE(watcher.destination(), destination);
            QVERIFY(!decisions.isEmpty());
            QCOMPARE(decisions.takeLast(), (std::pair{suppressed, announce}));
            QVERIFY(decisions.isEmpty());
        };

        watcher.setFocusRules({u"org.example.Reader"_s});
        QSignalSpy observations(&watcher, &DeviceWatcher::applicationsObserved);
        watcher.addDevicePath(firstPath);
        QTRY_VERIFY(!observations.isEmpty());
        QCOMPARE(watcher.destination(), System);
        // Static window and reader state. Only the application database changes.
        decisions.clear();
        QVERIFY(QFile::remove(readerEntry));
        rebuildDatabase();
        check(Unresolved, true, false);
        QVERIFY(!QTest::currentTestFailed());
        QSignalSpy databaseChanges(KSycoca::self(), qOverload<>(&KSycoca::databaseChanged));
        writeEntry(readerEntry, "Link");
        rebuildDatabase();
        QTRY_VERIFY(!databaseChanges.isEmpty());
        QCOMPARE(watcher.destination(), Unresolved);
        QVERIFY(decisions.isEmpty());
        writeEntry(readerEntry);
        rebuildDatabase();
        check(System, false, false);

        observations.clear();
        // Lose focus, then confirm a takeover at the same effective suppression.
        server.focus(-1);
        check(Unresolved, true, false);
        server.focus(0);
        check(Application, true, true);
        server.focus(2);
        check(System, false, true);
        QVERIFY(observations.isEmpty());

        watcher.addDevicePath(secondPath);
        check(Application, true, true);
        QCOMPARE(observations.size(), 1);
        QCOMPARE(observations.takeFirst().first().toStringList(), QStringList{u"org.example.Second"_s});
        watcher.removeDevicePath(secondPath);
        check(System, false, true);
        QVERIFY(observations.isEmpty());
        server.remove();
        check(Unresolved, true, false);
        QVERIFY(server.restore());
        check(System, false, false);
        QVERIFY(observations.isEmpty());

        server.setAppId(0, "org.example.Second");
        check(Application, true, true);
        QCOMPARE(observations.size(), 1);
        QCOMPARE(observations.takeFirst().first().toStringList(), QStringList{u"org.example.Second"_s});
        server.setAppId(0, "org.example.Reader");
        check(System, false, true);
        QCOMPARE(observations.size(), 1);
        QCOMPARE(observations.takeFirst().first().toStringList(), QStringList{u"org.example.Reader"_s});

        server.focus(0);
        check(Application, true, true);
        firstReader.closeWriteChannel();
        QVERIFY(firstReader.waitForFinished());
        check(System, false, true);
        watcher.removeDevicePath(firstPath);
        secondReader.closeWriteChannel();
        QVERIFY(secondReader.waitForFinished());
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto arguments = app.arguments();
    if (arguments.value(1) == u"--beta") {
        QFile input;
        if (!input.open(stdin, QIODevice::ReadOnly)) {
            return 1;
        }
        input.readAll();
        return 0;
    }
    if (arguments.value(1) == u"--alpha") {
        QFile terminal(arguments.value(2));
        if (!terminal.open(QIODevice::ReadOnly)) {
            return 1;
        }
        QProcess beta;
        beta.setInputChannelMode(QProcess::ForwardedInputChannel);
        beta.start(app.applicationFilePath(), {u"--beta"_s});
        if (!beta.waitForStarted()) {
            return 1;
        }
        fprintf(stdout, "%lld\n", static_cast<long long>(beta.processId()));
        fflush(stdout);
        return beta.waitForFinished(-1) ? beta.exitCode() : 1;
    }
    DeviceWatcherTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "devicewatchertest.moc"
