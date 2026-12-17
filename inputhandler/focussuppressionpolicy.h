// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#pragma once

#include <QHash>
#include <QSet>
#include <QString>

#include <functional>
#include <optional>

struct WindowFocus {
    qint64 pid;
    quint64 startTime;
    QString applicationId;
    bool active;
    bool activeTransient;
    bool minimized = false;
};

struct ReaderApplication {
    QString id;
    quint64 startTime = 0;
};

using ReaderApplications = QHash<qint64, ReaderApplication>;
using ControllerReaders = QHash<qint64, quint64>; // PID to /proc start time

using LaunchMatch = std::function<bool(qint64 reader, quint64 startTime, qint64 helper, const QString &id, const QString &desktopFile)>;
ReaderApplications readerApplications(const QList<WindowFocus> &windows, const LaunchMatch &matchesLaunch = {});
enum class AutomaticDestination {
    System,
    Application,
    Unresolved, // Keep SDL translation suppressed until focus and identity are known.
};

AutomaticDestination automaticDestination(const ControllerReaders &readers,
                                          const QSet<QString> &rules,
                                          const ReaderApplications &applications,
                                          const QList<WindowFocus> &windows,
                                          bool showingDesktop);

struct SuppressionControls {
    bool automatic = true;
    bool manual = false;
    bool home = false;
};

class SuppressionPolicy
{
public:
    struct Decision {
        bool suppressed;
        bool announce;
    };

    Decision update(AutomaticDestination destination, SuppressionControls controls);
    void resetHistory();

private:
    std::optional<AutomaticDestination> m_lastConfirmed;
};
