#include <SDK/foobar2000.h>

#include "../shared/version.h"

DECLARE_COMPONENT_VERSION(
    "CrayonShell Windows Integration Bridge",
    CRAYONSHELL_WINDOWS_BRIDGE_VERSION,
    "Dedicated Windows 11 accent color and taskbar tint integration for CrayonShell."
);

VALIDATE_COMPONENT_FILENAME("foo_crayonshell_windows_bridge.dll");

namespace craybridge::windows {

class WindowsBridgeRuntime final : public initquit {
public:
    void on_init() override {
        // Keep foobar2000's UI-thread initialization callback minimal.
        // Service startup, IPC, registry access and Explorer integration will
        // be owned by asynchronous workers/helper processes in later stages.
        OutputDebugStringA(
            "foo_crayonshell_windows_bridge: component initialized.\n");
    }

    void on_quit() override {
        // The runtime has no background workers in this foundation stage.
        // Later stages must signal shutdown and join owned workers here without
        // waiting on Explorer or performing blocking system operations.
        OutputDebugStringA(
            "foo_crayonshell_windows_bridge: component shutting down.\n");
    }
};

} // namespace craybridge::windows

static initquit_factory_t<craybridge::windows::WindowsBridgeRuntime>
    g_windows_bridge_runtime_factory;
