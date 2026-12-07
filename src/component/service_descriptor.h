#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace craybridge::windows {

class ServiceDescriptor final {
public:
    explicit ServiceDescriptor(std::filesystem::path profile_root);

    ServiceDescriptor(const ServiceDescriptor&) = delete;
    ServiceDescriptor& operator=(const ServiceDescriptor&) = delete;

    [[nodiscard]] bool publish(
        std::uint16_t port,
        std::string_view bearer_token,
        unsigned long& error_code) noexcept;

    void remove_if_owned() noexcept;

    [[nodiscard]] const std::filesystem::path& path() const noexcept;

private:
    std::filesystem::path profile_root_;
    std::filesystem::path directory_;
    std::filesystem::path descriptor_path_;
    std::string instance_id_;
};

} // namespace craybridge::windows
