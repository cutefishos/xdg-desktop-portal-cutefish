// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include "base/geometry.h"
#include "base/signal.h"
#include "base/timer.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>

struct wl_display;
struct wl_registry;
struct cutefish_computer_control_manager_v1;
struct cutefish_computer_control_v1;

namespace cutefish::base {
class EventLoop;
}

class ComputerControl;

// One control of the seat, asked of the compositor with the user's say-so.
// It is pending until `onGranted` or `onRevoked` runs; a revoked control is
// inert and stays so. Input is in the compositor's global logical space.
class RemoteControl
{
public:
    ~RemoteControl();
    RemoteControl(const RemoteControl &) = delete;
    RemoteControl &operator=(const RemoteControl &) = delete;

    // The values are cutefish_computer_control_v1's revoke_reason.
    enum Revoked : uint32_t {
        Denied = 0,
        Stopped = 1,
        Locked = 2,
        Busy = 3,
        Unavailable = 4,
    };

    bool granted() const { return m_granted; }
    // Where the pointer is, as far as this control knows.
    cutefish::base::PointF pointer() const { return m_pointer; }

    void motion(const cutefish::base::PointF &position);
    void moveBy(double dx, double dy);
    void button(uint32_t button, bool pressed);
    // Whole wheel clicks; positive scrolls down and to the right.
    void axis(int horizontal, int vertical);
    void key(uint32_t key, bool pressed);
    void keysym(uint32_t keysym, bool pressed);
    // The compositor hands a window's repaint to the capture only with the next
    // periodic frame or when the pointer moves, so after input the pointer is
    // wiggled a pixel and back to make the result show up at once.
    void nudge();

    std::function<void()> onGranted;
    // After this the control is inert; destroy it.
    std::function<void(uint32_t reason)> onRevoked;

private:
    friend class ComputerControl;
    friend struct RemoteControlEvents;

    RemoteControl(ComputerControl *owner, cutefish_computer_control_v1 *control);
    // The connection is gone: the proxy is released, the control revoked.
    void lose();

    ComputerControl *m_owner;
    cutefish_computer_control_v1 *m_control;
    bool m_granted = false;
    bool m_revoked = false;
    cutefish::base::PointF m_pointer;
    cutefish::base::Timer m_nudgeTimer;
    int m_nudgeStep = 0;
    bool m_nudging = false;
};

// The Cutefish compositor's computer-control global, which it shows only to
// executables it trusts (--computer-control-client). It has a connection of
// its own, driven from the event loop and opened on first use.
class ComputerControl
{
public:
    ComputerControl();
    ~ComputerControl();
    ComputerControl(const ComputerControl &) = delete;
    ComputerControl &operator=(const ComputerControl &) = delete;

    // Connects on first use; a broken connection is dropped and retried here.
    // False when the compositor does not offer the global to this executable.
    bool available();

    // Asks the user; `agentName` is what the compositor shows. Null when not available().
    std::unique_ptr<RemoteControl> request(const std::string &agentName);

private:
    friend class RemoteControl;
    friend struct ComputerControlEvents;

    void dispatch();
    void flush();
    void disconnect();
    void scheduleDisconnect();
    void release(RemoteControl *control);

    wl_display *m_display = nullptr;
    wl_registry *m_registry = nullptr;
    cutefish_computer_control_manager_v1 *m_manager = nullptr;
    cutefish::base::EventLoop *m_eventLoop;
    int m_watch = 0;
    bool m_dispatching = false;
    bool m_disconnectPending = false;
    std::set<RemoteControl *> m_controls;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
