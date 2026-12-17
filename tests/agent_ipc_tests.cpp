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

    if (passed
        && (capabilities.flags
            & craybridge::windows::ipc::kAccentCapabilitySupported) != 0) {
        constexpr craybridge::windows::RgbColor light_accent{0x12, 0x34, 0x56};
        craybridge::windows::ipc::AccentResultPayload suspended{};
        if (!agent.disable_accent_start_taskbar(light_accent, suspended, error)
            || suspended.result != craybridge::windows::ipc::AccentResultCode::Success
            || suspended.applied_rgb != 0x00123456u
            || (suspended.flags
                & craybridge::windows::ipc::kAccentResultReadbackVerified) == 0
            || (suspended.flags
                & craybridge::windows::ipc::kAccentResultNotificationSent) == 0) {
            std::cerr << "Hidden custom Accent IPC failed with Win32 error "
                      << error << ".\n";
            passed = false;
        }

        if (passed) {
            bool trace_completed = false;
            for (std::uint32_t index = 0;
                 index < suspended.diagnostic_step_count
                     && index < craybridge::windows::ipc::kAccentDiagnosticStepCapacity;
                 ++index) {
                const auto& step = suspended.diagnostic_steps[index];
                if (step.stage == static_cast<std::uint32_t>(
                        craybridge::windows::ipc::AccentDiagnosticStage::OperationCompleted)
                    && step.status == static_cast<std::uint32_t>(
                        craybridge::windows::ipc::AccentDiagnosticStatus::Succeeded)) {
                    trace_completed = true;
                    break;
                }
            }
            if (suspended.diagnostic_step_count == 0
                || suspended.diagnostic_step_count
                    > craybridge::windows::ipc::kAccentDiagnosticStepCapacity
                || !trace_completed) {
                std::cerr << "Accent operation trace did not survive Agent IPC.\\n";
                passed = false;
            }
        }

        // The desired RGB and hidden Start/taskbar visibility must survive an
        // Agent helper restart, then the original system Accent must restore.
        if (passed) {
            agent.stop();
            if (!agent.start(helper, journal, error)) {
                std::cerr << "Hidden Accent replay after helper restart failed with Win32 error "
                          << error << ".\n";
                passed = false;
            }
        }
        if (passed && !agent.restore_accent(restore, error)) {
            std::cerr << "Hidden custom Accent restore IPC failed with Win32 error "
                      << error << ".\n";
            passed = false;
        }
    }

    craybridge::windows::ipc::AppearanceCapabilitiesPayload appearance_capabilities{};
    if (passed && !agent.query_appearance_capabilities(appearance_capabilities, error)) {
        std::cerr << "Appearance capabilities IPC failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }

    craybridge::windows::ipc::AppearanceStatusPayload appearance_status{};
    if (passed && !agent.query_appearance_status(appearance_status, error)) {
        std::cerr << "Appearance status IPC failed with Win32 error "
                  << error << ".\\n";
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

    // Accent is foreground-scoped. A request received while foobar2000 is
    // behind another application is cached, not applied to Windows yet.
    craybridge::windows::ipc::AccentResultPayload deferred{};
    if (passed && !agent.apply_accent({0x12, 0x34, 0x56}, deferred, error)) {
        std::cerr << "Deferred Accent request failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }
    if (passed && (deferred.flags
            & craybridge::windows::ipc::kAccentResultDeferredByFocus) == 0) {
        std::cerr << "Background Accent request was not deferred.\\n";
        passed = false;
    }
    if (passed && !agent.set_foreground_active(true, error)) {
        std::cerr << "Foreground Accent apply failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }
    if (passed && !agent.set_foreground_active(false, error)) {
        std::cerr << "Background Accent restore failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }
    if (passed && !agent.set_foreground_active(true, error)) {
        std::cerr << "Foreground Accent reapply failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }

    // Preserve the desired system appearance across a helper restart.
    if (passed && !agent.apply_taskbar_tint(0x345678, 128, taskbar_status, error)) {
        std::cerr << "Taskbar Tint apply IPC failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }

    // Keep both desired-state entries through stop/start to exercise replay.
    agent.stop();
    if (agent.connected()) {
        std::cerr << "AgentProcess remained connected after stop.\\n";
        passed = false;
    }
    if (passed && !agent.start(helper, journal, error)) {
        std::cerr << "AgentProcess restart/replay failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }
    if (passed && !agent.ping(error)) {
        std::cerr << "Agent IPC ping after replay failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }
    if (passed && !agent.query_taskbar_status(taskbar_status, error)) {
        std::cerr << "Taskbar status after replay failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }

    if (passed && !agent.restore_accent(restore, error)) {
        std::cerr << "Final Accent restore IPC failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }
    if (passed && !agent.restore_taskbar_tint(taskbar_restore, error)) {
        std::cerr << "Final Taskbar restore IPC failed with Win32 error "
                  << error << ".\\n";
        passed = false;
    }

    agent.stop();
    if (agent.connected()) {
        std::cerr << "AgentProcess remained connected after final stop.\\n";
        passed = false;
    }
    return passed;
}
