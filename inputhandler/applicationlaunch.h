// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#pragma once

#include <QObject>
#include <QVariantMap>

// One asynchronous lookup for a controller reader's current process lifetime.
class ApplicationLaunch : public QObject
{
    Q_OBJECT

public:
    ApplicationLaunch(qint64 pid, quint64 startTime, const QString &group, QObject *parent);

    bool current(quint64 startTime) const;
    bool matches(qint64 helper, const QString &id, const QString &desktopFile) const;

Q_SIGNALS:
    void changed();

private Q_SLOTS:
    void propertiesChanged(const QString &interface, const QVariantMap &values, const QStringList &invalidated);
    void unitRemoved(const QString &name);
    void subscribe();
    void refresh();

private:
    void readUnit();
    void readProperty(const QString &property);

    const qint64 m_pid;
    const quint64 m_startTime;
    const QString m_group;
    QString m_path;
    QString m_unit;
    QByteArray m_invocation;
    QString m_source;
    qint64 m_mainPid = 0;
    quint64 m_mainStart = 0;
    bool m_ready = false;
    quint64 m_generation = 0;
};
