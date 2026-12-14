// SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#pragma once

#include "focussuppressionpolicy.h"

#include <QObject>
#include <memory>
#include <optional>

// Uses a separate Wayland connection so the input handler can keep using
// QCoreApplication. A disconnected or unavailable provider yields no snapshot.
class WindowFocusTracker : public QObject
{
    Q_OBJECT

public:
    explicit WindowFocusTracker(QObject *parent);
    ~WindowFocusTracker() override;

    std::optional<QList<WindowFocus>> snapshot() const;
    bool showingDesktop() const;

Q_SIGNALS:
    void changed(bool applicationsChanged);

private:
    class Provider;
    const std::unique_ptr<Provider> m_provider;
};
