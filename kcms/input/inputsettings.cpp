/*
 * SPDX-FileCopyrightText: 2026 Devin Lin <devin@kde.org>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "inputsettings.h"
#include "inputhandlerinterface.h"

#include <KApplicationTrader>
#include <KPluginFactory>
#include <KSycoca>
#include <QCollator>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QDebug>
#include <QTimer>
#include <algorithm>
#include <utility>

K_PLUGIN_CLASS_WITH_JSON(InputSettings, "kcm_mediacenter_input.json")

using namespace Qt::StringLiterals;

static const QString s_serviceName = u"org.kde.plasma.bigscreen.inputhandler"_s;
static const QString s_objectPath = u"/InputHandler"_s;

static QVariantMap controllerMapFromVariant(QVariant controller)
{
    if (controller.canConvert<QDBusVariant>()) {
        controller = controller.value<QDBusVariant>().variant();
    }

    if (controller.canConvert<QVariantMap>()) {
        return controller.toMap();
    }

    if (controller.canConvert<QDBusArgument>()) {
        QVariantMap controllerMap;
        controller.value<QDBusArgument>() >> controllerMap;
        return controllerMap;
    }

    return {};
}

static QVariantList controllerListFromDBusReply(const QVariantList &controllers)
{
    QVariantList controllerList;
    controllerList.reserve(controllers.size());

    for (QVariant controller : controllers) {
        QVariantMap controllerMap = controllerMapFromVariant(controller);
        if (!controllerMap.isEmpty()) {
            controllerList.append(controllerMap);
        }
    }

    return controllerList;
}

InputSettings::InputSettings(QObject *parent, const KPluginMetaData &data)
    : KQuickConfigModule(parent, data)
    , m_serviceWatcher(new QDBusServiceWatcher(s_serviceName,
                                               QDBusConnection::sessionBus(),
                                               QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration,
                                               this))
{
    setButtons(NoAdditionalButton);

    connect(KSycoca::self(), qOverload<>(&KSycoca::databaseChanged), this, &InputSettings::updateApplications);

    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceRegistered, this, &InputSettings::connectToService);
    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceUnregistered, this, &InputSettings::disconnectFromService);

    if (QDBusConnection::sessionBus().interface()->isServiceRegistered(s_serviceName)) {
        connectToService();
    }
}

InputSettings::~InputSettings()
{
    disconnectFromService();
}

bool InputSettings::serviceAvailable() const
{
    return m_serviceAvailable;
}

bool InputSettings::enabled() const
{
    return m_enabled;
}

void InputSettings::setEnabled(bool enabled)
{
    if (!m_interface) {
        return;
    }

    m_interface->setEnabled(enabled);
    updateFromService();
}

bool InputSettings::gameControllerEnabled() const
{
    return m_gameControllerEnabled;
}

void InputSettings::setGameControllerEnabled(bool enabled)
{
    if (!m_interface) {
        return;
    }

    m_interface->setGameControllerEnabled(enabled);
    updateFromService();
}

bool InputSettings::cecEnabled() const
{
    return m_cecEnabled;
}

void InputSettings::setCecEnabled(bool enabled)
{
    if (!m_interface) {
        return;
    }

    m_interface->setCecEnabled(enabled);
    updateFromService();
}

int InputSettings::hdmiPort() const
{
    return m_hdmiPort;
}

void InputSettings::setHdmiPort(int port)
{
    if (!m_interface) {
        return;
    }

    m_interface->setHdmiPort(port);
    updateFromService();
}

bool InputSettings::autoSuppressInput() const
{
    return m_autoSuppressInput;
}

void InputSettings::setAutoSuppressInput(bool enabled)
{
    if (!m_interface) {
        return;
    }

    m_interface->setAutoSuppressInput(enabled);
    updateFromService();
}

bool InputSettings::focusRulesAvailable() const
{
    return m_focusRulesAvailable;
}

QStringList InputSettings::focusAwareApplications() const
{
    return m_focusAwareApplications;
}

QStringList InputSettings::observedControllerApplications() const
{
    return m_observedControllerApplications;
}

QVariantList InputSettings::applications() const
{
    return m_applications;
}

void InputSettings::updateApplications()
{
    QHash<QString, QString> names;
    if (m_focusRulesAvailable) {
        const auto services = KApplicationTrader::query([](const KService::Ptr &service) {
            return !service->noDisplay() && service->showOnCurrentPlatform() && !service->desktopEntryName().isEmpty();
        });
        for (const auto &service : services) {
            names.insert(service->desktopEntryName(), service->name());
        }
    }
    // Keep saved rules removable even after uninstalling an application.
    for (const auto &id : m_focusAwareApplications) {
        if (!names.contains(id)) {
            names.insert(id, id);
        }
    }

    auto ids = names.keys();
    QCollator collator;
    std::sort(ids.begin(), ids.end(), [&](const QString &left, const QString &right) {
        const int order = collator.compare(names.value(left), names.value(right));
        return order == 0 ? left < right : order < 0;
    });

    QVariantList result;
    result.reserve(ids.size());
    for (const auto &id : ids) {
        result.append(QVariantMap{{u"id"_s, id}, {u"name"_s, names.value(id)}});
    }
    if (m_applications != result) {
        m_applications = std::move(result);
        Q_EMIT applicationsChanged();
    }
}

bool InputSettings::clearControllerApplicationHistory()
{
    if (!m_interface || !m_focusRulesAvailable) {
        return false;
    }

    QDBusPendingReply<bool> reply = m_interface->clearControllerApplicationHistory();
    reply.waitForFinished();
    if (reply.isError()) {
        qWarning() << "Failed to clear controller application history:" << reply.error().message();
        return false;
    }
    return reply.value();
}

void InputSettings::setFocusAwareApplication(const QString &applicationId, bool enabled)
{
    if (!m_interface || !m_focusRulesAvailable || applicationId.isEmpty()) {
        return;
    }

    QDBusPendingReply<> reply = m_interface->setFocusAwareApplication(applicationId, enabled);
    reply.waitForFinished();
    if (reply.isError()) {
        qWarning() << "Failed to update focus-aware application:" << reply.error().message();
    }
    updateFromService();
}

QVariantList InputSettings::connectedControllers() const
{
    return m_connectedControllers;
}

void InputSettings::setControllerEnabled(const QString &uniqueIdentifier, bool enabled)
{
    if (!m_interface) {
        return;
    }

    m_interface->setControllerEnabled(uniqueIdentifier, enabled);
    updateFromService();
}

void InputSettings::setStartButtonEnabledWhenSuppressed(const QString &uniqueIdentifier, bool enabled)
{
    if (!m_interface) {
        return;
    }

    m_interface->setStartButtonEnabledWhenSuppressed(uniqueIdentifier, enabled);
    updateFromService();
}

void InputSettings::refresh()
{
    updateFromService();
}

void InputSettings::connectToService()
{
    if (m_interface) {
        return;
    }

    m_interface = new OrgKdePlasmaBigscreenInputhandlerInterface(s_serviceName, s_objectPath, QDBusConnection::sessionBus(), this);
    if (!m_interface->isValid()) {
        delete m_interface;
        m_interface = nullptr;
        return;
    }

    connect(m_interface, &OrgKdePlasmaBigscreenInputhandlerInterface::enabledChanged, this, &InputSettings::scheduleUpdateFromService);
    connect(m_interface, &OrgKdePlasmaBigscreenInputhandlerInterface::gameControllerEnabledChanged, this, &InputSettings::scheduleUpdateFromService);
    connect(m_interface, &OrgKdePlasmaBigscreenInputhandlerInterface::cecEnabledChanged, this, &InputSettings::scheduleUpdateFromService);
    connect(m_interface, &OrgKdePlasmaBigscreenInputhandlerInterface::hdmiPortChanged, this, &InputSettings::scheduleUpdateFromService);
    connect(m_interface, &OrgKdePlasmaBigscreenInputhandlerInterface::autoSuppressInputChanged, this, &InputSettings::scheduleUpdateFromService);
    connect(m_interface, &OrgKdePlasmaBigscreenInputhandlerInterface::connectedControllersChanged, this, &InputSettings::scheduleUpdateFromService);
    connect(m_interface, &OrgKdePlasmaBigscreenInputhandlerInterface::focusAwareApplicationsChanged, this, &InputSettings::scheduleUpdateFromService);
    connect(m_interface, &OrgKdePlasmaBigscreenInputhandlerInterface::observedControllerApplicationsChanged, this, &InputSettings::scheduleUpdateFromService);

    m_serviceAvailable = true;
    Q_EMIT serviceAvailableChanged();

    updateFromService();
}

void InputSettings::disconnectFromService()
{
    if (m_interface) {
        delete m_interface;
        m_interface = nullptr;
    }

    if (m_serviceAvailable) {
        m_serviceAvailable = false;
        Q_EMIT serviceAvailableChanged();
    }

    if (m_focusRulesAvailable) {
        m_focusRulesAvailable = false;
        m_focusAwareApplications.clear();
        m_observedControllerApplications.clear();
        updateApplications();
        Q_EMIT focusRulesChanged();
    }

    if (!m_connectedControllers.isEmpty()) {
        m_connectedControllers.clear();
        Q_EMIT connectedControllersChanged();
    }
}

void InputSettings::scheduleUpdateFromService()
{
    if (m_updateScheduled) {
        return;
    }

    m_updateScheduled = true;
    QTimer::singleShot(0, this, [this]() {
        m_updateScheduled = false;
        updateFromService();
    });
}

void InputSettings::updateFromService()
{
    m_updateScheduled = false;

    if (!m_interface) {
        return;
    }

    bool enabled = m_interface->enabled();
    if (m_enabled != enabled) {
        m_enabled = enabled;
        Q_EMIT enabledChanged();
    }

    bool gameControllerEnabled = m_interface->gameControllerEnabled();
    if (m_gameControllerEnabled != gameControllerEnabled) {
        m_gameControllerEnabled = gameControllerEnabled;
        Q_EMIT gameControllerEnabledChanged();
    }

    bool cecEnabled = m_interface->cecEnabled();
    if (m_cecEnabled != cecEnabled) {
        m_cecEnabled = cecEnabled;
        Q_EMIT cecEnabledChanged();
    }

    int hdmiPort = m_interface->hdmiPort();
    if (m_hdmiPort != hdmiPort) {
        m_hdmiPort = hdmiPort;
        Q_EMIT hdmiPortChanged();
    }

    bool autoSuppressInput = m_interface->autoSuppressInput();
    if (m_autoSuppressInput != autoSuppressInput) {
        m_autoSuppressInput = autoSuppressInput;
        Q_EMIT autoSuppressInputChanged();
    }

    // The running handler may predate the settings module after an upgrade.
    const auto rules = m_interface->focusAwareApplications();
    const bool available = !m_interface->lastError().isValid();
    const auto observed = available ? m_interface->observedControllerApplications() : QStringList{};
    const bool rulesChanged = available != m_focusRulesAvailable || rules != m_focusAwareApplications;
    if (rulesChanged || observed != m_observedControllerApplications) {
        m_focusRulesAvailable = available;
        m_focusAwareApplications = rules;
        m_observedControllerApplications = observed;
        if (rulesChanged) {
            updateApplications();
        }
        Q_EMIT focusRulesChanged();
    }

    QDBusPendingReply<QVariantList> reply = m_interface->connectedControllers();
    reply.waitForFinished();

    QVariantList connectedControllers;
    if (!reply.isError()) {
        connectedControllers = controllerListFromDBusReply(reply.value());
    } else {
        qWarning() << "Failed to fetch connected input controllers:" << reply.error().message();
    }
    if (m_connectedControllers != connectedControllers) {
        m_connectedControllers = connectedControllers;
        Q_EMIT connectedControllersChanged();
    }
}

#include "inputsettings.moc"
