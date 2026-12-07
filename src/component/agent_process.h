#pragma once

#include <Windows.h>

#include <filesystem>
#include <mutex>
#include <string>

namespace craybridge::windows {

class AgentProcess final {
public:
    AgentProcess() = default;
    ~AgentProcess();

    AgentProcess(const AgentProcess&) = delete;
    AgentProcess& operator=(const AgentProcess&) = delete;

    [[nodiscard]] bool start(
        const std::filesystem::path& executable,
        unsigned long& error_code) noexcept;

    [[nodiscard]] bool ping(unsigned long& error_code) noexcept;
    void stop() noexcept;

    [[nodiscard]] bool connected() const noexcept;
    [[nodiscard]] DWORD process_id() const noexcept;

private:
    [[nodiscard]] bool exchange_locked(
        unsigned short request_type,
        unsigned short expected_response_type,
        unsigned long& error_code) noexcept;

    void stop_locked() noexcept;

    mutable std::mutex mutex_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE process_ = nullptr;
    DWORD process_id_ = 0;
};

} // namespace craybridge::windows
