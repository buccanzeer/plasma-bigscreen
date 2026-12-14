// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#pragma once

#include <QStringList>

struct ProcessIdentity {
    qint64 parentPid = 0;
    quint64 startTime = 0;
};

ProcessIdentity processIdentity(qint64 pid);
quint64 processStartTime(qint64 pid);

bool processMatchesArguments(qint64 pid, quint64 startTime, const QStringList &arguments, const QString &workingDirectory);

enum class ProcessAncestry {
    Unrelated,
    Descendant,
    Unknown,
};

ProcessAncestry processAncestry(qint64 pid, quint64 startTime, qint64 ancestorPid, quint64 ancestorStartTime);

QString processExecutable(qint64 pid);
QString processControlGroup(qint64 pid);
bool holdsApplicationPipe(qint64 pid, const QString &desktopId);
