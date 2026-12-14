// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#pragma once

#include <QString>

struct ProcessIdentity {
    qint64 parentPid = 0;
    quint64 startTime = 0;
};

ProcessIdentity processIdentity(qint64 pid);
quint64 processStartTime(qint64 pid);

QString processExecutable(qint64 pid, quint64 startTime);

enum class ProcessAncestry {
    Unrelated,
    Descendant,
    Unknown,
};

ProcessAncestry processAncestry(qint64 pid, quint64 startTime, qint64 ancestorPid, quint64 ancestorStartTime);
