// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "focussuppressionpolicy.h"

#include <KIO/DesktopExecParser>
#include <KService>

#include <QFile>
#include <QFileInfo>

#include <algorithm>

ProcessIdentity processIdentity(qint64 pid)
{
    if (pid <= 0) {
        return {};
    }

    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!stat.open(QIODevice::ReadOnly)) {
        return {};
    }

    // The comm field is parenthesized and can contain spaces and parentheses.
    const QByteArray contents = stat.readAll();
    const auto endOfComm = contents.lastIndexOf(')');
    if (endOfComm < 0) {
        return {};
    }
    const auto fields = contents.sliced(endOfComm + 1).trimmed().split(' ');
    // Fields 4 (ppid) and 22 (starttime), after pid, comm and state.
    return {fields.value(1).toLongLong(), fields.value(19).toULongLong()};
}

quint64 processStartTime(qint64 pid)
{
    return processIdentity(pid).startTime;
}

static bool isApplicationInBackground(const QString &applicationId, const QList<WindowFocus> &windows, bool showingDesktop)
{
    if (applicationId.isEmpty()) {
        return false;
    }

    // An active window from the same application (possibly a different process)
    // or an ambiguous focus transition must leave ordinary detection in place.
    bool hasWindow = false;
    int activeWindows = 0;
    for (const auto &window : windows) {
        if ((window.active || window.activeTransient) && (!window.startTime || window.applicationId.isEmpty() || window.applicationId == applicationId)) {
            return false;
        }
        hasWindow |= window.applicationId == applicationId;
        activeWindows += window.active;
    }
    // Show Desktop can leave no active application window while KWin still
    // has a definite foreground destination for local navigation.
    return hasWindow && (activeWindows == 1 || (activeWindows == 0 && showingDesktop));
}

// A selected application may provide a controller to one of its children,
// such as a game. Keep suppression if a focused child's ancestry reaches
// the reader or cannot be resolved reliably.
static bool focusMayBelongToReader(const WindowFocus &window, qint64 readerPid, quint64 readerStartTime)
{
    auto identity = processIdentity(window.pid);
    if (!identity.startTime || identity.startTime != window.startTime) {
        return true;
    }

    while (identity.parentPid > 1 && identity.startTime >= readerStartTime) {
        if (identity.parentPid == readerPid) {
            return true;
        }
        const auto parent = processIdentity(identity.parentPid);
        if (!parent.startTime || parent.startTime > identity.startTime) {
            return true;
        }
        identity = parent;
    }
    return false;
}

ReaderApplications readerApplications(const QList<WindowFocus> &windows)
{
    ReaderApplications direct;
    const auto addCandidate = [](ReaderApplications &map, qint64 pid, quint64 startTime, const QString &id) {
        auto it = map.find(pid);
        if (it == map.end()) {
            map.insert(pid, {id, startTime});
        } else if (it->startTime != startTime || it->id != id) {
            // Multiple desktop IDs for the same process are ambiguous.
            it->id.clear();
        }
    };

    for (const auto &window : windows) {
        addCandidate(direct, window.pid, window.startTime, window.applicationId);
    }

    ReaderApplications candidates;
    for (auto it = direct.cbegin(); it != direct.cend(); ++it) {
        const auto &id = it->id;
        if (id.isEmpty() || !it->startTime) {
            continue;
        }
        const auto identity = processIdentity(it.key());
        if (identity.startTime != it->startTime) {
            continue;
        }
        const auto service = KService::serviceByDesktopName(id);
        if (!service || !service->isApplication()) {
            continue;
        }
        addCandidate(candidates, it.key(), identity.startTime, id);

        // A window can belong to a helper while the desktop executable that
        // launched it opens the controller. Match only a verified ancestor
        // whose executable name agrees with the desktop entry.
        const auto program = KIO::DesktopExecParser::executableName(service->exec());
        if (program.isEmpty()) {
            continue;
        }
        auto child = identity;
        while (child.parentPid > 1) {
            const auto parent = processIdentity(child.parentPid);
            if (!parent.startTime || parent.startTime > child.startTime) {
                break;
            }
            const auto executable = QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(child.parentPid));
            if (QFileInfo(executable).fileName() == program) {
                // Never override missing or conflicting identity on the reader's own window.
                const auto ownWindow = direct.constFind(child.parentPid);
                if (ownWindow == direct.cend()) {
                    addCandidate(candidates, child.parentPid, parent.startTime, id);
                } else if (ownWindow->id != id || ownWindow->startTime != parent.startTime) {
                    addCandidate(candidates, child.parentPid, parent.startTime, {});
                }
                break;
            }
            child = parent;
        }
    }

    return candidates;
}

bool shouldSuppressInput(const ControllerReaders &readers,
                         const QSet<QString> &rules,
                         const ReaderApplications &applications,
                         const QList<WindowFocus> &windows,
                         bool showingDesktop)
{
    // Suppression is global. Every reader must independently qualify for an exception.
    for (auto it = readers.cbegin(); it != readers.cend(); ++it) {
        const auto pid = it.key();
        const auto startTime = it.value();
        const auto application = applications.value(pid);
        if (!startTime || processStartTime(pid) != startTime || application.startTime != startTime || !rules.contains(application.id)
            || !isApplicationInBackground(application.id, windows, showingDesktop)) {
            return true;
        }

        if (std::ranges::any_of(windows, [&](const auto &window) {
                return (window.active || window.activeTransient) && focusMayBelongToReader(window, pid, startTime);
            })) {
            return true;
        }
    }
    return false;
}
