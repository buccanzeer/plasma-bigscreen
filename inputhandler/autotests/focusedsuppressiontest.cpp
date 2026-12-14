// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "../focussuppressionpolicy.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;

class FocusedSuppressionTest : public QObject
{
    Q_OBJECT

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
        QFile entry(data.filePath(u"applications/org.example.Launcher.desktop"_s));
        QVERIFY(entry.open(QIODevice::WriteOnly));
        entry.write("[Desktop Entry]\nType=Application\nName=Test launcher\nExec=focusedsuppressiontest %U\n");
        entry.close();

        QProcess helper;
        helper.start(u"cat"_s, QStringList{});
        QVERIFY(helper.waitForStarted());
        const auto pid = QCoreApplication::applicationPid();
        const auto child = helper.processId();
        const auto id = u"org.example.Launcher"_s;
        QList<WindowFocus> windows{{child, processStartTime(child), id, false, false}};
        auto applications = readerApplications(windows);
        QCOMPARE(applications.value(child).id, id);
        QCOMPARE(applications.value(pid).id, id);
        QCOMPARE(applications.value(pid).startTime, processStartTime(pid));

        windows.append({pid, processStartTime(pid), {}, false, false});
        QVERIFY(readerApplications(windows).value(pid).id.isEmpty());
        windows.last() = {child, processStartTime(child), u"org.example.Other"_s, false, false};
        QVERIFY(readerApplications(windows).isEmpty());
        windows.removeLast();
        ++windows.first().startTime;
        QVERIFY(readerApplications(windows).isEmpty());
        helper.closeWriteChannel();
        QVERIFY(helper.waitForFinished());
    }
};

QTEST_GUILESS_MAIN(FocusedSuppressionTest)
#include "focusedsuppressiontest.moc"
