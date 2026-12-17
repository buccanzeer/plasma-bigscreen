// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "processidentity.h"
#include "windowfocustracker.h"
#include "qwayland-plasma-window-management.h"

#include <QSocketNotifier>
#include <QTimer>
#include <wayland-client.h>

#include <algorithm>
#include <cerrno>
#include <map>
#include <utility>

class WindowFocusTracker::Provider : public QtWayland::org_kde_plasma_window_management
{
public:
    explicit Provider(WindowFocusTracker *owner)
        : m_owner(owner)
    {
        QObject::connect(&m_readable, &QSocketNotifier::activated, m_owner, [this] {
            if (wl_display_dispatch(m_display) < 0) {
                disconnectDisplay();
                Q_EMIT m_owner->changed(true);
            } else {
                flush();
                if (m_display && std::exchange(m_dirty, false)) {
                    Q_EMIT m_owner->changed(std::exchange(m_applicationsChanged, false));
                }
            }
        });
        QObject::connect(&m_writable, &QSocketNotifier::activated, m_owner, [this] {
            flush();
        });
        m_retry.setInterval(2000);
        QObject::connect(&m_retry, &QTimer::timeout, m_owner, [this] {
            connectDisplay();
        });
        QTimer::singleShot(0, m_owner, [this] {
            connectDisplay();
        });
    }

    ~Provider() override
    {
        disconnectDisplay();
        m_retry.stop();
    }

    bool showingDesktop() const
    {
        return m_bound && m_showingDesktop;
    }

    std::optional<QList<WindowFocus>> snapshot() const
    {
        if (!m_bound || m_initialSync) {
            return std::nullopt;
        }
        QList<WindowFocus> windows;
        for (const auto &[proxy, window] : m_windows) {
            if (window->unmapped) {
                continue;
            }
            if (!window->initialized) {
                return std::nullopt;
            }
            if (window->focus.active && processStartTime(window->focus.pid) != window->focus.startTime) {
                return std::nullopt;
            }
            windows.append(window->focus);
        }
        for (const auto &[proxy, window] : m_windows) {
            if (window->unmapped || !window->focus.active) {
                continue;
            }
            QSet<struct ::org_kde_plasma_window *> visited;
            for (auto *parent = window->parent; parent;) {
                const auto it = m_windows.find(parent);
                if (it == m_windows.end() || it->second->unmapped || visited.contains(parent)) {
                    return std::nullopt;
                }
                visited.insert(parent);
                auto focus = it->second->focus;
                focus.active = false;
                focus.activeTransient = true;
                windows.append(focus);
                parent = it->second->parent;
            }
        }
        return windows;
    }

private:
    void connectDisplay()
    {
        m_display = wl_display_connect(nullptr);
        if (!m_display) {
            m_retry.start();
            return;
        }
        m_retry.stop();
        m_registry = wl_display_get_registry(m_display);
        static const wl_registry_listener listener{
            .global =
                [](void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
                    auto *provider = static_cast<Provider *>(data);
                    // Version 8 supplies the PID and version 13 introduces UUIDs.
                    if (!provider->m_bound && version >= 8 && QByteArrayView(interface) == org_kde_plasma_window_management_interface.name) {
                        provider->init(registry, name, std::min(version, 13u));
                        provider->m_bound = true;
                        provider->m_dirty = true;
                        provider->m_global = name;
                        // The bind request can precede the initial window announcements.
                        static const wl_callback_listener synced{
                            .done = [](void *data, wl_callback *callback, uint32_t) {
                                auto *provider = static_cast<Provider *>(data);
                                wl_callback_destroy(callback);
                                provider->m_initialSync = nullptr;
                                provider->m_applicationsChanged = true;
                                provider->m_dirty = true;
                            },
                        };
                        provider->m_initialSync = wl_display_sync(provider->m_display);
                        wl_callback_add_listener(provider->m_initialSync, &synced, provider);
                    }
                },
            .global_remove =
                [](void *data, wl_registry *, uint32_t name) {
                    auto *provider = static_cast<Provider *>(data);
                    if (provider->m_bound && name == provider->m_global) {
                        provider->releaseWindows(true);
                        provider->m_dirty = true;
                    }
                },
        };
        wl_registry_add_listener(m_registry, &listener, this);
        const int fd = wl_display_get_fd(m_display);
        m_readable.setSocket(fd);
        m_writable.setSocket(fd);
        m_readable.setEnabled(true);
        flush();
    }

    void flush()
    {
        if (wl_display_flush(m_display) >= 0) {
            m_writable.setEnabled(false);
        } else if (errno == EAGAIN) {
            m_writable.setEnabled(true);
        } else {
            disconnectDisplay();
            Q_EMIT m_owner->changed(true);
        }
    }

    void disconnectDisplay()
    {
        if (!m_display) {
            return;
        }
        m_readable.setEnabled(false);
        m_writable.setEnabled(false);
        releaseWindows(false);
        wl_registry_destroy(m_registry);
        m_registry = nullptr;
        wl_display_disconnect(m_display);
        m_display = nullptr;
        m_retry.start();
    }

    class Window : public QtWayland::org_kde_plasma_window
    {
    public:
        Window(struct ::org_kde_plasma_window *proxy, Provider *provider)
            : QtWayland::org_kde_plasma_window(proxy)
            , provider(provider)
        {
        }

        WindowFocus focus{};
        struct ::org_kde_plasma_window *parent = nullptr;
        bool initialized = false;
        bool unmapped = false;

    protected:
        void org_kde_plasma_window_app_id_changed(const QString &id) override
        {
            focus.applicationId = id.endsWith(QStringLiteral(".desktop")) ? id.chopped(8) : id;
            provider->m_applicationsChanged = true;
            provider->m_dirty = true;
        }

        void org_kde_plasma_window_pid_changed(uint32_t pid) override
        {
            focus.pid = pid;
            focus.startTime = processStartTime(pid);
            provider->m_applicationsChanged = true;
            provider->m_dirty = true;
        }

        void org_kde_plasma_window_state_changed(uint32_t state) override
        {
            const bool active = state & QtWayland::org_kde_plasma_window_management::state_active;
            const bool minimized = state & QtWayland::org_kde_plasma_window_management::state_minimized;
            if (focus.active != active || focus.minimized != minimized) {
                focus.active = active;
                focus.minimized = minimized;
                provider->m_dirty = true;
            }
        }

        void org_kde_plasma_window_parent_window(struct ::org_kde_plasma_window *proxy) override
        {
            parent = proxy;
            provider->m_dirty = true;
        }

        void org_kde_plasma_window_initial_state() override
        {
            initialized = true;
            provider->m_applicationsChanged = true;
            provider->m_dirty = true;
        }

        void org_kde_plasma_window_unmapped() override
        {
            unmapped = true;
            provider->m_applicationsChanged = true;
            provider->m_dirty = true;
            QTimer::singleShot(0, provider->m_owner, [provider = provider, proxy = object()] {
                const auto window = provider->m_windows.find(proxy);
                if (window != provider->m_windows.end() && window->second->unmapped) {
                    window->second->destroy();
                    provider->m_windows.erase(window);
                    provider->flush();
                }
            });
        }

    private:
        Provider *const provider;
    };

    void org_kde_plasma_window_management_show_desktop_changed(uint32_t state) override
    {
        m_showingDesktop = state == show_desktop_enabled;
        m_dirty = true;
    }

    void org_kde_plasma_window_management_window(uint32_t id) override
    {
        addWindow(get_window(id));
    }

    void org_kde_plasma_window_management_window_with_uuid(uint32_t, const QString &uuid) override
    {
        addWindow(get_window_by_uuid(uuid));
    }

    void addWindow(struct ::org_kde_plasma_window *proxy)
    {
        if (proxy) {
            m_windows.emplace(proxy, std::make_unique<Window>(proxy, this));
            m_dirty = true;
        }
    }

    void releaseWindows(bool connected)
    {
        if (!m_bound) {
            return;
        }
        for (const auto &[proxy, window] : m_windows) {
            if (connected) {
                window->destroy();
            } else {
                wl_proxy_destroy(reinterpret_cast<wl_proxy *>(proxy));
            }
        }
        m_windows.clear();
        if (m_initialSync) {
            wl_callback_destroy(m_initialSync);
            m_initialSync = nullptr;
        }
        m_applicationsChanged = true;
        wl_proxy_destroy(reinterpret_cast<wl_proxy *>(object()));
        m_bound = false;
        m_showingDesktop = false;
    }

    WindowFocusTracker *const m_owner;
    wl_display *m_display = nullptr;
    wl_registry *m_registry = nullptr;
    wl_callback *m_initialSync = nullptr;
    QSocketNotifier m_readable{QSocketNotifier::Read};
    QSocketNotifier m_writable{QSocketNotifier::Write};
    QTimer m_retry;
    quint32 m_global = 0;
    bool m_bound = false;
    bool m_showingDesktop = false;
    bool m_dirty = false;
    bool m_applicationsChanged = false;
    std::map<struct ::org_kde_plasma_window *, std::unique_ptr<Window>> m_windows;
};

WindowFocusTracker::WindowFocusTracker(QObject *parent)
    : QObject(parent)
    , m_provider(std::make_unique<Provider>(this))
{
}

WindowFocusTracker::~WindowFocusTracker() = default;

std::optional<QList<WindowFocus>> WindowFocusTracker::snapshot() const
{
    return m_provider->snapshot();
}

bool WindowFocusTracker::showingDesktop() const
{
    return m_provider->showingDesktop();
}
