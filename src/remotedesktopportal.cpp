// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "remotedesktopportal.h"
#include "computercontrol.h"

#include <algorithm>
#include <cstdlib>
#include <vector>
#include "options.h"
#include "requestobject.h"
#include "screencastportal.h"

#include "base/file.h"
#include "base/timer.h"
#include "base/logging.h"

#include <cmath>
#include <optional>

using namespace cutefish;
using base::dbus::MethodCall;
using base::dbus::ObjectPath;
using base::dbus::Variant;
using base::dbus::VariantMap;

namespace {

constexpr uint32_t deviceKeyboard = 1;
constexpr uint32_t devicePointer = 2;
constexpr uint32_t persistUntilRevoked = 2;
// libinput's measure: a wheel click is 15 units of smooth scrolling.
constexpr double unitsPerClick = 15.0;
constexpr uint32_t axisVertical = 0;

// The remote clients write the wheel as smooth units; the compositor takes
// whole clicks, so the remainder waits for the next event.
int takeClicks(double &pending)
{
    const double clicks = std::trunc(pending / unitsPerClick);
    pending -= clicks * unitsPerClick;
    return int(clicks);
}

} // namespace

struct RemoteDesktopPortal::Session {
    std::string path;
    std::string sender;
    std::string appId;
    // What the compositor shows when it asks the user.
    std::string agentName;
    uint32_t devices = deviceKeyboard | devicePointer;
    bool answered = false;
    std::unique_ptr<RemoteControl> control;
    std::map<uint32_t, StreamGeometry> geometries;
    double pendingHorizontal = 0;
    double pendingVertical = 0;
    cutefish::base::dbus::PendingCall nameLookup;
};

RemoteDesktopPortal::RemoteDesktopPortal(base::dbus::Connection *bus, ScreenCastPortal *screenCast)
    : m_bus(bus)
    , m_object(bus, "/org/freedesktop/portal/desktop", "org.freedesktop.impl.portal.RemoteDesktop")
    , m_screenCast(screenCast)
    , m_control(std::make_unique<ComputerControl>())
{
    m_object.addProperty("version", [this] { return version(); });
    m_object.addProperty("AvailableDeviceTypes", [this] { return availableDeviceTypes(); });
    m_object.addMethod("CreateSession", "oosa{sv}", "ua{sv}", [this](MethodCall &call) { createSession(call); },
                       {{"handle", "sessionHandle", "appId", "options"}, {"response", "results"}});
    m_object.addMethod("SelectDevices", "oosa{sv}", "ua{sv}", [this](MethodCall &call) { selectDevices(call); },
                       {{"handle", "sessionHandle", "appId", "options"}, {"response", "results"}});
    m_object.addMethod("Start", "oossa{sv}", "ua{sv}", [this](MethodCall &call) { start(call); },
                       {{"handle", "sessionHandle", "appId", "parentWindow", "options"}, {"response", "results"}});

    m_object.addMethod("NotifyPointerMotion", "oa{sv}dd", "",
                       [this](MethodCall &call) {
                           ObjectPath handle;
                           VariantMap options;
                           double dx = 0;
                           double dy = 0;
                           call.read(handle, options, dx, dy);
                           Session *found = session(call, handle.path);
                           if (found && (found->devices & devicePointer))
                               found->control->moveBy(dx, dy);
                           call.reply();
                       },
                       {{"sessionHandle", "options", "dx", "dy"}, {}});
    m_object.addMethod(
            "NotifyPointerMotionAbsolute", "oa{sv}udd", "",
            [this](MethodCall &call) {
                ObjectPath handle;
                VariantMap options;
                uint32_t stream = 0;
                double x = 0;
                double y = 0;
                call.read(handle, options, stream, x, y);
                Session *found = session(call, handle.path);
                if (found && (found->devices & devicePointer)) {
                    auto known = found->geometries.find(stream);
                    if (known == found->geometries.end()) {
                        if (const auto geometry = m_screenCast->streamGeometry(handle.path, stream))
                            known = found->geometries.emplace(stream, *geometry).first;
                    }
                    if (known != found->geometries.end()) {
                        // The stream's pixels onto the logical rectangle it shows.
                        const StreamGeometry &geometry = known->second;
                        const double scaleX = geometry.pixelWidth > 0 ? geometry.size.width() / geometry.pixelWidth : 1;
                        const double scaleY =
                                geometry.pixelHeight > 0 ? geometry.size.height() / geometry.pixelHeight : 1;
                        found->control->motion(base::PointF(geometry.position.x() + x * scaleX,
                                                            geometry.position.y() + y * scaleY));
                    }
                }
                call.reply();
            },
            {{"sessionHandle", "options", "stream", "x", "y"}, {}});
    m_object.addMethod("NotifyPointerButton", "oa{sv}iu", "",
                       [this](MethodCall &call) {
                           ObjectPath handle;
                           VariantMap options;
                           int32_t button = 0;
                           uint32_t state = 0;
                           call.read(handle, options, button, state);
                           Session *found = session(call, handle.path);
                           if (found && (found->devices & devicePointer) && button > 0)
                               {
                                found->control->button(uint32_t(button), state != 0);
                                if (state == 0)
                                    found->control->nudge();
                            }
                           call.reply();
                       },
                       {{"sessionHandle", "options", "button", "state"}, {}});
    m_object.addMethod("NotifyPointerAxis", "oa{sv}dd", "",
                       [this](MethodCall &call) {
                           ObjectPath handle;
                           VariantMap options;
                           double dx = 0;
                           double dy = 0;
                           call.read(handle, options, dx, dy);
                           Session *found = session(call, handle.path);
                           if (found && (found->devices & devicePointer)) {
                               found->pendingHorizontal += dx;
                               found->pendingVertical += dy;
                               const int horizontal = takeClicks(found->pendingHorizontal);
                               const int vertical = takeClicks(found->pendingVertical);
                               if (horizontal || vertical)
                                   {
                                   found->control->axis(horizontal, vertical);
                                   found->control->nudge();
                               }
                           }
                           call.reply();
                       },
                       {{"sessionHandle", "options", "dx", "dy"}, {}});
    m_object.addMethod("NotifyPointerAxisDiscrete", "oa{sv}ui", "",
                       [this](MethodCall &call) {
                           ObjectPath handle;
                           VariantMap options;
                           uint32_t axis = 0;
                           int32_t steps = 0;
                           call.read(handle, options, axis, steps);
                           Session *found = session(call, handle.path);
                           if (found && (found->devices & devicePointer) && steps != 0) {
                               if (axis == axisVertical)
                                   found->control->axis(0, steps);
                               else
                                   found->control->axis(steps, 0);
                               found->control->nudge();
                           }
                           call.reply();
                       },
                       {{"sessionHandle", "options", "axis", "steps"}, {}});
    m_object.addMethod("NotifyKeyboardKeycode", "oa{sv}iu", "",
                       [this](MethodCall &call) {
                           ObjectPath handle;
                           VariantMap options;
                           int32_t keycode = 0;
                           uint32_t state = 0;
                           call.read(handle, options, keycode, state);
                           Session *found = session(call, handle.path);
                           if (found && (found->devices & deviceKeyboard) && keycode > 0) {
                               found->control->key(uint32_t(keycode), state != 0);
                               if (state == 0)
                                   found->control->nudge();
                           }
                           call.reply();
                       },
                       {{"sessionHandle", "options", "keycode", "state"}, {}});
    m_object.addMethod("NotifyKeyboardKeysym", "oa{sv}iu", "",
                       [this](MethodCall &call) {
                           ObjectPath handle;
                           VariantMap options;
                           int32_t keysym = 0;
                           uint32_t state = 0;
                           call.read(handle, options, keysym, state);
                           Session *found = session(call, handle.path);
                           if (found && (found->devices & deviceKeyboard) && keysym > 0)
                               {
                                found->control->keysym(uint32_t(keysym), state != 0);
                                if (state == 0)
                                    found->control->nudge();
                            }
                           call.reply();
                       },
                       {{"sessionHandle", "options", "keysym", "state"}, {}});
}

RemoteDesktopPortal::~RemoteDesktopPortal()
{
    // The controls go before the connection they live on.
    m_sessions.clear();
}

bool RemoteDesktopPortal::publish()
{
    return m_object.publish();
}

// The session a Notify call is about, when it may take input now.
RemoteDesktopPortal::Session *RemoteDesktopPortal::session(const MethodCall &call, const std::string &path)
{
    const auto it = m_sessions.find(path);
    if (it == m_sessions.end() || it->second->sender != call.message().sender())
        return nullptr;
    Session *found = it->second.get();
    return found->control && found->control->granted() ? found : nullptr;
}

void RemoteDesktopPortal::createSession(MethodCall &call)
{
    ObjectPath handle;
    ObjectPath sessionHandle;
    std::string appId;
    VariantMap options;
    call.read(handle, sessionHandle, appId, options);

    const std::string path = sessionHandle.path;
    const std::string sender = call.message().sender();
    auto state = std::make_unique<Session>();
    state->path = path;
    state->sender = sender;
    state->appId = appId;
    state->agentName = appId.empty() ? std::string("Remote desktop") : appId;

    RemoteSessionHooks hooks;
    hooks.beforeReply = [this, path](std::function<void(uint32_t, const VariantMap &)> proceed) {
        askForControl(path, std::move(proceed));
    };
    hooks.closed = [this, path] {
        // From inside the session's own close, so the control goes later.
        later(m_alive, [this, path] { m_sessions.erase(path); });
    };
    if (!m_screenCast->createRemoteSession(path, sender, appId, std::move(hooks))) {
        call.reply(uint32_t(2), VariantMap());
        return;
    }
    m_sessions.emplace(path, std::move(state));

    // A client without an application ID is named by its process, which is
    // what the user knows it by.
    if (appId.empty()) {
        base::dbus::Message pidCall = m_bus->newMethodCall("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                           "org.freedesktop.DBus", "GetConnectionUnixProcessID");
        pidCall.append(sender);
        m_sessions[path]->nameLookup = m_bus->callAsync(pidCall, [this, path, alive = m_alive](const base::dbus::Reply &reply) {
            if (!*alive)
                return;
            const std::optional<uint32_t> pid = reply.isError() ? std::nullopt : reply.value<uint32_t>();
            const auto it = m_sessions.find(path);
            if (!pid || it == m_sessions.end())
                return;
            if (const auto name = base::file::read("/proc/" + std::to_string(*pid) + "/comm")) {
                std::string comm = *name;
                while (!comm.empty() && (comm.back() == '\n' || comm.back() == ' '))
                    comm.pop_back();
                if (!comm.empty())
                    it->second->agentName = comm;
            }
        });
    }
    call.reply(uint32_t(0), VariantMap{{"session_id", Variant(path.substr(path.rfind('/') + 1))}});
}

void RemoteDesktopPortal::selectDevices(MethodCall &call)
{
    ObjectPath handle;
    ObjectPath sessionHandle;
    std::string appId;
    VariantMap options;
    call.read(handle, sessionHandle, appId, options);

    const auto it = m_sessions.find(sessionHandle.path);
    if (it == m_sessions.end() || it->second->sender != call.message().sender()
        || !m_screenCast->selectRemoteDevices(sessionHandle.path, it->second->sender, options)) {
        call.reply(uint32_t(2), VariantMap());
        return;
    }
    // No type asks for everything there is.
    const uint32_t types = optionUInt(options, "types", availableDeviceTypes());
    it->second->devices = types & availableDeviceTypes();
    call.reply(uint32_t(0), VariantMap());
}

void RemoteDesktopPortal::start(MethodCall &call)
{
    m_screenCast->startRemoteSession(call);
}

void RemoteDesktopPortal::askForControl(const std::string &path,
                                        std::function<void(uint32_t, const VariantMap &)> proceed)
{
    const auto it = m_sessions.find(path);
    if (it == m_sessions.end()) {
        proceed(2, {});
        return;
    }
    Session *found = it->second.get();
    if (found->devices == 0) {
        proceed(0, VariantMap{{"devices", Variant(uint32_t(0))}});
        return;
    }
    found->control = m_control->request(found->agentName);
    if (!found->control) {
        CF_WARNING(base::LogCategory::defaultCategory()) << "Remote desktop input is unavailable";
        proceed(2, {});
        return;
    }
    found->control->onGranted = [found, proceed]() mutable {
        if (std::exchange(found->answered, true))
            return;
        proceed(0, VariantMap{{"devices", Variant(found->devices)}});
    };
    found->control->onRevoked = [this, found, path, proceed](uint32_t reason) mutable {
        if (!std::exchange(found->answered, true)) {
            // Asked and refused: the user's own no is a cancel.
            proceed(reason == RemoteControl::Denied ? 1 : 2, {});
            return;
        }
        // Stopped, locked or taken over while the session ran. From inside
        // the control's own event, so the session closes later.
        later(m_alive, [this, path] { m_screenCast->closeRemoteSession(path); });
    };
}
