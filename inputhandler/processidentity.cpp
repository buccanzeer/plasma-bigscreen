// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "processidentity.h"

#include <QDir>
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

bool processMatchesCommand(qint64 pid,
                           quint64 startTime,
                           const QString &executable,
                           const QStringList &arguments,
                           const QString &workingDirectory)
{
    // Arguments are opaque without knowing the launcher's syntax. A relative
    // operand may name a different target, even if the current cwd matches
    // Path=, because the process can change directories after launch.
    if (!startTime || !std::ranges::all_of(arguments, [](const QString &argument) {
            return argument.startsWith(QLatin1Char('/'));
        })) {
        return false;
    }

    const auto directory = QStringLiteral("/proc/%1/").arg(pid);
    if (QFileInfo(directory + QStringLiteral("exe")).canonicalFilePath() != executable) {
        return false;
    }

    if (!workingDirectory.isEmpty()) {
        const auto expected = QFileInfo(workingDirectory).canonicalFilePath();
        if (!QDir::isAbsolutePath(workingDirectory) || expected.isEmpty()
            || QFileInfo(directory + QStringLiteral("cwd")).canonicalFilePath() != expected) {
            return false;
        }
    }

    QFile cmdline(directory + QStringLiteral("cmdline"));
    if (!cmdline.open(QIODevice::ReadOnly)) {
        return false;
    }
    auto command = cmdline.readAll();
    if (!command.endsWith('\0')) {
        return false;
    }
    command.chop(1);
    const auto fields = command.split('\0');
    if (fields.size() != arguments.size() + 1) {
        return false;
    }
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        if (fields[i + 1] != arguments[i].toLocal8Bit()) {
            return false;
        }
    }
    return processStartTime(pid) == startTime;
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
