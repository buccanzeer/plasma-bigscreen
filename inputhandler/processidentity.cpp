// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "processidentity.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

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

QString processExecutable(qint64 pid)
{
    return QFileInfo(QStringLiteral("/proc/%1/exe").arg(pid)).canonicalFilePath();
}

bool processMatchesArguments(qint64 pid, quint64 startTime, const QStringList &arguments, const QString &workingDirectory)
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

QString processControlGroup(qint64 pid)
{
    QFile file(QStringLiteral("/proc/%1/cgroup").arg(pid));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    for (const auto &line : file.readAll().split('\n')) {
        if (line.startsWith("0::/")) {
            return QString::fromLocal8Bit(line.sliced(3));
        }
    }
    return {};
}

// Some bootstrap scripts remain the service's main process. Require the
// application's live single-instance endpoint as independent evidence for
// a child reader. A stale PID file or an inherited descriptor alone fails.
bool holdsApplicationPipe(qint64 pid, const QString &desktopId)
{
    if (desktopId.isEmpty() || desktopId.startsWith(QLatin1Char('.')) || desktopId.contains(QLatin1Char('/'))) {
        return false;
    }
    const auto base = QDir::homePath() + QStringLiteral("/.%1/%1").arg(desktopId);
    const auto pipePath = QFile::encodeName(base + QStringLiteral(".pipe"));
    struct stat pipeInfo;
    if (lstat(pipePath.constData(), &pipeInfo) || !S_ISFIFO(pipeInfo.st_mode) || pipeInfo.st_uid != getuid()) {
        return false;
    }

    const auto pidPath = QFile::encodeName(base + QStringLiteral(".pid"));
    const int fd = open(pidPath.constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) {
        return false;
    }
    struct stat pidInfo;
    char buffer[32];
    const bool regular = !fstat(fd, &pidInfo) && S_ISREG(pidInfo.st_mode) && pidInfo.st_uid == getuid();
    const auto size = regular ? read(fd, buffer, sizeof(buffer)) : -1;
    close(fd);
    if (size <= 0 || size == sizeof(buffer) || QByteArrayView(buffer, size).trimmed() != QByteArray::number(pid)) {
        return false;
    }

    const QDir descriptors(QStringLiteral("/proc/%1/fd").arg(pid));
    const auto entries = descriptors.entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot, QDir::Unsorted);
    for (const auto &entry : entries) {
        struct stat info;
        if (!stat(QFile::encodeName(descriptors.filePath(entry)).constData(), &info)
            && info.st_dev == pipeInfo.st_dev && info.st_ino == pipeInfo.st_ino) {
            return true;
        }
    }
    return false;
}
