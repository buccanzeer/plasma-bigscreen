// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "applicationlaunch.h"
#include "processidentity.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QFileInfo>
#include <QUuid>

using namespace Qt::StringLiterals;

static const auto manager = u"org.freedesktop.systemd1"_s;
static const auto managerPath = u"/org/freedesktop/systemd1"_s;
static const QString managerInterface = manager + u".Manager"_s;
static const auto properties = u"org.freedesktop.DBus.Properties"_s;

static QDBusMessage request(const QString &path, const QString &interface, const QString &method, const QVariantList &args = {})
{
    auto message = QDBusMessage::createMethodCall(manager, path, interface, method);
    message.setAutoStartService(false);
    message.setArguments(args);
    return message;
}

ApplicationLaunch::ApplicationLaunch(qint64 pid, quint64 startTime, const QString &group, QObject *parent)
    : QObject(parent)
    , m_pid(pid)
    , m_startTime(startTime)
    , m_group(group)
{
    auto bus = QDBusConnection::sessionBus();
    auto *owner = new QDBusServiceWatcher(manager, bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(owner, &QDBusServiceWatcher::serviceOwnerChanged, this, &ApplicationLaunch::subscribe);
    bus.connect(manager, managerPath, managerInterface, u"UnitRemoved"_s, this, SLOT(unitRemoved(QString)));
    subscribe();
}

void ApplicationLaunch::subscribe()
{
    // Subscription is per bus connection and is lost on manager restart.
    QDBusConnection::sessionBus().asyncCall(request(managerPath, managerInterface, u"Subscribe"_s));
    refresh();
}

bool ApplicationLaunch::current(quint64 startTime) const
{
    return startTime && startTime == m_startTime && processControlGroup(m_pid) == m_group;
}

void ApplicationLaunch::refresh()
{
    auto bus = QDBusConnection::sessionBus();
    if (!m_path.isEmpty()) {
        bus.disconnect(manager, m_path, properties, u"PropertiesChanged"_s, this, SLOT(propertiesChanged(QString, QVariantMap, QStringList)));
    }
    ++m_generation;
    m_ready = false;
    m_path.clear();
    m_unit.clear();
    m_source.clear();
    m_invocation.clear();
    m_mainPid = 0;
    m_mainStart = 0;
    Q_EMIT changed();

    auto *lookup = new QDBusPendingCallWatcher(bus.asyncCall(request(managerPath, managerInterface, u"GetUnitByPID"_s, {uint(m_pid)})), this);
    connect(lookup, &QDBusPendingCallWatcher::finished, this, [this, generation = m_generation](auto *watcher) {
        watcher->deleteLater();
        const QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        if (generation != m_generation || reply.isError()) {
            return;
        }
        m_path = reply.value().path();
        QDBusConnection::sessionBus()
            .connect(manager, m_path, properties, u"PropertiesChanged"_s, this, SLOT(propertiesChanged(QString, QVariantMap, QStringList)));
        readUnit();
    });
}

void ApplicationLaunch::readUnit()
{
    const auto message = request(m_path, properties, u"GetAll"_s, {u"org.freedesktop.systemd1.Unit"_s});
    auto *lookup = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message), this);
    connect(lookup, &QDBusPendingCallWatcher::finished, this, [this, generation = m_generation](auto *watcher) {
        watcher->deleteLater();
        const QDBusPendingReply<QVariantMap> reply = *watcher;
        if (generation != m_generation || reply.isError()) {
            return;
        }
        const auto values = reply.value();
        m_unit = values.value(u"Id"_s).toString();
        m_invocation = values.value(u"InvocationID"_s).toByteArray();
        const auto source = values.value(u"SourcePath"_s).toString();
        if (!m_unit.startsWith(u"app-") || (!m_unit.endsWith(u".service") && !m_unit.endsWith(u".scope")) || !values.value(u"Transient"_s).toBool()
            || values.value(u"ActiveState"_s) != u"active"_s || m_invocation.size() != 16 || QUuid::fromRfc4122(m_invocation).isNull()
            || !QFileInfo(source).isAbsolute()) {
            return;
        }
        m_source = QFileInfo(source).canonicalFilePath();
        if (!m_source.isEmpty()) {
            readProperty(u"ControlGroup"_s);
        }
    });
}

void ApplicationLaunch::readProperty(const QString &property)
{
    const bool service = m_unit.endsWith(u".service");
    QString interface = service ? u"org.freedesktop.systemd1.Service"_s : u"org.freedesktop.systemd1.Scope"_s;
    if (property == u"InvocationID") {
        interface = u"org.freedesktop.systemd1.Unit"_s;
    }
    const auto message = request(m_path, properties, u"Get"_s, {interface, property});
    auto *lookup = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message), this);
    connect(lookup, &QDBusPendingCallWatcher::finished, this, [this, property, service, generation = m_generation](auto *watcher) {
        watcher->deleteLater();
        const QDBusPendingReply<QDBusVariant> reply = *watcher;
        if (generation != m_generation || reply.isError()) {
            return;
        }
        const auto value = reply.value().variant();
        if (property == u"ControlGroup") {
            if (value.toString() != m_group) {
                return;
            }
            if (service) {
                readProperty(u"MainPID"_s);
                return;
            }
        } else if (property == u"MainPID") {
            m_mainPid = value.toUInt();
            m_mainStart = processStartTime(m_mainPid);
            if (!m_mainStart || m_mainStart > m_startTime) {
                return;
            }
        }
        if (property != u"InvocationID") {
            // Reject a restart between reading the source and the leader.
            readProperty(u"InvocationID"_s);
            return;
        }
        m_ready = value.toByteArray() == m_invocation;
        Q_EMIT changed();
    });
}

void ApplicationLaunch::propertiesChanged(const QString &, const QVariantMap &values, const QStringList &invalidated)
{
    for (const auto &key : {u"ActiveState"_s, u"InvocationID"_s, u"MainPID"_s, u"SourcePath"_s, u"ControlGroup"_s}) {
        if (values.contains(key) || invalidated.contains(key)) {
            refresh();
            return;
        }
    }
}

void ApplicationLaunch::unitRemoved(const QString &name)
{
    if (name == m_unit) {
        refresh();
    }
}

bool ApplicationLaunch::matches(qint64 helper, const QString &id, const QString &desktopFile) const
{
    if (!m_ready || m_source != QFileInfo(desktopFile).canonicalFilePath() || processControlGroup(helper) != m_group || !current(processStartTime(m_pid))) {
        return false;
    }
    if (m_unit.endsWith(u".service")) {
        if (!m_mainStart || processStartTime(m_mainPid) != m_mainStart || processControlGroup(m_mainPid) != m_group) {
            return false;
        }
        if (m_mainPid == m_pid) {
            return true;
        }
        if (processAncestry(m_pid, m_startTime, m_mainPid, m_mainStart) != ProcessAncestry::Descendant) {
            return false;
        }
    }
    return holdsApplicationPipe(m_pid, id);
}
