// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "../processidentity.h"
#include "../focussuppressionpolicy.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cstdio>

using namespace Qt::StringLiterals;

class FocusedSuppressionTest : public QObject
{
    Q_OBJECT

    struct Step {
        AutomaticDestination destination;
        SuppressionControls controls;
        bool suppressed;
        bool announce;
    };

private Q_SLOTS:
    void backgroundRules()
    {
        const auto pid = QCoreApplication::applicationPid();
        const auto identity = processIdentity(pid);
        const auto parent = identity.parentPid;
        const auto parentStart = processStartTime(parent);
        QVERIFY(identity.startTime && parentStart);
        const auto id = u"org.example.Player"_s;
        const ControllerReaders readers{{pid, identity.startTime}};
        ReaderApplications applications{{pid, {id, identity.startTime}}};
        QList<WindowFocus> windows{
            {pid, identity.startTime, id, false, false},
            {parent, parentStart, u"org.example.Other"_s, true, false},
        };

        QCOMPARE(automaticDestination({}, {}, {}, {}, false), AutomaticDestination::System);
        QCOMPARE(automaticDestination(readers, {}, applications, windows, false), AutomaticDestination::Application);
        QCOMPARE(automaticDestination(readers, {id}, applications, windows, false), AutomaticDestination::System);
        QCOMPARE(automaticDestination(readers, {id}, {}, {}, true), AutomaticDestination::Unresolved);
        QCOMPARE(automaticDestination(readers, {id}, applications, {}, true), AutomaticDestination::Unresolved);
        QCOMPARE(automaticDestination({{pid, identity.startTime + 1}}, {id}, applications, windows, false), AutomaticDestination::Unresolved);
        QCOMPARE(automaticDestination({{pid, 0}}, {id}, applications, windows, false), AutomaticDestination::Unresolved);

        windows[0].activeTransient = true;
        QCOMPARE(automaticDestination(readers, {id}, applications, windows, false), AutomaticDestination::Application);
        windows[0].activeTransient = false;
        windows[0].active = true;
        QCOMPARE(automaticDestination(readers, {id}, applications, windows, false), AutomaticDestination::Unresolved);
        windows[1].active = false;
        QCOMPARE(automaticDestination(readers, {id}, applications, windows, true), AutomaticDestination::Application);
        windows[0].active = false;
        QCOMPARE(automaticDestination(readers, {id}, applications, windows, false), AutomaticDestination::Unresolved);
        QCOMPARE(automaticDestination(readers, {id}, applications, windows, true), AutomaticDestination::System);

        windows[1].active = true;
        windows[1].applicationId = id;
        QCOMPARE(automaticDestination(readers, {id}, applications, windows, false), AutomaticDestination::Application);
        windows[0].active = true;
        QCOMPARE(automaticDestination(readers, {id}, applications, windows, false), AutomaticDestination::Unresolved);
        windows[0].active = false;
        windows[1].applicationId.clear();
        QCOMPARE(automaticDestination(readers, {id}, applications, windows, false), AutomaticDestination::Unresolved);
    }

    void allWindowsMinimized()
    {
        using enum AutomaticDestination;
        const auto pid = QCoreApplication::applicationPid();
        const auto identity = processIdentity(pid);
        const auto id = u"org.example.Player"_s;
        const ControllerReaders readers{{pid, identity.startTime}};
        const ReaderApplications apps{{pid, {id, identity.startTime}}};
        QVERIFY(identity.startTime);
        QList<WindowFocus> windows{{pid, identity.startTime, id, false, false, true}};

        QCOMPARE(automaticDestination(readers, {id}, apps, windows, false), System);
        windows[0].minimized = false;
        QCOMPARE(automaticDestination(readers, {id}, apps, windows, false), Unresolved);
        windows[0].minimized = true;
        windows.append({identity.parentPid, processStartTime(identity.parentPid), u"org.example.Other"_s, false, false, false});
        QCOMPARE(automaticDestination(readers, {id}, apps, windows, false), Unresolved);
        windows[1].minimized = true;
        QCOMPARE(automaticDestination(readers, {id}, apps, windows, false), System);
        QCOMPARE(automaticDestination(readers, {}, apps, windows, false), Application);
        QCOMPARE(automaticDestination(readers, {id}, {}, windows, false), Unresolved);
        windows[0].active = true;
        QCOMPARE(automaticDestination(readers, {id}, apps, windows, false), Application);
    }

    void transientIdentity()
    {
        using enum AutomaticDestination;
        const auto pid = QCoreApplication::applicationPid();
        const auto identity = processIdentity(pid);
        const auto id = u"org.example.Player"_s;
        const ControllerReaders readers{{pid, identity.startTime}};
        const ReaderApplications applications{{pid, {id, identity.startTime}}};
        const WindowFocus reader{pid, identity.startTime, id, true, false};
        const WindowFocus parent{identity.parentPid, processStartTime(identity.parentPid), {}, false, true};
        QVERIFY(reader.startTime && parent.startTime);

        QCOMPARE(automaticDestination(readers, {id}, applications, {reader, parent}, false), Application);
        QCOMPARE(automaticDestination(readers, {id}, applications, {parent, reader}, false), Application);

        // An unknown transient alone cannot prove that the reader is in the background.
        auto background = reader;
        background.active = false;
        auto other = parent;
        other.active = true;
        other.activeTransient = false;
        other.applicationId = u"org.example.Other"_s;
        QCOMPARE(automaticDestination(readers, {id}, applications, {background, other, parent}, false), Unresolved);
        QCOMPARE(automaticDestination(readers, {id}, applications, {reader, other, parent}, false), Unresolved);
    }

    void takeovers_data()
    {
        using enum AutomaticDestination;
        QTest::addColumn<QList<Step>>("steps");
        const SuppressionControls home{.home = true};
        const SuppressionControls manual{.manual = true};
        const SuppressionControls disabled{.automatic = false};

        QTest::newRow("repeated gaps") << QList<Step>{
            {System, {}, false, false},
            {Application, home, false, false},
            {Unresolved, {}, true, false},
            {System, {}, false, false},
            {Unresolved, {}, true, false},
            {System, {}, false, false},
        };
        QTest::newRow("restore application") << QList<Step>{
            {Application, {}, true, false},
            {System, home, false, false},
            {Unresolved, home, false, false},
            {Unresolved, {}, true, false},
            {Application, {}, true, false},
        };
        QTest::newRow("same value confirmations") << QList<Step>{
            {System, {}, false, false},
            {Unresolved, {}, true, false},
            {Application, {}, true, true},
            {Application, {}, true, false},
            {System, home, false, false},
            {System, {}, false, true},
            {System, {}, false, false},
            {Application, {}, true, true},
            {System, {}, false, true},
        };
        QTest::newRow("manual during Home") << QList<Step>{
            {System, {}, false, false},
            {System, {.manual = true, .home = true}, false, false},
            {System, manual, true, false},
            {Unresolved, {}, true, false},
            {Application, {}, true, false},
            {System, {}, false, true},
        };
        QTest::newRow("automatic disabled during Home") << QList<Step>{
            {Application, {}, true, false},
            {System, {.automatic = false, .home = true}, false, false},
            {System, home, false, false},
            {System, {}, false, false},
            {Application, disabled, false, false},
            {Application, {}, true, false},
        };
    }

    void takeovers()
    {
        QFETCH(QList<Step>, steps);
        SuppressionPolicy policy;
        for (const auto &step : steps) {
            const auto decision = policy.update(step.destination, step.controls);
            QCOMPARE(decision.suppressed, step.suppressed);
            QCOMPARE(decision.announce, step.announce);
        }
    }

    void refreshRules()
    {
        using enum AutomaticDestination;
        SuppressionPolicy policy;
        QVERIFY(!policy.update(System, {}).announce);
        policy.resetHistory();
        QVERIFY(!policy.update(Unresolved, {}).announce);
        QVERIFY(!policy.update(Application, {}).announce);
        QVERIFY(!policy.update(Application, {}).announce);
        QVERIFY(policy.update(System, {}).announce);
    }

    void focusedGameAndMultipleReaders()
    {
        const auto pid = QCoreApplication::applicationPid();
        const auto start = processStartTime(pid);
        const auto id = u"org.example.Launcher"_s;
        QProcess game;
        game.start(u"cat"_s, QStringList{});
        QVERIFY(game.waitForStarted());
        const auto child = game.processId();
        const auto childStart = processStartTime(child);
        QVERIFY(childStart);
        const auto gameId = u"org.example.Game"_s;
        const ReaderApplications applications{{pid, {id, start}}, {child, {gameId, childStart}}};
        const ControllerReaders readers{{pid, start}, {child, childStart}};
        QList<WindowFocus> windows{
            {pid, start, id, false, false},
            {child, childStart, gameId, false, false},
        };

        QCOMPARE(automaticDestination(readers, {id}, applications, windows, true), AutomaticDestination::Application);
        QCOMPARE(automaticDestination(readers, {id, gameId}, applications, windows, true), AutomaticDestination::System);

        // Another reader's missing identity cannot hide a decisive takeover.
        auto partialApplications = applications;
        partialApplications.remove(pid);
        QCOMPARE(automaticDestination(readers, {id}, partialApplications, windows, false), AutomaticDestination::Application);
        QCOMPARE(automaticDestination(readers, {id, gameId}, partialApplications, windows, true), AutomaticDestination::Unresolved);

        // The launcher can own the controller even when the game has no descriptor.
        windows[1].active = true;
        QCOMPARE(automaticDestination({{pid, start}}, {id}, applications, windows, false), AutomaticDestination::Application);
        using enum AutomaticDestination;
        const ControllerReaders launcher{{pid, start}};
        const WindowFocus unnamedParent{processIdentity(pid).parentPid, processStartTime(processIdentity(pid).parentPid), {}, false, true};
        for (auto incomplete : {QList<WindowFocus>{windows[0], {child, childStart, {}, true, false}},
                                QList<WindowFocus>{windows[0], windows[1], unnamedParent}}) {
            for (int order = 0; order < 2; ++order) {
                SuppressionPolicy policy;
                QVERIFY(!policy.update(System, {}).suppressed);
                const auto destination = automaticDestination(launcher, {id}, applications, incomplete, false);
                QCOMPARE(destination, Application);
                const auto takeover = policy.update(destination, {});
                QVERIFY(takeover.suppressed && takeover.announce);
                const auto recovered = policy.update(automaticDestination(launcher, {id}, applications, windows, false), {});
                QVERIFY(recovered.suppressed && !recovered.announce);

                auto invalid = incomplete;
                auto active = std::ranges::find(invalid, true, &WindowFocus::active);
                ++active->startTime;
                QCOMPARE(automaticDestination(launcher, {id}, applications, invalid, false), Unresolved);
                *active = {unnamedParent.pid, unnamedParent.startTime, {}, true, false};
                QCOMPARE(automaticDestination(launcher, {id}, applications, invalid, false), Unresolved);
                invalid.append(windows[1]);
                QCOMPARE(automaticDestination(launcher, {id}, applications, invalid, false), Unresolved);
                std::ranges::reverse(incomplete);
            }
        }
        game.closeWriteChannel();
        QVERIFY(game.waitForFinished());
    }

    void helperWindowIdentity()
    {
        QTemporaryDir data;
        QVERIFY(data.isValid());
        qputenv("XDG_DATA_HOME", data.path().toLocal8Bit());
        qputenv("XDG_CACHE_HOME", data.path().toLocal8Bit());
        QVERIFY(QDir(data.path()).mkdir(u"applications"_s));
        const auto executable = QCoreApplication::applicationFilePath();
        const QByteArray path = QFileInfo(executable).absolutePath().toLocal8Bit() + ':' + qgetenv("PATH");
        qputenv("PATH", path);
        const auto collision = data.filePath(QFileInfo(executable).fileName());
        const auto alias = data.filePath(u"launcher alias"_s);
        QVERIFY(QFile::copy(executable, collision));
        QVERIFY(QFile::link(executable, alias));

        const QList<std::pair<QString, QString>> entries{
            {u"Exact"_s, executable},
            {u"Alias"_s, alias},
            {u"Collision"_s, collision},
            {u"Missing"_s, data.filePath(u"missing/focusedsuppressiontest"_s)},
            {u"Bare"_s, QFileInfo(executable).fileName()},
            {u"UnknownBare"_s, u"unknown-controller-test-launcher"_s},
            {u"Wrapper"_s, u"/bin/sh"_s},
        };
        for (const auto &[id, program] : entries) {
            QFile entry(data.filePath(u"applications/"_s + id + u".desktop"_s));
            QVERIFY(entry.open(QIODevice::WriteOnly));
            entry.write("[Desktop Entry]\nType=Application\nName=Test launcher\nExec=\"" + program.toUtf8() + "\" %U\n");
        }

        QProcess reader;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(u"BIGSCREEN_TEST_IDENTITY_READER"_s, u"1"_s);
        reader.setProcessEnvironment(environment);
        reader.start(executable, QStringList{});
        QTRY_VERIFY(reader.canReadLine());
        const auto helpers = reader.readLine().trimmed().split(' ');
        QCOMPARE(helpers.size(), 2);
        const auto child = helpers[0].toLongLong();
        const auto otherChild = helpers[1].toLongLong();
        QVERIFY(child > 0 && otherChild > 0);
        const auto pid = reader.processId();
        const auto start = processStartTime(pid);
        QVERIFY(start);
        for (const auto &[id, program] : entries) {
            const QList<WindowFocus> windows{{child, processStartTime(child), id, false, false}};
            const auto applications = readerApplications(windows);
            QCOMPARE(applications.value(child).id, id);
            const bool verified = id == u"Exact" || id == u"Alias" || id == u"Bare";
            QCOMPARE(applications.contains(pid), verified);
            const auto destination = automaticDestination({{pid, start}}, {id}, applications, windows, true);
            QCOMPARE(destination, verified ? AutomaticDestination::System : AutomaticDestination::Unresolved);
            SuppressionPolicy policy;
            QCOMPARE(policy.update(destination, {}).suppressed, !verified);
        }

        QList<WindowFocus> windows{{child, processStartTime(child), u"Exact"_s, false, false}};
        windows.append({otherChild, processStartTime(otherChild), u"Alias"_s, false, false});
        QVERIFY(readerApplications(windows).value(pid).id.isEmpty());
        windows.removeLast();

        windows.append({pid, processStartTime(pid), {}, false, false});
        QVERIFY(readerApplications(windows).value(pid).id.isEmpty());
        windows.last() = {child, processStartTime(child), u"org.example.Other"_s, false, false};
        QVERIFY(readerApplications(windows).isEmpty());
        windows.removeLast();
        ++windows.first().startTime;
        QVERIFY(readerApplications(windows).isEmpty());
        reader.closeWriteChannel();
        QVERIFY(reader.waitForFinished());
        QCOMPARE(reader.exitCode(), 0);
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (qEnvironmentVariableIsSet("BIGSCREEN_TEST_IDENTITY_READER")) {
        QProcess first;
        QProcess second;
        first.start(u"cat"_s, QStringList{});
        second.start(u"cat"_s, QStringList{});
        if (!first.waitForStarted() || !second.waitForStarted()) {
            return 1;
        }
        std::fprintf(stdout, "%lld %lld\n", static_cast<long long>(first.processId()), static_cast<long long>(second.processId()));
        std::fflush(stdout);

        QFile input;
        if (!input.open(stdin, QIODevice::ReadOnly)) {
            return 1;
        }
        input.readAll();
        first.closeWriteChannel();
        second.closeWriteChannel();
        return first.waitForFinished() && second.waitForFinished() ? 0 : 1;
    }
    FocusedSuppressionTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "focusedsuppressiontest.moc"
