#pragma once

#include "../shared/agent_ipc_protocol.h"

#include <Windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

namespace craybridge::windows {

class TaskbarTintEngine final {
public:
    TaskbarTintEngine() = default;
    ~TaskbarTintEngine();

    TaskbarTintEngine(const TaskbarTintEngine&) = delete;
    TaskbarTintEngine& operator=(const TaskbarTintEngine&) = delete;

    [[nodiscard]] bool start(
        const std::filesystem::path& tap_dll,
        unsigned long& error_code) noexcept;
    void stop() noexcept;

    [[nodiscard]] ipc::TaskbarCapabilitiesPayload capabilities() noexcept;
    [[nodiscard]] ipc::TaskbarStatusPayload status() const noexcept;
    [[nodiscard]] ipc::TaskbarStatusPayload apply(
        std::uint32_t rgb, std::uint32_t alpha) noexcept;
    [[nodiscard]] ipc::TaskbarStatusPayload restore() noexcept;

private:
    struct ExplorerTarget {
        HWND taskbar = nullptr;
        DWORD thread_id = 0;
        DWORD process_id = 0;
        std::wstring image_path;
    };

    void worker_loop() noexcept;
    [[nodiscard]] bool find_explorer(ExplorerTarget& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool external_translucent_tb_running() noexcept;
    [[nodiscard]] bool connect_to_explorer(
        const ExplorerTarget& target,
        std::uint32_t expected_job_id,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool send_command(
        ipc::MessageType type,
        const ipc::TaskbarApplyPayload* request,
        ipc::TaskbarStatusPayload& response,
        unsigned long& error_code) noexcept;
    void disconnect_explorer(bool restore_taskbar) noexcept;
    void publish_state(
        ipc::TaskbarTintState state,
        unsigned long error_code = ERROR_SUCCESS,
        DWORD taskbar_count = 0) noexcept;

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::thread worker_;
    std::filesystem::path tap_dll_path_;
    bool started_ = false;
    bool stopping_ = false;
    bool desired_active_ = false;
    std::uint32_t desired_rgb_ = 0;
    std::uint32_t desired_alpha_ = 255;
    std::uint32_t desired_job_id_ = 0;
    std::uint32_t applied_job_id_ = 0;
    ipc::TaskbarStatusPayload status_{};

    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE explorer_process_ = nullptr;
    HHOOK hook_ = nullptr;
    HMODULE tap_module_ = nullptr;
    std::filesystem::path injected_dll_path_;
    DWORD connected_explorer_pid_ = 0;
    DWORD unsupported_explorer_pid_ = 0;
    std::uint32_t unsupported_job_id_ = 0;
    DWORD failed_explorer_pid_ = 0;
    std::uint32_t failed_job_id_ = 0;
};

} // namespace craybridge::windows
