// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "focussuppressionpolicy.h"
#include "processidentity.h"

#include <KIO/DesktopExecParser>
#include <KService>

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>

static AutomaticDestination applicationFocus(const ReaderApplication &application,
                                             qint64 readerPid,
                                             const QList<WindowFocus> &windows)
{
    using enum AutomaticDestination;
    bool hasWindow = false;
    bool missingMetadata = false;
    bool focused = false;
    for (const auto &window : windows) {
        hasWindow |= window.applicationId == application.id;
        if (!window.active && !window.activeTransient) {
            continue;
        }
        if (!window.startTime || processStartTime(window.pid) != window.startTime) {
            return Unresolved;
        }
        focused |= window.applicationId == application.id;
        missingMetadata |= window.applicationId.isEmpty();
    }
    if (focused) {
        return Application;
    }

    bool unknownAncestry = false;
    for (const auto &window : windows) {
        // Only the unique active window can confirm a takeover when its
        // identity or its transient chain has incomplete desktop metadata.
        if (!window.active && (!window.activeTransient || missingMetadata)) {
            continue;
        }
        const auto ancestry = processAncestry(window.pid, window.startTime, readerPid, application.startTime);
        if (ancestry == ProcessAncestry::Descendant) {
            return Application;
        }
        unknownAncestry |= ancestry == ProcessAncestry::Unknown;
    }
    return hasWindow && !missingMetadata && !unknownAncestry ? System : Unresolved;
}

ReaderApplications readerApplications(const QList<WindowFocus> &windows, const LaunchMatch &matchesLaunch)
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

        // Resolve a bare command using the handler's PATH. A basename
        // alone does not tell us which executable actually started the helper.
        const auto program = KIO::DesktopExecParser::executablePath(service->exec());
        const auto path = program.contains(QLatin1Char('/')) ? program : QStandardPaths::findExecutable(program);
        if (!QDir::isAbsolutePath(path)) {
            continue;
        }
        const auto executable = QFileInfo(path).canonicalFilePath();
        if (executable.isEmpty()) {
            continue;
        }
        // An executable can host several applications. Compare the full
        // argument list for a URL-free desktop launch before using its identity.
        auto command = KIO::DesktopExecParser(*service, {}).resultingArguments();
        if (command.isEmpty() || QFileInfo(command.takeFirst()).canonicalFilePath() != executable) {
            continue;
        }
        const auto workingDirectory = service->workingDirectory();
        auto child = identity;
        while (child.parentPid > 1) {
            const auto parent = processIdentity(child.parentPid);
            if (!parent.startTime || parent.startTime > child.startTime) {
                break;
            }
            // A wrapper may have started a different executable. Never use
            // provenance to override mismatched arguments of the same program.
            const auto programPath = processExecutable(child.parentPid);
            bool matches = false;
            if (programPath == executable) {
                matches = processMatchesArguments(child.parentPid, parent.startTime, command, workingDirectory);
            } else if (matchesLaunch && !programPath.isEmpty()) {
                matches = matchesLaunch(child.parentPid, parent.startTime, it.key(), id, service->entryPath());
            }
            if (matches) {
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

    const auto activeWindows = std::ranges::count(windows, true, &WindowFocus::active);
    const bool allMinimized = !windows.isEmpty() && std::ranges::all_of(windows, &WindowFocus::minimized);
    const bool focusKnown = activeWindows == 1 || (activeWindows == 0 && (showingDesktop || allMinimized));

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

        const auto focus = focusKnown ? applicationFocus(application, pid, windows) : Unresolved;
        if (focus == Application) {
            return Application;
        }
        if (focus == Unresolved) {
            destination = Unresolved;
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
