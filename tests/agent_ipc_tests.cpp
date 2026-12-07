#include "../src/component/agent_process.h"

#include <Windows.h>

#include <filesystem>
#include <iostream>

using craybridge::windows::AgentProcess;

bool run_agent_ipc_tests() {
    const auto helper = std::filesystem::current_path()
        / L"bin" / L"agent" / L"Release_x64" / L"CrayonShell.WindowsAgent.exe";

    const auto journal = std::filesystem::temp_directory_path()
        / L"CrayonShellWindowsBridgeTests"
        / L"foo_crayonshell_windows_bridge" / L"recovery.bin";
    std::error_code directory_error;
    std::filesystem::create_directories(
        journal.parent_path().parent_path(), directory_error);
    if (directory_error) {
        std::cerr << "Could not create the bridge test profile directory.\n";
        return false;
    }

    AgentProcess agent;
    unsigned long error = ERROR_SUCCESS;
    if (!agent.start(helper, journal, error)) {
        std::cerr << "AgentProcess::start failed with Win32 error "
                  << error << ".\n";
        return false;
    }

    bool passed = agent.connected();
    for (int attempt = 0; attempt < 3 && passed; ++attempt) {
        error = ERROR_SUCCESS;
        if (!agent.ping(error)) {
            std::cerr << "Agent IPC ping failed with Win32 error "
                      << error << ".\n";
            passed = false;
        }
    }

    craybridge::windows::ipc::AccentCapabilitiesPayload capabilities{};
    if (passed && !agent.query_accent_capabilities(capabilities, error)) {
        std::cerr << "Accent capabilities IPC failed with Win32 error "
                  << error << ".\n";
        passed = false;
    }

    craybridge::windows::ipc::AccentResultPayload restore{};
    if (passed && !agent.restore_accent(restore, error)) {
        std::cerr << "Accent restore IPC failed with Win32 error "
                  << error << ".\n";
        passed = false;
    }

    craybridge::windows::ipc::TaskbarCapabilitiesPayload taskbar_capabilities{};
    if (passed && !agent.query_taskbar_capabilities(taskbar_capabilities, error)) {
        std::cerr << "Taskbar capabilities IPC failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }

    craybridge::windows::ipc::TaskbarStatusPayload taskbar_restore{};
    if (passed && !agent.restore_taskbar_tint(taskbar_restore, error)) {
        std::cerr << "Taskbar restore IPC failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }

    craybridge::windows::ipc::TaskbarStatusPayload taskbar_status{};
    if (passed && !agent.query_taskbar_status(taskbar_status, error)) {
        std::cerr << "Taskbar status IPC failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }

    agent.stop();
    if (agent.connected()) {
        std::cerr << "AgentProcess remained connected after stop.\n";
        passed = false;
    }
    return passed;
}
