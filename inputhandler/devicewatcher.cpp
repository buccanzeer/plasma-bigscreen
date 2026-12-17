/*
 *   SPDX-FileCopyrightText: 2026 Devin Lin <devin@kde.org>
 *
 *   SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
 */

#include "applicationlaunch.h"
#include "processidentity.h"
#include "devicewatcher.h"
#include "windowfocustracker.h"

#include <KSycoca>

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>

#include <sys/inotify.h>
#include <utility>
#include <unistd.h>

const QSet<QString> DeviceWatcher::s_ignoredProcesses = {
    QStringLiteral("systemd-logind"),
    QStringLiteral("udevd"),
    QStringLiteral("systemd-udevd"),
    QStringLiteral("upowerd"),
    QStringLiteral("acpid"),
    QStringLiteral("thermald"),
    QStringLiteral("irqbalance"),
    QStringLiteral("inputattach"),
    QStringLiteral("joystickwake"),
};

DeviceWatcher::DeviceWatcher(QObject *parent)
    : QObject(parent)
    , m_myPid(QCoreApplication::applicationPid())
{
    m_inotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (m_inotifyFd < 0) {
        qWarning() << "DeviceWatcher: Failed to initialize inotify";
        return;
    }

    m_notifier = new QSocketNotifier(m_inotifyFd, QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, &DeviceWatcher::onInotifyEvent);
    connect(KSycoca::self(), qOverload<>(&KSycoca::databaseChanged), this, [this] {
        qDeleteAll(m_launches);
        m_launches.clear();
        updateFromReaders();
    }, Qt::QueuedConnection);
}

DeviceWatcher::~DeviceWatcher()
{
    if (m_inotifyFd >= 0) {
        // Remove all watches
        for (int wd : m_watchDescriptors.keys()) {
            inotify_rm_watch(m_inotifyFd, wd);
        }
        close(m_inotifyFd);
    }
}

void DeviceWatcher::addDevicePath(const QString &devicePath)
{
    if (devicePath.isEmpty() || m_devicePaths.contains(devicePath) || m_inotifyFd < 0) {
        return;
    }

    // Watch for open and close events on the device
    int wd = inotify_add_watch(m_inotifyFd, qPrintable(devicePath), IN_OPEN | IN_CLOSE_NOWRITE | IN_CLOSE_WRITE);
    if (wd < 0) {
        qWarning() << "DeviceWatcher: Failed to watch" << devicePath;
        return;
    }

    if (!m_focus) {
        m_focus = new WindowFocusTracker(this);
        connect(m_focus, &WindowFocusTracker::changed, this, [this](bool applicationsChanged) {
            if (applicationsChanged || m_waitingForSnapshot || !m_focusRules.isEmpty()) {
                updateFromReaders();
            }
        });
    }
    m_devicePaths.insert(devicePath);
    m_watchDescriptors.insert(wd, devicePath);

    // Initial check
    checkDeviceAccess();
}

void DeviceWatcher::removeDevicePath(const QString &devicePath)
{
    if (!m_devicePaths.remove(devicePath)) {
        return;
    }

    // Find and remove the watch descriptor
    for (auto it = m_watchDescriptors.begin(); it != m_watchDescriptors.end(); ++it) {
        if (it.value() == devicePath) {
            inotify_rm_watch(m_inotifyFd, it.key());
            m_watchDescriptors.erase(it);
            break;
        }
    }

    if (m_devicePaths.isEmpty()) {
        delete m_focus;
        m_focus = nullptr;
    }
    checkDeviceAccess();
}

void DeviceWatcher::onInotifyEvent()
{
    // Read and discard all pending events - we just care that something happened
    char buffer[4096];
    while (read(m_inotifyFd, buffer, sizeof(buffer)) > 0) {
        // Events consumed
    }

    // Check if device access state changed
    checkDeviceAccess();
}

void DeviceWatcher::recheck()
{
    checkDeviceAccess();
}

void DeviceWatcher::checkDeviceAccess()
{
    m_readers.clear();
    const bool othersFound = !m_devicePaths.isEmpty() && scanReaders();
    m_launches.removeIf([this, othersFound](auto it) {
        const auto pid = it.key();
        const auto start = m_focusRules.isEmpty() ? processStartTime(pid) : m_readers.value(pid);
        if (othersFound && it.value()->current(start) && (!m_focusRules.isEmpty() || readsController(pid))) {
            return false;
        }
        delete it.value();
        return true;
    });
    if (!othersFound) {
        m_observedReaders.clear();
    } else {
        // Device events can end usage even while window identities are unavailable.
        m_observedReaders.removeIf([this](auto it) {
            const auto pid = it.key();
            const auto startTime = it.value().startTime;
            if (m_focusRules.isEmpty()) {
                return !readsController(pid) || processStartTime(pid) != startTime;
            }
            return m_readers.value(pid) != startTime;
        });
    }
    if (!othersFound || m_focusRules.isEmpty()) {
        setDestination(othersFound ? AutomaticDestination::Application : AutomaticDestination::System);
    }
    updateFromReaders();
}

void DeviceWatcher::setFocusRules(const QStringList &applicationIds)
{
    const QSet<QString> rules(applicationIds.cbegin(), applicationIds.cend());
    if (m_focusRules == rules) {
        return;
    }
    m_focusRules = rules;
    checkDeviceAccess();
}

bool DeviceWatcher::matchesLaunch(qint64 reader, quint64 startTime, qint64 helper, const QString &id, const QString &desktopFile)
{
    if (reader == m_myPid || (!m_focusRules.isEmpty() && m_readers.value(reader) != startTime)) {
        return false;
    }
    auto *launch = m_launches.value(reader);
    if (launch && !launch->current(startTime)) {
        delete m_launches.take(reader);
        launch = nullptr;
    }
    if (!launch) {
        // With no rules the device scan stops at the first reader. Check
        // only the specific ancestors of identified application windows.
        const auto group = processControlGroup(reader);
        if (group.isEmpty() || group != processControlGroup(helper) || (m_focusRules.isEmpty() && !readsController(reader))) {
            return false;
        }
        launch = new ApplicationLaunch(reader, startTime, group, this);
        m_launches.insert(reader, launch);
        connect(launch, &ApplicationLaunch::changed, this, &DeviceWatcher::updateFromReaders, Qt::QueuedConnection);
    }
    return launch->matches(helper, id, desktopFile);
}

void DeviceWatcher::updateFromReaders()
{
    if (!m_focus || (m_readers.isEmpty() && m_destination == AutomaticDestination::System)) {
        m_waitingForSnapshot = false;
        return;
    }

    const auto windows = m_focus->snapshot();
    m_waitingForSnapshot = !windows.has_value();
    if (!windows) {
        if (!m_focusRules.isEmpty()) {
            setDestination(AutomaticDestination::Unresolved);
        }
        return;
    }
    const auto applications = readerApplications(*windows, [this](qint64 reader, quint64 start, qint64 helper, const QString &id, const QString &path) {
        return matchesLaunch(reader, start, helper, id, path);
    });
    if (!m_focusRules.isEmpty()) {
        setDestination(automaticDestination(m_readers, m_focusRules, applications, *windows, m_focus->showingDesktop()));
    }

    // Identity can disappear temporarily even in an initialized snapshot.
    // Retain the last observation for a live reader until a device scan
    // detects the end of its usage or a different identity is confirmed.
    m_observedReaders.removeIf([](auto it) {
        return processStartTime(it.key()) != it.value().startTime;
    });
    QSet<QString> previousIds;
    for (const auto &reader : std::as_const(m_observedReaders)) {
        previousIds.insert(reader.id);
    }

    QSet<QString> newlyObserved;
    for (auto it = applications.cbegin(); it != applications.cend(); ++it) {
        const auto &candidate = it.value();
        if (candidate.id.isEmpty() || it.key() == m_myPid) {
            continue;
        }
        // With no exceptions the normal scan stops at the first reader.
        // Only inspect identified application processes for the shortlist.
        const bool isReader = m_focusRules.isEmpty() ? readsController(it.key()) : m_readers.value(it.key()) == candidate.startTime;
        if (isReader && processStartTime(it.key()) == candidate.startTime) {
            m_observedReaders.insert(it.key(), candidate);
            if (!previousIds.contains(candidate.id)) {
                newlyObserved.insert(candidate.id);
            }
        }
    }
    // Report newly identified usage so clearing history stays effective
    // while the same applications continue to hold their devices.
    if (!newlyObserved.isEmpty()) {
        Q_EMIT applicationsObserved(newlyObserved.values());
    }
}

void DeviceWatcher::setDestination(AutomaticDestination destination)
{
    if (destination != m_destination) {
        m_destination = destination;
        Q_EMIT destinationChanged(destination);
    }
}

bool DeviceWatcher::scanReaders()
{
    QDir procDir(QStringLiteral("/proc"));
    const auto entries = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Unsorted);

    for (const QString &entry : entries) {
        bool ok;
        const qint64 pid = entry.toLongLong(&ok);
        if (!ok || pid == m_myPid) {
            continue;
        }

        const auto startTime = m_focusRules.isEmpty() ? 0 : processStartTime(pid);
        if (!readsController(pid)) {
            continue;
        }
        if (m_focusRules.isEmpty()) {
            return true;
        }
        m_readers.insert(pid, startTime == processStartTime(pid) ? startTime : 0);
    }

    return !m_readers.isEmpty();
}

bool DeviceWatcher::readsController(qint64 pid) const
{
    const QString fdDirPath = QStringLiteral("/proc/%1/fd").arg(pid);
    const QDir fdDir(fdDirPath);
    if (!fdDir.exists()) {
        return false;
    }

    // /proc fd entries are links, including links to character devices.
    const auto fds = fdDir.entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot, QDir::Unsorted);
    for (const QString &fd : fds) {
        const QString target = QFile::symLinkTarget(fdDirPath + QLatin1Char('/') + fd);
        if (!m_devicePaths.contains(target)) {
            continue;
        }

        // Check process name only when we find a matching descriptor.
        QFile commFile(QStringLiteral("/proc/%1/comm").arg(pid));
        if (commFile.open(QIODevice::ReadOnly)) {
            return !s_ignoredProcesses.contains(QString::fromUtf8(commFile.readLine()).trimmed());
        }
        return false;
    }
    return false;
}
