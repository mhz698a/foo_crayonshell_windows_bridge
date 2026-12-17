#include "windows_accent_engine.h"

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
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace craybridge::windows {
namespace {

constexpr std::uint32_t kJournalMagic = 0x4A425743u; // "CWBJ".
constexpr std::uint16_t kJournalVersion = 1;
constexpr std::size_t kMaximumJournalBytes = 1024 * 1024;
constexpr std::size_t kMaximumRegistryValueBytes = 64 * 1024;
#pragma pack(push, 1)
struct JournalDiskHeader {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t header_size;
    std::uint32_t flags;
    std::uint32_t entry_count;
    std::uint32_t payload_size;
    std::uint32_t checksum;
};

struct JournalDiskEntry {
    std::uint16_t key_chars;
    std::uint16_t name_chars;
    std::uint32_t original_type;
    std::uint32_t original_size;
    std::uint32_t expected_type;
    std::uint32_t expected_size;
    std::uint8_t original_exists;
    std::uint8_t expected_exists;
    std::uint16_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(wchar_t) == 2);
static_assert(sizeof(JournalDiskHeader) == 24);
static_assert(sizeof(JournalDiskEntry) == 24);

struct AllowedTarget {
    const wchar_t* key;
    const wchar_t* name;
};

constexpr std::size_t kLegacyTargetCount = 6;
constexpr std::size_t kPreviousTargetCount = 7;
constexpr std::size_t kAccentOnlyTargetCount = 8;
constexpr std::array<AllowedTarget, 10> kAllowedTargets{{
    {L"Software\\Microsoft\\Windows\\DWM", L"AccentColor"},
    {L"Software\\Microsoft\\Windows\\DWM", L"ColorizationColor"},
    {L"Software\\Microsoft\\Windows\\DWM", L"ColorizationAfterglow"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"AccentColorMenu"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"StartColorMenu"},
    {L"Control Panel\\Desktop", L"AutoColorization"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"ColorPrevalence"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"AccentPalette"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme"}
}};

bool allowed_target(const RecoveryJournalEntry& entry) noexcept {
    return std::any_of(kAllowedTargets.begin(), kAllowedTargets.end(),
        [&entry](const AllowedTarget& target) {
            return entry.key_path == target.key && entry.value_name == target.name;
        });
}

bool valid_value(const RegistryValue& value) noexcept {
    if (value.data.size() > kMaximumRegistryValueBytes) return false;
    if (!value.exists) return value.type == REG_NONE && value.data.empty();
    return true;
}

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) noexcept {
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}

template <typename T>
bool append(std::vector<std::uint8_t>& output, const T& value) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
    output.insert(output.end(), bytes, bytes + sizeof(T));
    return true;
}

bool append_bytes(
    std::vector<std::uint8_t>& output,
    const void* data,
    std::size_t size) {
    if (size == 0) return true;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    output.insert(output.end(), bytes, bytes + size);
    return true;
}

template <typename T>
bool take(
    const std::vector<std::uint8_t>& input,
    std::size_t& offset,
    T& value) noexcept {
    if (offset > input.size() || input.size() - offset < sizeof(T)) return false;
    std::memcpy(&value, input.data() + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

bool take_bytes(
    const std::vector<std::uint8_t>& input,
    std::size_t& offset,
    void* destination,
    std::size_t size) noexcept {
    if (offset > input.size() || input.size() - offset < size) return false;
    if (size != 0) std::memcpy(destination, input.data() + offset, size);
    offset += size;
    return true;
}

bool serialize(
    const RecoveryJournalData& input,
    std::vector<std::uint8_t>& output,
    DWORD& error_code) noexcept {
    const auto entry_count = input.accent_entries.size();
    if (!input.accent_active
        || (entry_count != kLegacyTargetCount
            && entry_count != kPreviousTargetCount
            && entry_count != kAccentOnlyTargetCount
            && entry_count != kAllowedTargets.size())) {
        error_code = ERROR_INVALID_DATA;
        return false;
    }

    try {
        std::vector<std::uint8_t> payload;
        payload.reserve(4096);
        for (const auto& entry : input.accent_entries) {
            if (!allowed_target(entry)
                || entry.key_path.size() > 256
                || entry.value_name.empty()
                || entry.value_name.size() > 128
                || !valid_value(entry.original)
                || !valid_value(entry.expected)
                || !entry.expected.exists) {
                error_code = ERROR_INVALID_DATA;
                return false;
            }
            const bool palette_entry = entry.key_path
                    == L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent"
                && entry.value_name == L"AccentPalette";
            const bool expected_valid = palette_entry
                ? entry.expected.type == REG_BINARY && entry.expected.data.size() == 32
                : entry.expected.type == REG_DWORD
                    && entry.expected.data.size() == sizeof(std::uint32_t);
            if (!expected_valid) {
                error_code = ERROR_INVALID_DATA;
                return false;
            }

            JournalDiskEntry disk{};
            disk.key_chars = static_cast<std::uint16_t>(entry.key_path.size());
            disk.name_chars = static_cast<std::uint16_t>(entry.value_name.size());
            disk.original_type = entry.original.type;
            disk.original_size = static_cast<std::uint32_t>(entry.original.data.size());
            disk.expected_type = entry.expected.type;
            disk.expected_size = static_cast<std::uint32_t>(entry.expected.data.size());
            disk.original_exists = entry.original.exists ? 1 : 0;
            disk.expected_exists = entry.expected.exists ? 1 : 0;
            append(payload, disk);
            append_bytes(payload, entry.key_path.data(), entry.key_path.size() * sizeof(wchar_t));
            append_bytes(payload, entry.value_name.data(), entry.value_name.size() * sizeof(wchar_t));
            append_bytes(payload, entry.original.data.data(), entry.original.data.size());
            append_bytes(payload, entry.expected.data.data(), entry.expected.data.size());
        }

        for (std::size_t i = 0; i < entry_count; ++i) {
            const auto& target = kAllowedTargets[i];
            const auto matches = std::count_if(
                input.accent_entries.begin(), input.accent_entries.end(),
                [&target](const RecoveryJournalEntry& entry) {
                    return entry.key_path == target.key && entry.value_name == target.name;
                });
            if (matches != 1) {
                error_code = ERROR_INVALID_DATA;
                return false;
            }
        }

        if (payload.size() > kMaximumJournalBytes - sizeof(JournalDiskHeader)) {
            error_code = ERROR_FILE_TOO_LARGE;
            return false;
        }

        JournalDiskHeader header{};
        header.magic = kJournalMagic;
        header.version = kJournalVersion;
        header.header_size = sizeof(JournalDiskHeader);
        header.flags = 1u;
        header.entry_count = static_cast<std::uint32_t>(input.accent_entries.size());
        header.payload_size = static_cast<std::uint32_t>(payload.size());
        header.checksum = crc32(payload.data(), payload.size());

        output.clear();
        output.reserve(sizeof(header) + payload.size());
        append(output, header);
        append_bytes(output, payload.data(), payload.size());
        error_code = ERROR_SUCCESS;
        return true;
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
}

bool deserialize(
    const std::vector<std::uint8_t>& input,
    RecoveryJournalData& output,
    DWORD& error_code) noexcept {
    output = {};
    if (input.size() < sizeof(JournalDiskHeader)
        || input.size() > kMaximumJournalBytes) {
        error_code = ERROR_INVALID_DATA;
        return false;
    }

    JournalDiskHeader header{};
    std::memcpy(&header, input.data(), sizeof(header));
    if (header.magic != kJournalMagic
        || header.version != kJournalVersion
        || header.header_size != sizeof(JournalDiskHeader)
        || header.flags != 1u
        || (header.entry_count != kLegacyTargetCount
            && header.entry_count != kPreviousTargetCount
            && header.entry_count != kAccentOnlyTargetCount
            && header.entry_count != kAllowedTargets.size())
        || header.payload_size != input.size() - sizeof(JournalDiskHeader)) {
        error_code = ERROR_INVALID_DATA;
        return false;
    }

    const auto* payload = input.data() + sizeof(JournalDiskHeader);
    if (crc32(payload, header.payload_size) != header.checksum) {
        error_code = ERROR_CRC;
        return false;
    }

    try {
        std::vector<std::uint8_t> payload_copy(payload, payload + header.payload_size);
        std::size_t offset = 0;
        output.accent_entries.reserve(header.entry_count);
        for (std::uint32_t i = 0; i < header.entry_count; ++i) {
            JournalDiskEntry disk{};
            if (!take(payload_copy, offset, disk)
                || disk.key_chars == 0 || disk.key_chars > 256
                || disk.name_chars == 0 || disk.name_chars > 128
                || disk.original_exists > 1 || disk.expected_exists != 1
                || disk.reserved != 0
                || disk.original_size > kMaximumRegistryValueBytes
                || disk.expected_size > kMaximumRegistryValueBytes) {
                error_code = ERROR_INVALID_DATA;
                return false;
            }

            RecoveryJournalEntry entry;
            entry.key_path.resize(disk.key_chars);
            entry.value_name.resize(disk.name_chars);
            if (!take_bytes(payload_copy, offset, entry.key_path.data(),
                    entry.key_path.size() * sizeof(wchar_t))
                || !take_bytes(payload_copy, offset, entry.value_name.data(),
                    entry.value_name.size() * sizeof(wchar_t))) {
                error_code = ERROR_INVALID_DATA;
                return false;
            }

            entry.original.exists = disk.original_exists != 0;
            entry.original.type = disk.original_type;
            entry.original.data.resize(disk.original_size);
            entry.expected.exists = true;
            entry.expected.type = disk.expected_type;
            entry.expected.data.resize(disk.expected_size);
            if (!take_bytes(payload_copy, offset, entry.original.data.data(),
                    entry.original.data.size())
                || !take_bytes(payload_copy, offset, entry.expected.data.data(),
                    entry.expected.data.size())
                || !valid_value(entry.original)
                || !allowed_target(entry)) {
                error_code = ERROR_INVALID_DATA;
                return false;
            }
            const bool palette_entry = entry.key_path
                    == L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent"
                && entry.value_name == L"AccentPalette";
            const bool expected_valid = palette_entry
                ? entry.expected.type == REG_BINARY && entry.expected.data.size() == 32
                : entry.expected.type == REG_DWORD
                    && entry.expected.data.size() == sizeof(std::uint32_t);
            if (!expected_valid) {
                error_code = ERROR_INVALID_DATA;
                return false;
            }

            output.accent_entries.push_back(std::move(entry));
        }

        if (offset != payload_copy.size()) {
            error_code = ERROR_INVALID_DATA;
            output = {};
            return false;
        }

        for (std::size_t i = 0; i < header.entry_count; ++i) {
            const auto matches = std::count_if(
                output.accent_entries.begin(), output.accent_entries.end(),
                [i](const RecoveryJournalEntry& entry) {
                    return entry.key_path == kAllowedTargets[i].key
                        && entry.value_name == kAllowedTargets[i].name;
                });
            if (matches != 1) {
                error_code = ERROR_INVALID_DATA;
                output = {};
                return false;
            }
        }

        output.accent_active = true;
        error_code = ERROR_SUCCESS;
        return true;
    } catch (...) {
        output = {};
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
}

bool current_user_security(
    PSECURITY_DESCRIPTOR& output,
    DWORD& error_code) noexcept {
    output = nullptr;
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
        ::CloseHandle(token);
        error_code = ERROR_NOT_ENOUGH_MEMORY;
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
        sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;";
        sddl += sid;
        sddl += L")";
    } catch (...) {
        ::LocalFree(sid);
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    ::LocalFree(sid);

    if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &output, nullptr)) {
        error_code = ::GetLastError();
        return false;
    }

    error_code = ERROR_SUCCESS;
    return true;
}

bool reject_reparse_or_missing_parent(
    const std::filesystem::path& file_path,
    DWORD& error_code) noexcept {
    const auto directory = file_path.parent_path();
    const auto profile_root = directory.parent_path();
    const DWORD profile_attributes = ::GetFileAttributesW(profile_root.c_str());
    const DWORD parent_attributes = ::GetFileAttributesW(directory.c_str());
    if (profile_attributes == INVALID_FILE_ATTRIBUTES
        || !(profile_attributes & FILE_ATTRIBUTE_DIRECTORY)
        || (profile_attributes & FILE_ATTRIBUTE_REPARSE_POINT)
        || parent_attributes == INVALID_FILE_ATTRIBUTES
        || !(parent_attributes & FILE_ATTRIBUTE_DIRECTORY)
        || (parent_attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        error_code = ERROR_ACCESS_DENIED;
        return false;
    }

    const DWORD file_attributes = ::GetFileAttributesW(file_path.c_str());
    if (file_attributes != INVALID_FILE_ATTRIBUTES
        && (file_attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        error_code = ERROR_ACCESS_DENIED;
        return false;
    }
    if (file_attributes == INVALID_FILE_ATTRIBUTES
        && ::GetLastError() != ERROR_FILE_NOT_FOUND
        && ::GetLastError() != ERROR_PATH_NOT_FOUND) {
        error_code = ::GetLastError();
        return false;
    }

    error_code = ERROR_SUCCESS;
    return true;
}

bool write_all(HANDLE file, const std::uint8_t* bytes, std::size_t size,
               DWORD& error_code) noexcept {
    std::size_t offset = 0;
    while (offset < size) {
        const DWORD chunk = static_cast<DWORD>((std::min)(
            size - offset, static_cast<std::size_t>(64 * 1024)));
        DWORD written = 0;
        if (!::WriteFile(file, bytes + offset, chunk, &written, nullptr)) {
            error_code = ::GetLastError();
            return false;
        }
        if (written == 0) {
            error_code = ERROR_WRITE_FAULT;
            return false;
        }
        offset += written;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

} // namespace

WindowsRecoveryJournalStore::WindowsRecoveryJournalStore(
    std::filesystem::path file_path) noexcept
    : file_path_(std::move(file_path)) {}

std::filesystem::path default_recovery_journal_path(
    const std::filesystem::path& profile_root) {
    return profile_root / L"foo_crayonshell_windows_bridge" / L"recovery.bin";
}

bool WindowsRecoveryJournalStore::ensure_secure_directory(
    DWORD& error_code) noexcept {
    if (file_path_.empty()) {
        error_code = ERROR_INVALID_NAME;
        return false;
    }

    try {
        const auto directory = file_path_.parent_path();
        const auto profile_root = directory.parent_path();
        const DWORD profile_attributes = ::GetFileAttributesW(profile_root.c_str());
        if (profile_attributes == INVALID_FILE_ATTRIBUTES
            || !(profile_attributes & FILE_ATTRIBUTE_DIRECTORY)
            || (profile_attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            error_code = profile_attributes == INVALID_FILE_ATTRIBUTES
                ? ::GetLastError() : ERROR_ACCESS_DENIED;
            return false;
        }

        std::error_code filesystem_error;
        std::filesystem::create_directory(directory, filesystem_error);
        if (filesystem_error && filesystem_error != std::errc::file_exists) {
            error_code = static_cast<DWORD>(filesystem_error.value());
            return false;
        }

        const DWORD attributes = ::GetFileAttributesW(directory.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES
            || !(attributes & FILE_ATTRIBUTE_DIRECTORY)
            || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            error_code = attributes == INVALID_FILE_ATTRIBUTES
                ? ::GetLastError() : ERROR_ACCESS_DENIED;
            return false;
        }

        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!current_user_security(descriptor, error_code)) return false;
        const BOOL secured = ::SetFileSecurityW(
            directory.c_str(),
            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
            descriptor);
        const DWORD security_error = secured ? ERROR_SUCCESS : ::GetLastError();
        ::LocalFree(descriptor);
        if (!secured) {
            error_code = security_error;
            return false;
        }
        error_code = ERROR_SUCCESS;
        return true;
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
}

bool WindowsRecoveryJournalStore::load(
    RecoveryJournalData& output,
    DWORD& error_code) noexcept {
    output = {};
    if (file_path_.empty()) {
        error_code = ERROR_INVALID_NAME;
        return false;
    }

    const DWORD attributes = ::GetFileAttributesW(file_path_.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = ::GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            error_code = ERROR_SUCCESS;
            return true;
        }
        error_code = error;
        return false;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY)
        || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        error_code = ERROR_ACCESS_DENIED;
        return false;
    }
    if (!reject_reparse_or_missing_parent(file_path_, error_code)) return false;

    HANDLE file = ::CreateFileW(
        file_path_.c_str(), GENERIC_READ | READ_CONTROL,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error_code = ::GetLastError();
        return false;
    }

    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER size{};
    const bool metadata_ok = ::GetFileInformationByHandle(file, &info)
        && ::GetFileSizeEx(file, &size);
    if (!metadata_ok || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        || size.QuadPart < static_cast<LONGLONG>(sizeof(JournalDiskHeader))
        || size.QuadPart > static_cast<LONGLONG>(kMaximumJournalBytes)) {
        error_code = metadata_ok ? ERROR_INVALID_DATA : ::GetLastError();
        ::CloseHandle(file);
        return false;
    }

    std::vector<std::uint8_t> bytes;
    try {
        bytes.resize(static_cast<std::size_t>(size.QuadPart));
    } catch (...) {
        ::CloseHandle(file);
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>((std::min)(
            bytes.size() - offset, static_cast<std::size_t>(64 * 1024)));
        DWORD received = 0;
        if (!::ReadFile(file, bytes.data() + offset, chunk, &received, nullptr)
            || received == 0) {
            error_code = received == 0 ? ERROR_HANDLE_EOF : ::GetLastError();
            ::CloseHandle(file);
            return false;
        }
        offset += received;
    }
    ::CloseHandle(file);

    return deserialize(bytes, output, error_code);
}

bool WindowsRecoveryJournalStore::save(
    const RecoveryJournalData& input,
    DWORD& error_code) noexcept {
    if (!input.accent_active) return clear(error_code);
    if (!ensure_secure_directory(error_code)) return false;
    if (!reject_reparse_or_missing_parent(file_path_, error_code)) return false;

    std::vector<std::uint8_t> bytes;
    if (!serialize(input, bytes, error_code)) return false;

    std::array<std::uint8_t, 16> random{};
    const NTSTATUS random_status = ::BCryptGenRandom(
        nullptr, random.data(), static_cast<ULONG>(random.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (random_status != 0) {
        error_code = static_cast<DWORD>(random_status);
        return false;
    }

    constexpr wchar_t digits[] = L"0123456789abcdef";
    std::wstring suffix;
    try {
        suffix.reserve(random.size() * 2);
        for (const auto byte : random) {
            suffix.push_back(digits[(byte >> 4) & 0x0f]);
            suffix.push_back(digits[byte & 0x0f]);
        }
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    std::filesystem::path temporary;
    try {
        temporary = file_path_;
        temporary += L".tmp-" + suffix;
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!current_user_security(descriptor, error_code)) return false;
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.lpSecurityDescriptor = descriptor;
    security.bInheritHandle = FALSE;

    HANDLE file = ::CreateFileW(
        temporary.c_str(), GENERIC_WRITE, 0, &security, CREATE_NEW,
        FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_WRITE_THROUGH, nullptr);
    const DWORD create_error = file == INVALID_HANDLE_VALUE
        ? ::GetLastError() : ERROR_SUCCESS;
    ::LocalFree(descriptor);
    if (file == INVALID_HANDLE_VALUE) {
        error_code = create_error;
        return false;
    }

    const bool written = write_all(file, bytes.data(), bytes.size(), error_code)
        && ::FlushFileBuffers(file);
    if (!written && error_code == ERROR_SUCCESS) error_code = ::GetLastError();
    const DWORD flush_or_write_error = error_code;
    ::CloseHandle(file);

    if (!written) {
        ::DeleteFileW(temporary.c_str());
        error_code = flush_or_write_error;
        return false;
    }

    if (!::MoveFileExW(
            temporary.c_str(), file_path_.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error_code = ::GetLastError();
        ::DeleteFileW(temporary.c_str());
        return false;
    }

    error_code = ERROR_SUCCESS;
    return true;
}

bool WindowsRecoveryJournalStore::clear(DWORD& error_code) noexcept {
    if (file_path_.empty()) {
        error_code = ERROR_INVALID_NAME;
        return false;
    }

    const DWORD attributes = ::GetFileAttributesW(file_path_.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = ::GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            error_code = ERROR_SUCCESS;
            return true;
        }
        error_code = error;
        return false;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY)
        || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        error_code = ERROR_ACCESS_DENIED;
        return false;
    }
    if (!reject_reparse_or_missing_parent(file_path_, error_code)) return false;
    if (!::DeleteFileW(file_path_.c_str())) {
        error_code = ::GetLastError();
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

} // namespace craybridge::windows
