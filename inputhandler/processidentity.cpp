// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "processidentity.h"

#include <QFile>
#include <QFileInfo>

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

QString processExecutable(qint64 pid, quint64 startTime)
{
    const auto target = QFileInfo(QStringLiteral("/proc/%1/exe").arg(pid)).canonicalFilePath();
    return processStartTime(pid) == startTime ? target : QString{};
}

ProcessAncestry processAncestry(qint64 pid, quint64 startTime, qint64 ancestorPid, quint64 ancestorStartTime)
{
    using enum ProcessAncestry;
    auto identity = processIdentity(pid);
    if (!identity.startTime || identity.startTime != startTime) {
        return Unknown;
    }

    while (identity.parentPid > 1 && identity.startTime >= ancestorStartTime) {
        const auto parent = processIdentity(identity.parentPid);
        if (!parent.startTime || parent.startTime > identity.startTime) {
            return Unknown;
        }
        if (identity.parentPid == ancestorPid) {
            return parent.startTime == ancestorStartTime ? Descendant : Unknown;
        }
        identity = parent;
    }
    return Unrelated;
}
