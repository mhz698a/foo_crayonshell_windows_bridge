#include "../src/component/agent_process.h"

#include <Windows.h>

#include <filesystem>
#include <iostream>

using craybridge::windows::AgentProcess;

bool run_agent_ipc_tests() {
    const auto helper = std::filesystem::current_path()
        / L"bin" / L"agent" / L"Release_x64" / L"CrayonShell.WindowsAgent.exe";

    AgentProcess agent;
    unsigned long error = ERROR_SUCCESS;
    if (!agent.start(helper, error)) {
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

    agent.stop();
    if (agent.connected()) {
        std::cerr << "AgentProcess remained connected after stop.\n";
        passed = false;
    }
    return passed;
}
