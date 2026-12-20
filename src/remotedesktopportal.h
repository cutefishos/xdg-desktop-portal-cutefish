// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include "base/dbus.h"

#include <map>
#include <memory>
#include <string>

class ComputerControl;
class RemoteControl;
class ScreenCastPortal;

struct StreamGeometry;

// org.freedesktop.impl.portal.RemoteDesktop. Its sessions are ScreenCast
// sessions, so the streams come from there; the input goes to the
// compositor through a computer control the user allows.
class RemoteDesktopPortal
{
public:
    RemoteDesktopPortal(cutefish::base::dbus::Connection *bus, ScreenCastPortal *screenCast);
    ~RemoteDesktopPortal();

    bool publish();

    uint32_t version() const { return 2; }
    // Keyboard and pointer; there is no virtual touch device.
    uint32_t availableDeviceTypes() const { return 1 | 2; }

private:
    struct Session;

    void createSession(cutefish::base::dbus::MethodCall &call);
    void selectDevices(cutefish::base::dbus::MethodCall &call);
    void start(cutefish::base::dbus::MethodCall &call);
    Session *session(const cutefish::base::dbus::MethodCall &call, const std::string &path);
    void askForControl(const std::string &path,
                       std::function<void(uint32_t, const cutefish::base::dbus::VariantMap &)> proceed);

    cutefish::base::dbus::Connection *m_bus;
    cutefish::base::dbus::Object m_object;
    ScreenCastPortal *m_screenCast;
    std::unique_ptr<ComputerControl> m_control;
    std::map<std::string, std::unique_ptr<Session>> m_sessions;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
