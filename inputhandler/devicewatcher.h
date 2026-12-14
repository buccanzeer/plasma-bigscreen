// SPDX-FileCopyrightText: 2026 Devin Lin <devin@kde.org>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#pragma once

#include "focussuppressionpolicy.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QSocketNotifier>
#include <QString>

class WindowFocusTracker;
class ApplicationLaunch;

/**
 * Uses inotify to watch input devices for open/close events.
 * When another process opens a monitored device, scans /proc to identify it.
 */
class DeviceWatcher : public QObject
{
    Q_OBJECT

public:
    explicit DeviceWatcher(QObject *parent = nullptr);
    ~DeviceWatcher() override;

    void addDevicePath(const QString &devicePath);
    void removeDevicePath(const QString &devicePath);

    AutomaticDestination destination() const
    {
        return m_destination;
    }

    void recheck();
    void setFocusRules(const QStringList &applicationIds);

Q_SIGNALS:
    void destinationChanged(AutomaticDestination destination);
    void applicationsObserved(const QStringList &applications);

private:
    void onInotifyEvent();
    void checkDeviceAccess();
    bool scanReaders();
    bool readsController(qint64 pid) const;
    void updateFromReaders();
    bool matchesLaunch(qint64 reader, quint64 startTime, qint64 helper, const QString &id, const QString &desktopFile);
    void setDestination(AutomaticDestination destination);

    WindowFocusTracker *m_focus = nullptr;
    QSet<QString> m_focusRules;
    ReaderApplications m_observedReaders;
    bool m_waitingForSnapshot = false;
    ControllerReaders m_readers;
    QHash<qint64, ApplicationLaunch *> m_launches;

    int m_inotifyFd = -1;
    QSocketNotifier *m_notifier = nullptr;
    QHash<int, QString> m_watchDescriptors; // wd -> device path
    QSet<QString> m_devicePaths;
    AutomaticDestination m_destination = AutomaticDestination::System;
    qint64 m_myPid;

    static const QSet<QString> s_ignoredProcesses;
};
