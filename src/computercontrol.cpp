// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "computercontrol.h"
#include "requestobject.h"

#include "base/event_loop.h"
#include "base/logging.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <sys/epoll.h>
#include <wayland-client.h>

#include <cutefish-computer-control-v1-client-protocol.h>

using namespace cutefish;

struct RemoteControlEvents {
    static void granted(void *data, cutefish_computer_control_v1 *)
    {
        auto *control = static_cast<RemoteControl *>(data);
        control->m_granted = true;
        // Where the pointer starts, for the relative motion that follows.
        cutefish_computer_control_v1_get_pointer(control->m_control);
        if (control->onGranted)
            control->onGranted();
    }

    static void revoked(void *data, cutefish_computer_control_v1 *, uint32_t reason)
    {
        auto *control = static_cast<RemoteControl *>(data);
        control->m_granted = false;
        if (std::exchange(control->m_revoked, true))
            return;
        if (control->onRevoked)
            control->onRevoked(reason);
    }

    // Dropped input is expected while the user uses the seat or a system
    // dialog is in front; nothing here acts on it.
    static void rejected(void *, cutefish_computer_control_v1 *, uint32_t) { }

    static void window(void *, cutefish_computer_control_v1 *, uint32_t, const char *, const char *, int32_t,
                       int32_t, int32_t, int32_t, uint32_t)
    {
    }

    static void windowsDone(void *, cutefish_computer_control_v1 *) { }

    static void pointer(void *data, cutefish_computer_control_v1 *, wl_fixed_t x, wl_fixed_t y)
    {
        static_cast<RemoteControl *>(data)->m_pointer =
                base::PointF(wl_fixed_to_double(x), wl_fixed_to_double(y));
    }
};

static const cutefish_computer_control_v1_listener controlListener = {
        RemoteControlEvents::granted,
        RemoteControlEvents::revoked,
        RemoteControlEvents::rejected,
        RemoteControlEvents::window,
        RemoteControlEvents::windowsDone,
        RemoteControlEvents::pointer,
};

RemoteControl::RemoteControl(ComputerControl *owner, cutefish_computer_control_v1 *control)
    : m_owner(owner)
    , m_control(control)
{
    cutefish_computer_control_v1_add_listener(m_control, &controlListener, this);
}

RemoteControl::~RemoteControl()
{
    if (!m_owner)
        return;
    // Releases whatever the control still holds.
    cutefish_computer_control_v1_destroy(m_control);
    ComputerControl *owner = m_owner;
    owner->release(this);
    owner->flush();
}

void RemoteControl::lose()
{
    m_control = nullptr;
    m_owner = nullptr;
    m_granted = false;
    if (!std::exchange(m_revoked, true) && onRevoked)
        onRevoked(Unavailable);
}

void RemoteControl::motion(const base::PointF &position)
{
    if (!m_granted)
        return;
    m_pointer = position;
    cutefish_computer_control_v1_motion(m_control, wl_fixed_from_double(position.x()),
                                        wl_fixed_from_double(position.y()));
    m_owner->flush();
}

// CUTEFISH_PORTAL_NUDGE=0 turns the pointer nudge off (to measure the repaint
// delay without it).
static bool nudgeEnabled()
{
    static const bool enabled = [] {
        const char *value = std::getenv("CUTEFISH_PORTAL_NUDGE");
        return !value || std::string(value) != "0";
    }();
    return enabled;
}

void RemoteControl::nudge()
{
    if (!nudgeEnabled() || !m_granted || m_nudging)
        return;
    m_nudging = true;
    m_nudgeStep = 0;
    static const std::chrono::milliseconds delays[] = {std::chrono::milliseconds(50), std::chrono::milliseconds(90),
                                                       std::chrono::milliseconds(160), std::chrono::milliseconds(200)};
    m_nudgeTimer.setSingleShot(true);
    m_nudgeTimer.onTimeout = [this] {
        if (!m_granted) {
            m_nudging = false;
            return;
        }
        const int step = m_nudgeStep++;
        if (step < 3) {
            const base::PointF home = m_pointer;
            motion(base::PointF(home.x() + 1, home.y()));
            motion(home);
            m_nudgeTimer.start(delays[step + 1]);
        } else {
            m_nudging = false;
        }
    };
    m_nudgeTimer.start(delays[0]);
}

void RemoteControl::moveBy(double dx, double dy)
{
    motion(base::PointF(m_pointer.x() + dx, m_pointer.y() + dy));
}

void RemoteControl::button(uint32_t button, bool pressed)
{
    if (!m_granted)
        return;
    cutefish_computer_control_v1_button(m_control, button,
                                        pressed ? CUTEFISH_COMPUTER_CONTROL_V1_STATE_PRESSED
                                                : CUTEFISH_COMPUTER_CONTROL_V1_STATE_RELEASED);
    m_owner->flush();
}

void RemoteControl::axis(int horizontal, int vertical)
{
    if (!m_granted)
        return;
    cutefish_computer_control_v1_axis(m_control, horizontal, vertical);
    m_owner->flush();
}

void RemoteControl::key(uint32_t key, bool pressed)
{
    if (!m_granted)
        return;
    cutefish_computer_control_v1_key(m_control, key,
                                     pressed ? CUTEFISH_COMPUTER_CONTROL_V1_STATE_PRESSED
                                             : CUTEFISH_COMPUTER_CONTROL_V1_STATE_RELEASED);
    m_owner->flush();
}

void RemoteControl::keysym(uint32_t keysym, bool pressed)
{
    if (!m_granted)
        return;
    cutefish_computer_control_v1_keysym(m_control, keysym,
                                        pressed ? CUTEFISH_COMPUTER_CONTROL_V1_STATE_PRESSED
                                                : CUTEFISH_COMPUTER_CONTROL_V1_STATE_RELEASED);
    m_owner->flush();
}

struct ComputerControlEvents {
    static void global(void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t)
    {
        auto *self = static_cast<ComputerControl *>(data);
        if (!strcmp(interface, cutefish_computer_control_manager_v1_interface.name) && !self->m_manager) {
            self->m_manager = static_cast<cutefish_computer_control_manager_v1 *>(wl_registry_bind(
                    registry, name, &cutefish_computer_control_manager_v1_interface, 1));
        }
    }

    static void globalRemove(void *, wl_registry *, uint32_t) { }
};

static const wl_registry_listener registryListener = {
        ComputerControlEvents::global,
        ComputerControlEvents::globalRemove,
};

ComputerControl::ComputerControl()
    : m_eventLoop(base::EventLoop::current())
{
}

ComputerControl::~ComputerControl()
{
    *m_alive = false;
    disconnect();
}

bool ComputerControl::available()
{
    if (m_display)
        return m_manager != nullptr;
    m_display = wl_display_connect(nullptr);
    if (!m_display) {
        CF_WARNING(base::LogCategory::defaultCategory())
                << "Cannot connect to the Wayland display for computer control";
        return false;
    }
    m_registry = wl_display_get_registry(m_display);
    wl_registry_add_listener(m_registry, &registryListener, this);
    if (wl_display_roundtrip(m_display) < 0) {
        disconnect();
        return false;
    }
    if (!m_manager) {
        // The compositor shows the global only to the executables it trusts.
        CF_WARNING(base::LogCategory::defaultCategory())
                << "The compositor does not offer computer control to this portal; start it with "
                   "--computer-control-client for this executable";
        disconnect();
        return false;
    }
    m_watch = m_eventLoop->watch(wl_display_get_fd(m_display), EPOLLIN, [this](uint32_t) { dispatch(); });
    return true;
}

std::unique_ptr<RemoteControl> ComputerControl::request(const std::string &agentName)
{
    if (!available())
        return nullptr;
    cutefish_computer_control_v1 *control =
            cutefish_computer_control_manager_v1_request_control(m_manager, agentName.c_str());
    if (!control)
        return nullptr;
    std::unique_ptr<RemoteControl> remote(new RemoteControl(this, control));
    m_controls.insert(remote.get());
    flush();
    return remote;
}

void ComputerControl::release(RemoteControl *control)
{
    m_controls.erase(control);
    control->m_owner = nullptr;
    control->m_control = nullptr;
}

void ComputerControl::flush()
{
    if (m_display && wl_display_flush(m_display) < 0 && errno != EAGAIN)
        scheduleDisconnect();
}

void ComputerControl::scheduleDisconnect()
{
    if (m_disconnectPending || !m_display)
        return;
    m_disconnectPending = true;
    later(m_alive, [this] {
        if (m_disconnectPending)
            disconnect();
    });
}

void ComputerControl::dispatch()
{
    if (!m_display || m_dispatching)
        return;
    m_dispatching = true;
    bool failed = false;
    while (wl_display_prepare_read(m_display) != 0) {
        if (wl_display_dispatch_pending(m_display) < 0) {
            failed = true;
            break;
        }
    }
    if (!failed) {
        wl_display_flush(m_display);
        failed = wl_display_read_events(m_display) < 0 || wl_display_dispatch_pending(m_display) < 0;
    }
    m_dispatching = false;
    if (failed)
        scheduleDisconnect();
    else
        flush();
}

void ComputerControl::disconnect()
{
    m_disconnectPending = false;
    if (!m_display)
        return;
    if (m_watch) {
        m_eventLoop->unwatch(m_watch);
        m_watch = 0;
    }
    // The controls learn that the compositor is gone; they may be destroyed
    // from their callbacks, so each goes through the set again.
    while (!m_controls.empty()) {
        RemoteControl *control = *m_controls.begin();
        m_controls.erase(m_controls.begin());
        control->lose();
    }
    if (m_manager)
        cutefish_computer_control_manager_v1_destroy(m_manager);
    m_manager = nullptr;
    if (m_registry)
        wl_registry_destroy(m_registry);
    m_registry = nullptr;
    wl_display_disconnect(m_display);
    m_display = nullptr;
}
