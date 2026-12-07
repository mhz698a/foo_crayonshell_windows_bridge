#include "service_descriptor.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <bcrypt.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace craybridge::windows {
namespace {

constexpr wchar_t kDirectoryName[] = L"foo_crayonshell_windows_bridge";
constexpr wchar_t kDescriptorName[] = L"service.json";
constexpr std::uint64_t kLifetimeMs = 24ULL * 60ULL * 60ULL * 1000ULL;
constexpr std::uint64_t kWindowsEpochTicks = 116444736000000000ULL;
constexpr DWORD kMaximumDescriptorBytes = 8192;

std::string base64url_encode(const unsigned char* bytes, std::size_t size) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string encoded;
    encoded.reserve((size * 4 + 2) / 3);
    for (std::size_t offset = 0; offset < size; offset += 3) {
        const std::size_t remaining = size - offset;
        const std::uint32_t a = bytes[offset];
        const std::uint32_t b = remaining > 1 ? bytes[offset + 1] : 0;
        const std::uint32_t c = remaining > 2 ? bytes[offset + 2] : 0;
        const std::uint32_t value = (a << 16) | (b << 8) | c;
        encoded.push_back(alphabet[(value >> 18) & 0x3f]);
        encoded.push_back(alphabet[(value >> 12) & 0x3f]);
        if (remaining > 1) encoded.push_back(alphabet[(value >> 6) & 0x3f]);
        if (remaining > 2) encoded.push_back(alphabet[value & 0x3f]);
    }
    return encoded;
}

bool generate_id(std::string& output, unsigned long& error_code) noexcept {
    std::array<unsigned char, 32> bytes{};
    const NTSTATUS status = ::BCryptGenRandom(
        nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status != 0) {
        error_code = static_cast<unsigned long>(status);
        return false;
    }
    try {
        output = base64url_encode(bytes.data(), bytes.size());
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool valid_token(std::string_view value) noexcept {
    if (value.size() != 43) return false;
    for (const unsigned char ch : value) {
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')
            || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) return false;
    }
    return true;
}

std::uint64_t unix_time_ms() noexcept {
    FILETIME now{};
    ::GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER ticks{};
    ticks.LowPart = now.dwLowDateTime;
    ticks.HighPart = now.dwHighDateTime;
    if (ticks.QuadPart < kWindowsEpochTicks) return 0;
    return (ticks.QuadPart - kWindowsEpochTicks) / 10000ULL;
}

bool make_user_security_descriptor(
    PSECURITY_DESCRIPTOR& descriptor,
    unsigned long& error_code) noexcept {
    descriptor = nullptr;
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) {
        error_code = ::GetLastError();
        return false;
    }

    DWORD required = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &required);
    if (required == 0) {
        error_code = ::GetLastError();
        ::CloseHandle(token);
        return false;
    }

    std::vector<std::byte> storage;
    try {
        storage.resize(required);
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        ::CloseHandle(token);
        return false;
    }

    if (!::GetTokenInformation(token, TokenUser, storage.data(), required, &required)) {
        error_code = ::GetLastError();
        ::CloseHandle(token);
        return false;
    }
    ::CloseHandle(token);

    const auto* user = reinterpret_cast<const TOKEN_USER*>(storage.data());
    LPWSTR sid = nullptr;
    if (!::ConvertSidToStringSidW(user->User.Sid, &sid)) {
        error_code = ::GetLastError();
        return false;
    }

    std::wstring sddl;
    try {
        sddl = L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;";
        sddl += sid;
        sddl += L")";
    } catch (...) {
        ::LocalFree(sid);
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    ::LocalFree(sid);

    if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        error_code = ::GetLastError();
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool directory_is_safe(const std::filesystem::path& path) noexcept {
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES
        && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
        && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool write_all(HANDLE file, std::string_view content,
               unsigned long& error_code) noexcept {
    std::size_t offset = 0;
    while (offset < content.size()) {
        const DWORD amount = static_cast<DWORD>((std::min)(
            content.size() - offset,
            static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD written = 0;
        if (!::WriteFile(file, content.data() + offset, amount, &written, nullptr)
            || written == 0) {
            error_code = ::GetLastError();
            if (error_code == ERROR_SUCCESS) error_code = ERROR_WRITE_FAULT;
            return false;
        }
        offset += written;
    }
    if (!::FlushFileBuffers(file)) {
        error_code = ::GetLastError();
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool read_owned_descriptor(
    const std::filesystem::path& path,
    std::string& content) noexcept {
    HANDLE file = ::CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER size{};
    const bool safe = ::GetFileInformationByHandle(file, &info)
        && (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0
        && ::GetFileSizeEx(file, &size)
        && size.QuadPart >= 0
        && size.QuadPart <= static_cast<LONGLONG>(kMaximumDescriptorBytes);
    if (!safe) {
        ::CloseHandle(file);
        return false;
    }

    try {
        content.resize(static_cast<std::size_t>(size.QuadPart));
    } catch (...) {
        ::CloseHandle(file);
        return false;
    }

    std::size_t offset = 0;
    while (offset < content.size()) {
        DWORD received = 0;
        const DWORD amount = static_cast<DWORD>((std::min)(
            content.size() - offset,
            static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        if (!::ReadFile(file, content.data() + offset, amount, &received, nullptr)
            || received == 0) {
            content.clear();
            ::CloseHandle(file);
            return false;
        }
        offset += received;
    }
    ::CloseHandle(file);
    return true;
}

} // namespace

ServiceDescriptor::ServiceDescriptor(std::filesystem::path profile_root)
    : profile_root_(std::move(profile_root)),
      directory_(profile_root_ / kDirectoryName),
      descriptor_path_(directory_ / kDescriptorName) {}

bool ServiceDescriptor::publish(
    std::uint16_t port,
    std::string_view bearer_token,
    unsigned long& error_code) noexcept {
    if (port == 0 || !valid_token(bearer_token)) {
        error_code = ERROR_INVALID_PARAMETER;
        return false;
    }

    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!make_user_security_descriptor(descriptor, error_code)) return false;
    const auto free_descriptor = [&descriptor] {
        if (descriptor) {
            ::LocalFree(descriptor);
            descriptor = nullptr;
        }
    };

    try {
        if (!directory_is_safe(profile_root_)) {
            error_code = ERROR_PATH_NOT_FOUND;
            free_descriptor();
            return false;
        }

        SECURITY_ATTRIBUTES security{};
        security.nLength = sizeof(security);
        security.lpSecurityDescriptor = descriptor;
        security.bInheritHandle = FALSE;

        if (!::CreateDirectoryW(directory_.c_str(), &security)) {
            error_code = ::GetLastError();
            if (error_code != ERROR_ALREADY_EXISTS || !directory_is_safe(directory_)) {
                free_descriptor();
                return false;
            }
        }

        if (!::SetFileSecurityW(
                directory_.c_str(),
                DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                descriptor)) {
            error_code = ::GetLastError();
            free_descriptor();
            return false;
        }

        if (instance_id_.empty() && !generate_id(instance_id_, error_code)) {
            free_descriptor();
            return false;
        }

        const auto now = unix_time_ms();
        if (now == 0) {
            error_code = ERROR_INVALID_TIME;
            free_descriptor();
            return false;
        }
        const auto expires = now + kLifetimeMs;
        const std::string json =
            "{\"success\":true,\"service\":\"crayonshell-windows\","
            "\"protocolVersion\":1,\"pid\":" + std::to_string(::GetCurrentProcessId())
            + ",\"baseUrl\":\"http://127.0.0.1:" + std::to_string(port)
            + "\",\"token\":\"" + std::string(bearer_token)
            + "\",\"instanceId\":\"" + instance_id_
            + "\",\"expiresAt\":" + std::to_string(expires) + "}";

        const std::wstring temporary_name =
            std::wstring(kDescriptorName) + L"."
            + std::wstring(instance_id_.begin(), instance_id_.end()) + L".tmp";
        const auto temporary_path = directory_ / temporary_name;
        HANDLE file = ::CreateFileW(
            temporary_path.c_str(), GENERIC_WRITE, 0, &security, CREATE_NEW,
            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_WRITE_THROUGH, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            error_code = ::GetLastError();
            free_descriptor();
            return false;
        }

        const bool wrote = write_all(file, json, error_code);
        ::CloseHandle(file);
        if (!wrote) {
            ::DeleteFileW(temporary_path.c_str());
            free_descriptor();
            return false;
        }

        if (!::MoveFileExW(
                temporary_path.c_str(), descriptor_path_.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            error_code = ::GetLastError();
            ::DeleteFileW(temporary_path.c_str());
            free_descriptor();
            return false;
        }

        free_descriptor();
        error_code = ERROR_SUCCESS;
        return true;
    } catch (...) {
        free_descriptor();
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
}

void ServiceDescriptor::remove_if_owned() noexcept {
    if (instance_id_.empty() || descriptor_path_.empty()) return;
    std::string content;
    if (!read_owned_descriptor(descriptor_path_, content)) return;

    const std::string owned_marker = "\"instanceId\":\"" + instance_id_ + "\"";
    if (content.find(owned_marker) != std::string::npos) {
        (void)::DeleteFileW(descriptor_path_.c_str());
    }
}

const std::filesystem::path& ServiceDescriptor::path() const noexcept {
    return descriptor_path_;
}

} // namespace craybridge::windows
