#pragma once

#include "base/dbus.h"
#include "base/geometry.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class PipeWireCore;
class ScreenCastSession;
class StartRequest;
class WaylandCapture;

struct CaptureOutput;
struct CaptureToplevel;

// The permission dialog consumes arrays of dictionaries (aa{sv}), not av.
cutefish::base::dbus::VariantMap screenCastSourceOptions(
        uint32_t types, const std::vector<CaptureOutput> &outputs,
        const std::vector<CaptureToplevel> &toplevels);
uint32_t screenCastCursorMode(const cutefish::base::dbus::VariantMap &options);
bool screenCastPaintsCursor(uint32_t cursorMode);

// Where a stream sits on the desktop: its logical rectangle, and the size in
// pixels of the frames it carries.
struct StreamGeometry {
    cutefish::base::PointF position;
    cutefish::base::SizeF size;
    int32_t pixelWidth = 0;
    int32_t pixelHeight = 0;
};

// What the RemoteDesktop portal adds to a screen cast session it shares.
struct RemoteSessionHooks {
    // Runs once the streams run (at once when no source was selected), before
    // Start answers. The answer waits for `proceed`, which takes the response
    // code (0 on success) and results to add.
    std::function<void(std::function<void(uint32_t, const cutefish::base::dbus::VariantMap &)> proceed)>
            beforeReply;
    // The session ended, for whatever reason.
    std::function<void()> closed;
};

class ScreenCastPortal
{
public:
    explicit ScreenCastPortal(cutefish::base::dbus::Connection *bus);
    ~ScreenCastPortal();

    bool publish();

    // RemoteDesktop sessions are screen cast sessions that also take input:
    // the streams are the ones ScreenCast.SelectSources chose, and
    // RemoteDesktop.Start starts them. False when the path is not a session
    // handle or is taken.
    bool createRemoteSession(const std::string &path, const std::string &sender, const std::string &appId,
                             RemoteSessionHooks hooks);
    // The persistence a RemoteDesktop client asks for with SelectDevices.
    bool selectRemoteDevices(const std::string &path, const std::string &sender,
                             const cutefish::base::dbus::VariantMap &options);
    // RemoteDesktop.Start.
    void startRemoteSession(cutefish::base::dbus::MethodCall &call);
    // Closes a remote session on the portal's own account, telling the frontend.
    void closeRemoteSession(const std::string &path);
    // The stream the session runs on a PipeWire node, if any.
    std::optional<StreamGeometry> streamGeometry(const std::string &path, uint32_t node) const;
    bool hasRemoteSession(const std::string &path, const std::string &sender) const;

    uint32_t version() const { return 4; }
    // Monitors and windows; the compositor exposes no virtual sources.
    uint32_t availableSourceTypes() const { return 1 | 2; }
    // Hidden or embedded; cursor metadata is not produced.
    uint32_t availableCursorModes() const { return 1 | 2; }

private:
    friend class ScreenCastSession;
    friend class StartRequest;

    void createSession(cutefish::base::dbus::MethodCall &call);
    void selectSources(cutefish::base::dbus::MethodCall &call);
    void start(cutefish::base::dbus::MethodCall &call);
    ScreenCastSession *session(const std::string &path, const std::string &sender) const;
    // Destroys the session on the next loop turn.
    void deleteLater(ScreenCastSession *session);

    cutefish::base::dbus::Connection *m_bus;
    cutefish::base::dbus::Object m_object;
    std::unique_ptr<WaylandCapture> m_wayland;
    std::unique_ptr<PipeWireCore> m_pipewire;
    // After the connections they use, so they go first.
    std::map<std::string, std::unique_ptr<ScreenCastSession>> m_sessions;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
