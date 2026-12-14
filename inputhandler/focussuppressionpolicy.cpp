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

static AutomaticDestination applicationFocus(const QString &applicationId, const QList<WindowFocus> &windows, bool showingDesktop)
{
    using enum AutomaticDestination;
    const auto activeWindows = std::ranges::count(windows, true, &WindowFocus::active);
    if (activeWindows != 1 && !(activeWindows == 0 && showingDesktop)) {
        return Unresolved;
    }

    bool hasWindow = false;
    bool incomplete = false;
    for (const auto &window : windows) {
        hasWindow |= window.applicationId == applicationId;
        if (!window.active && !window.activeTransient) {
            continue;
        }
        if (!window.startTime || window.applicationId.isEmpty()) {
            incomplete = true;
            continue;
        }
        if (window.applicationId == applicationId) {
            if (processStartTime(window.pid) == window.startTime) {
                // A verified foreground match is decisive even if another
                // member of the transient chain could not be identified.
                return Application;
            }
            incomplete = true;
        }
    }
    return hasWindow && !incomplete ? System : Unresolved;
}

// A selected application may provide a controller to one of its children,
// such as a game. Keep suppression if a focused child's ancestry reaches
// the reader or cannot be resolved reliably.
static AutomaticDestination descendantFocus(const WindowFocus &window, qint64 readerPid, quint64 readerStartTime)
{
    using enum AutomaticDestination;
    auto identity = processIdentity(window.pid);
    if (!identity.startTime || identity.startTime != window.startTime) {
        return Unresolved;
    }

    while (identity.parentPid > 1 && identity.startTime >= readerStartTime) {
        const auto parent = processIdentity(identity.parentPid);
        if (!parent.startTime || parent.startTime > identity.startTime) {
            return Unresolved;
        }
        if (identity.parentPid == readerPid) {
            return parent.startTime == readerStartTime ? Application : Unresolved;
        }
        identity = parent;
    }
    return System;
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

AutomaticDestination automaticDestination(const ControllerReaders &readers,
                                          const QSet<QString> &rules,
                                          const ReaderApplications &applications,
                                          const QList<WindowFocus> &windows,
                                          bool showingDesktop)
{
    using enum AutomaticDestination;
    if (rules.isEmpty()) {
        return readers.isEmpty() ? System : Application;
    }

    // Suppression is global. A confirmed application takes precedence over uncertainty.
    auto destination = System;
    for (auto it = readers.cbegin(); it != readers.cend(); ++it) {
        const auto pid = it.key();
        const auto startTime = it.value();
        const auto application = applications.value(pid);
        if (!startTime || processStartTime(pid) != startTime || application.startTime != startTime || application.id.isEmpty()) {
            destination = Unresolved;
            continue;
        }
        if (!rules.contains(application.id)) {
            return Application;
        }

        const auto focus = applicationFocus(application.id, windows, showingDesktop);
        if (focus == Application) {
            return Application;
        }
        if (focus == Unresolved) {
            destination = Unresolved;
            continue;
        }
        for (const auto &window : windows) {
            if (window.active || window.activeTransient) {
                const auto descendant = descendantFocus(window, pid, startTime);
                if (descendant == Application) {
                    return Application;
                }
                if (descendant == Unresolved) {
                    destination = Unresolved;
                }
            }
        }
    }
    return destination;
}

SuppressionPolicy::Decision SuppressionPolicy::update(AutomaticDestination destination, SuppressionControls controls)
{
    using enum AutomaticDestination;
    if (controls.manual || !controls.automatic) {
        resetHistory();
        return {controls.manual && !controls.home, false};
    }

    // Home temporarily owns input. Uncertain focus keeps translation suppressed.
    // Neither changes the last confirmed automatic destination.
    if (controls.home || destination == Unresolved) {
        return {!controls.home, false};
    }

    const bool announce = m_lastConfirmed && *m_lastConfirmed != destination;
    m_lastConfirmed = destination;
    return {destination == Application, announce};
}

void SuppressionPolicy::resetHistory()
{
    m_lastConfirmed.reset();
}
