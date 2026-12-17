#include "windows_appearance_engine.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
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

constexpr wchar_t kPersonalizeKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
constexpr wchar_t kAppsLightValue[] = L"AppsUseLightTheme";
constexpr wchar_t kSystemLightValue[] = L"SystemUsesLightTheme";
constexpr std::array<const wchar_t*, 2> kAppearanceValues{
    kAppsLightValue, kSystemLightValue
};

constexpr std::uint32_t kJournalMagic = 0x4A415743u; // "CWAJ".
constexpr std::uint16_t kJournalVersion = 1;
constexpr std::size_t kMaximumJournalBytes = 4096;
constexpr std::size_t kMaximumRegistryValueBytes = 64 * 1024;
constexpr std::uint32_t kJournalActive = 1u << 0;
constexpr std::uint32_t kJournalNotificationPending = 1u << 1;
constexpr std::uint16_t kEntryOriginalExists = 1u << 0;
constexpr std::uint16_t kEntryPreviousExists = 1u << 1;
constexpr std::uint16_t kEntryRestored = 1u << 2;
constexpr std::uint16_t kEntryExpectedExists = 1u << 3;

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
    std::uint16_t name_chars;
    std::uint16_t flags;
    std::uint32_t original_type;
    std::uint32_t original_size;
    std::uint32_t expected_type;
    std::uint32_t expected_size;
    std::uint32_t previous_type;
    std::uint32_t previous_size;
};
#pragma pack(pop)

static_assert(sizeof(wchar_t) == 2);
static_assert(sizeof(JournalDiskHeader) == 24);
static_assert(sizeof(JournalDiskEntry) == 28);

bool same_value(const RegistryValue& left, const RegistryValue& right) noexcept {
    return left.exists == right.exists
        && (!left.exists || (left.type == right.type && left.data == right.data));
}

bool valid_value(const RegistryValue& value) noexcept {
    if (value.data.size() > kMaximumRegistryValueBytes) return false;
    return value.exists || (value.type == REG_NONE && value.data.empty());
}

RegistryValue make_dword(std::uint32_t value) {
    RegistryValue result;
    result.exists = true;
    result.type = REG_DWORD;
    result.data.resize(sizeof(value));
    std::memcpy(result.data.data(), &value, sizeof(value));
    return result;
}

bool is_expected_dword(const RegistryValue& value) noexcept {
    return value.exists && value.type == REG_DWORD
        && value.data.size() == sizeof(std::uint32_t);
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
void append(std::vector<std::uint8_t>& output, const T& value) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
    output.insert(output.end(), bytes, bytes + sizeof(T));
}

void append_bytes(
    std::vector<std::uint8_t>& output, const void* data, std::size_t size) {
    if (size == 0) return;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    output.insert(output.end(), bytes, bytes + size);
}

template <typename T>
bool take(
    const std::vector<std::uint8_t>& input, std::size_t& offset, T& value) noexcept {
    if (offset > input.size() || input.size() - offset < sizeof(T)) return false;
    std::memcpy(&value, input.data() + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

bool take_bytes(
    const std::vector<std::uint8_t>& input, std::size_t& offset,
    void* destination, std::size_t size) noexcept {
    if (offset > input.size() || input.size() - offset < size) return false;
    if (size != 0) std::memcpy(destination, input.data() + offset, size);
    offset += size;
    return true;
}

bool valid_entry(const AppearanceRecoveryEntry& entry) noexcept {
    const bool allowed_name = std::any_of(
        kAppearanceValues.begin(), kAppearanceValues.end(),
        [&entry](const wchar_t* name) { return entry.value_name == name; });
    if (!allowed_name || !valid_value(entry.original)
        || !valid_value(entry.expected) || !valid_value(entry.previous)) {
        return false;
    }
    if (entry.restored) {
        return same_value(entry.expected, entry.original)
            && same_value(entry.previous, entry.original);
    }
    return is_expected_dword(entry.expected);
}

bool current_user_security(
    PSECURITY_DESCRIPTOR& output, DWORD& error_code) noexcept {
    output = nullptr;
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) {
        error_code = ::GetLastError();
        return false;
    }

    DWORD required = 0;
    (void)::GetTokenInformation(token, TokenUser, nullptr, 0, &required);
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

bool write_all(
    HANDLE file, const std::uint8_t* bytes, std::size_t size,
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

bool save_file_atomically(
    const std::filesystem::path& path,
    const std::vector<std::uint8_t>& bytes,
    DWORD& error_code) noexcept {
    try {
        auto temporary = path;
        temporary += L".tmp";

        const DWORD temporary_attributes = ::GetFileAttributesW(temporary.c_str());
        if (temporary_attributes != INVALID_FILE_ATTRIBUTES
            && (temporary_attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            error_code = ERROR_ACCESS_DENIED;
            return false;
        }

        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!current_user_security(descriptor, error_code)) return false;
        SECURITY_ATTRIBUTES security{};
        security.nLength = sizeof(security);
        security.lpSecurityDescriptor = descriptor;
        security.bInheritHandle = FALSE;

        HANDLE file = ::CreateFileW(
            temporary.c_str(), GENERIC_WRITE, 0, &security, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT,
            nullptr);
        const DWORD open_error = file == INVALID_HANDLE_VALUE
            ? ::GetLastError() : ERROR_SUCCESS;
        ::LocalFree(descriptor);
        if (file == INVALID_HANDLE_VALUE) {
            error_code = open_error;
            return false;
        }

        const bool written = write_all(file, bytes.data(), bytes.size(), error_code);
        if (written && !::FlushFileBuffers(file)) {
            error_code = ::GetLastError();
        }
        const bool closed = ::CloseHandle(file) != FALSE;
        if (!written || !closed || error_code != ERROR_SUCCESS) {
            if (error_code == ERROR_SUCCESS) error_code = ERROR_WRITE_FAULT;
            (void)::DeleteFileW(temporary.c_str());
            return false;
        }

        const DWORD destination_attributes = ::GetFileAttributesW(path.c_str());
        if (destination_attributes != INVALID_FILE_ATTRIBUTES
            && (destination_attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            (void)::DeleteFileW(temporary.c_str());
            error_code = ERROR_ACCESS_DENIED;
            return false;
        }

        if (!::MoveFileExW(
                temporary.c_str(), path.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            error_code = ::GetLastError();
            (void)::DeleteFileW(temporary.c_str());
            return false;
        }
        error_code = ERROR_SUCCESS;
        return true;
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
}

} // namespace

bool encode_appearance_journal(
    const AppearanceRecoveryJournalData& data,
    std::vector<std::uint8_t>& output) noexcept {
    if (!data.active || data.entries.size() != kAppearanceValues.size()) return false;

    try {
        std::vector<std::uint8_t> payload;
        payload.reserve(512);
        for (const auto& entry : data.entries) {
            if (!valid_entry(entry) || entry.value_name.size() > 128) return false;
            JournalDiskEntry disk{};
            disk.name_chars = static_cast<std::uint16_t>(entry.value_name.size());
            disk.flags = (entry.original.exists ? kEntryOriginalExists : 0)
                | (entry.previous.exists ? kEntryPreviousExists : 0)
                | (entry.restored ? kEntryRestored : 0)
                | (entry.expected.exists ? kEntryExpectedExists : 0);
            disk.original_type = entry.original.type;
            disk.original_size = static_cast<std::uint32_t>(entry.original.data.size());
            disk.expected_type = entry.expected.type;
            disk.expected_size = static_cast<std::uint32_t>(entry.expected.data.size());
            disk.previous_type = entry.previous.type;
            disk.previous_size = static_cast<std::uint32_t>(entry.previous.data.size());
            append(payload, disk);
            append_bytes(payload, entry.value_name.data(),
                entry.value_name.size() * sizeof(wchar_t));
            append_bytes(payload, entry.original.data.data(), entry.original.data.size());
            append_bytes(payload, entry.expected.data.data(), entry.expected.data.size());
            append_bytes(payload, entry.previous.data.data(), entry.previous.data.size());
        }

        for (const auto* name : kAppearanceValues) {
            const auto count = std::count_if(
                data.entries.begin(), data.entries.end(),
                [name](const AppearanceRecoveryEntry& entry) {
                    return entry.value_name == name;
                });
            if (count != 1) return false;
        }

        if (payload.size() > kMaximumJournalBytes - sizeof(JournalDiskHeader)) return false;
        JournalDiskHeader header{};
        header.magic = kJournalMagic;
        header.version = kJournalVersion;
        header.header_size = sizeof(JournalDiskHeader);
        header.flags = kJournalActive
            | (data.notification_pending ? kJournalNotificationPending : 0);
        header.entry_count = static_cast<std::uint32_t>(data.entries.size());
        header.payload_size = static_cast<std::uint32_t>(payload.size());
        header.checksum = crc32(payload.data(), payload.size());

        output.clear();
        output.reserve(sizeof(header) + payload.size());
        append(output, header);
        append_bytes(output, payload.data(), payload.size());
        return true;
    } catch (...) {
        output.clear();
        return false;
    }
}

bool decode_appearance_journal(
    const std::vector<std::uint8_t>& input,
    AppearanceRecoveryJournalData& output) noexcept {
    output = {};
    if (input.size() < sizeof(JournalDiskHeader)
        || input.size() > kMaximumJournalBytes) return false;

    JournalDiskHeader header{};
    std::memcpy(&header, input.data(), sizeof(header));
    if (header.magic != kJournalMagic || header.version != kJournalVersion
        || header.header_size != sizeof(JournalDiskHeader)
        || (header.flags & ~(kJournalActive | kJournalNotificationPending)) != 0
        || (header.flags & kJournalActive) == 0
        || header.entry_count != kAppearanceValues.size()
        || header.payload_size != input.size() - sizeof(JournalDiskHeader)) {
        return false;
    }

    const auto* payload = input.data() + sizeof(JournalDiskHeader);
    if (crc32(payload, header.payload_size) != header.checksum) return false;

    try {
        std::vector<std::uint8_t> payload_copy(
            payload, payload + header.payload_size);
        std::size_t offset = 0;
        output.entries.reserve(header.entry_count);
        for (std::uint32_t index = 0; index < header.entry_count; ++index) {
            JournalDiskEntry disk{};
            if (!take(payload_copy, offset, disk)
                || disk.name_chars == 0 || disk.name_chars > 128
                || (disk.flags & ~(kEntryOriginalExists | kEntryPreviousExists
                    | kEntryRestored | kEntryExpectedExists)) != 0
                || disk.original_size > kMaximumRegistryValueBytes
                || disk.expected_size > kMaximumRegistryValueBytes
                || disk.previous_size > kMaximumRegistryValueBytes
                || ((disk.flags & kEntryRestored) == 0
                    && disk.expected_size != sizeof(std::uint32_t))) {
                output = {};
                return false;
            }

            AppearanceRecoveryEntry entry;
            entry.value_name.resize(disk.name_chars);
            if (!take_bytes(payload_copy, offset, entry.value_name.data(),
                    entry.value_name.size() * sizeof(wchar_t))) {
                output = {};
                return false;
            }

            entry.original.exists = (disk.flags & kEntryOriginalExists) != 0;
            entry.original.type = disk.original_type;
            entry.original.data.resize(disk.original_size);
            entry.expected.exists = (disk.flags & kEntryExpectedExists) != 0;
            entry.expected.type = disk.expected_type;
            entry.expected.data.resize(disk.expected_size);
            entry.previous.exists = (disk.flags & kEntryPreviousExists) != 0;
            entry.previous.type = disk.previous_type;
            entry.previous.data.resize(disk.previous_size);
            entry.restored = (disk.flags & kEntryRestored) != 0;

            if (!take_bytes(payload_copy, offset, entry.original.data.data(),
                    entry.original.data.size())
                || !take_bytes(payload_copy, offset, entry.expected.data.data(),
                    entry.expected.data.size())
                || !take_bytes(payload_copy, offset, entry.previous.data.data(),
                    entry.previous.data.size())
                || !valid_entry(entry)) {
                output = {};
                return false;
            }
            output.entries.push_back(std::move(entry));
        }

        if (offset != payload_copy.size()) {
            output = {};
            return false;
        }
        for (const auto* name : kAppearanceValues) {
            const auto count = std::count_if(
                output.entries.begin(), output.entries.end(),
                [name](const AppearanceRecoveryEntry& entry) {
                    return entry.value_name == name;
                });
            if (count != 1) {
                output = {};
                return false;
            }
        }

        output.active = true;
        output.notification_pending =
            (header.flags & kJournalNotificationPending) != 0;
        return true;
    } catch (...) {
        output = {};
        return false;
    }
}

WindowsAppearanceJournalStore::WindowsAppearanceJournalStore(
    std::filesystem::path file_path) noexcept
    : file_path_(std::move(file_path)) {}

std::filesystem::path default_appearance_recovery_journal_path(
    const std::filesystem::path& accent_journal_path) {
    return accent_journal_path.parent_path() / L"appearance-recovery.bin";
}

bool WindowsAppearanceJournalStore::ensure_secure_directory(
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

bool WindowsAppearanceJournalStore::load(
    AppearanceRecoveryJournalData& output, DWORD& error_code) noexcept {
    output = {};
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

        const DWORD directory_attributes = ::GetFileAttributesW(directory.c_str());
        if (directory_attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = ::GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
                error_code = ERROR_SUCCESS;
                return true;
            }
            error_code = error;
            return false;
        }
        if (!(directory_attributes & FILE_ATTRIBUTE_DIRECTORY)
            || (directory_attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            error_code = ERROR_ACCESS_DENIED;
            return false;
        }
    } catch (...) {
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
        const DWORD directory_attributes = ::GetFileAttributesW(directory.c_str());
        if (directory_attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = ::GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
                error_code = ERROR_SUCCESS;
                return true;
            }
            error_code = error;
            return false;
        }
        if (!(directory_attributes & FILE_ATTRIBUTE_DIRECTORY)
            || (directory_attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            error_code = ERROR_ACCESS_DENIED;
            return false;
        }
    } catch (...) {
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
    if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
        error_code = ERROR_ACCESS_DENIED;
        return false;
    }

    HANDLE file = ::CreateFileW(
        file_path_.c_str(), GENERIC_READ | READ_CONTROL, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING,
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
    DWORD received = 0;
    const BOOL read = ::ReadFile(
        file, bytes.data(), static_cast<DWORD>(bytes.size()), &received, nullptr);
    const DWORD read_error = read ? ERROR_SUCCESS : ::GetLastError();
    ::CloseHandle(file);
    if (!read || received != bytes.size()) {
        error_code = read ? ERROR_HANDLE_EOF : read_error;
        return false;
    }
    if (!decode_appearance_journal(bytes, output)) {
        error_code = ERROR_INVALID_DATA;
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool WindowsAppearanceJournalStore::save(
    const AppearanceRecoveryJournalData& input, DWORD& error_code) noexcept {
    if (!ensure_secure_directory(error_code)) return false;
    std::vector<std::uint8_t> bytes;
    if (!encode_appearance_journal(input, bytes)) {
        error_code = ERROR_INVALID_DATA;
        return false;
    }
    return save_file_atomically(file_path_, bytes, error_code);
}

bool WindowsAppearanceJournalStore::clear(DWORD& error_code) noexcept {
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
    if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
        error_code = ERROR_ACCESS_DENIED;
        return false;
    }
    if (!::DeleteFileW(file_path_.c_str())) {
        error_code = ::GetLastError();
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool WindowsAppearanceNotifier::notify(DWORD& error_code) noexcept {
    constexpr UINT kNotificationTimeoutMs = 2000;
    const auto broadcast = [&](UINT message, LPARAM payload, DWORD& failure) noexcept {
        DWORD_PTR ignored_result = 0;
        ::SetLastError(ERROR_SUCCESS);
        if (!::SendMessageTimeoutW(
                HWND_BROADCAST, message, 0, payload,
                SMTO_ABORTIFHUNG | SMTO_BLOCK,
                kNotificationTimeoutMs, &ignored_result)) {
            failure = ::GetLastError();
            if (failure == ERROR_SUCCESS) failure = ERROR_TIMEOUT;
            return false;
        }
        return true;
    };

    // Appearance transitions must be processed before Accent is applied.
    // A bounded synchronous broadcast prevents the next Bridge request from
    // overtaking an asynchronously queued Light/Dark notification.
    if (!broadcast(
            WM_SETTINGCHANGE,
            reinterpret_cast<LPARAM>(L"ImmersiveColorSet"), error_code)
        || !broadcast(WM_THEMECHANGED, 0, error_code)) {
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

WindowsAppearanceEngine::WindowsAppearanceEngine(
    IRegistryStore& registry,
    IWindowsAppearanceNotifier& notifier,
    IAppearanceJournalStore& journal,
    WindowsVersionInfo version) noexcept
    : registry_(registry), notifier_(notifier), journal_(journal), version_(version) {}

ipc::AppearanceResultPayload WindowsAppearanceEngine::make_result(
    ipc::AppearanceResultCode result,
    DWORD error_code,
    ipc::AppearanceMode mode,
    std::uint32_t flags) const noexcept {
    ipc::AppearanceResultPayload output{};
    output.result = result;
    output.win32_error = error_code;
    output.windows_build = version_.build;
    output.mode = mode;
    output.flags = flags;
    return output;
}

bool WindowsAppearanceEngine::validate_journal(
    const AppearanceRecoveryJournalData& data) const noexcept {
    if (!data.active || data.entries.size() != kAppearanceValues.size()) return false;
    for (const auto* name : kAppearanceValues) {
        const auto count = std::count_if(
            data.entries.begin(), data.entries.end(),
            [name](const AppearanceRecoveryEntry& entry) {
                return entry.value_name == name;
            });
        if (count != 1) return false;
    }
    return std::all_of(data.entries.begin(), data.entries.end(), valid_entry);
}

bool WindowsAppearanceEngine::read_current(
    AppearanceRecoveryJournalData& data,
    std::array<RegistryValue, 2>& values,
    DWORD& error_code) noexcept {
    (void)data;
    for (std::size_t index = 0; index < kAppearanceValues.size(); ++index) {
        if (!registry_.read(kPersonalizeKey, kAppearanceValues[index],
                values[index], error_code)) return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

ipc::AppearanceCapabilitiesPayload WindowsAppearanceEngine::capabilities() noexcept {
    ipc::AppearanceCapabilitiesPayload output{};
    output.windows_major = version_.major;
    output.windows_minor = version_.minor;
    output.windows_build = version_.build;
    output.provider = ipc::kAppearanceProviderWindowsRegistryV1;

    if (version_.product_type == VER_NT_WORKSTATION) {
        output.flags |= ipc::kAppearanceCapabilityWorkstation;
    }
    const bool registry_access = registry_.can_access(kPersonalizeKey);
    if (registry_access) output.flags |= ipc::kAppearanceCapabilityRegistryAccess;

    const bool supported = version_.major >= 10
        && (output.flags & ipc::kAppearanceCapabilityWorkstation) != 0
        && registry_access;
    if (supported) output.flags |= ipc::kAppearanceCapabilitySupported;
    if (recovery_ready_) output.flags |= ipc::kAppearanceCapabilityRecoveryReady;
    return output;
}

ipc::AppearanceStatusPayload WindowsAppearanceEngine::status() noexcept {
    ipc::AppearanceStatusPayload output{};
    AppearanceRecoveryJournalData data;
    DWORD error = ERROR_SUCCESS;
    if (!journal_.load(data, error)) {
        output.state = ipc::AppearanceState::RecoveryPending;
        output.win32_error = error;
        return output;
    }

    std::array<RegistryValue, 2> values{};
    if (!read_current(data, values, error)) {
        output.state = ipc::AppearanceState::Error;
        output.win32_error = error;
        return output;
    }

    std::uint32_t apps = 2;
    std::uint32_t system = 2;
    if (is_expected_dword(values[0])) {
        std::memcpy(&apps, values[0].data.data(), sizeof(apps));
    }
    if (is_expected_dword(values[1])) {
        std::memcpy(&system, values[1].data.data(), sizeof(system));
    }
    output.mode = apps == 0 && system == 0 ? ipc::AppearanceMode::Dark
        : apps == 1 && system == 1 ? ipc::AppearanceMode::Light
        : apps <= 1 && system <= 1 ? ipc::AppearanceMode::Mixed
        : ipc::AppearanceMode::Unknown;

    if (data.active) output.flags |= ipc::kAppearanceStatusSnapshotActive;
    if (recovery_ready_) output.flags |= ipc::kAppearanceStatusRecoveryReady;
    if (ownership_conflict_) {
        output.state = ipc::AppearanceState::OwnershipConflict;
        output.flags |= ipc::kAppearanceStatusOwnershipConflict;
    } else if (!recovery_ready_) {
        output.state = ipc::AppearanceState::RecoveryPending;
    } else if (output.mode == ipc::AppearanceMode::Dark) {
        output.state = ipc::AppearanceState::DarkApplied;
    } else if (output.mode == ipc::AppearanceMode::Light) {
        output.state = ipc::AppearanceState::LightApplied;
    } else {
        output.state = ipc::AppearanceState::Unknown;
    }
    return output;
}

bool WindowsAppearanceEngine::recover_pending(DWORD& error_code) noexcept {
    recovery_ready_ = false;
    ownership_conflict_ = false;
    bool conflict = false;
    bool changed = false;
    if (!restore_journal(error_code, conflict, changed) || conflict) {
        ownership_conflict_ = conflict;
        if (conflict && error_code == ERROR_SUCCESS) error_code = ERROR_TRANSACTIONAL_CONFLICT;
        return false;
    }
    recovery_ready_ = true;
    error_code = ERROR_SUCCESS;
    return true;
}

ipc::AppearanceResultPayload WindowsAppearanceEngine::apply(
    ipc::AppearanceMode mode) noexcept {
    const bool valid_mode = mode == ipc::AppearanceMode::Dark
        || mode == ipc::AppearanceMode::Light;
    if (!valid_mode) {
        return make_result(ipc::AppearanceResultCode::Unsupported, ERROR_INVALID_PARAMETER, mode);
    }
    const auto caps = capabilities();
    if ((caps.flags & ipc::kAppearanceCapabilitySupported) == 0) {
        return make_result(ipc::AppearanceResultCode::Unsupported, ERROR_NOT_SUPPORTED, mode);
    }
    if (!recovery_ready_) {
        return make_result(ipc::AppearanceResultCode::RecoveryPending, ERROR_RECOVERY_FAILURE, mode);
    }

    AppearanceRecoveryJournalData data;
    DWORD error = ERROR_SUCCESS;
    if (!journal_.load(data, error)) {
        recovery_ready_ = false;
        return make_result(ipc::AppearanceResultCode::JournalCorrupt, error, mode);
    }

    std::array<RegistryValue, 2> current{};
    if (!read_current(data, current, error)) {
        return make_result(ipc::AppearanceResultCode::RegistryReadFailed, error, mode);
    }

    if (!data.active) {
        data = {};
        data.active = true;
        for (std::size_t index = 0; index < kAppearanceValues.size(); ++index) {
            AppearanceRecoveryEntry entry;
            entry.value_name = kAppearanceValues[index];
            entry.original = current[index];
            entry.previous = current[index];
            entry.expected = make_dword(mode == ipc::AppearanceMode::Dark ? 0u : 1u);
            data.entries.push_back(std::move(entry));
        }
    } else {
        if (!validate_journal(data)) {
            recovery_ready_ = false;
            return make_result(ipc::AppearanceResultCode::JournalCorrupt, ERROR_INVALID_DATA, mode);
        }
        for (auto& entry : data.entries) {
            if (entry.restored) {
                recovery_ready_ = false;
                return make_result(ipc::AppearanceResultCode::RecoveryPending, ERROR_RECOVERY_FAILURE, mode);
            }
            const auto index = entry.value_name == kAppsLightValue ? 0u : 1u;
            if (!same_value(current[index], entry.expected)
                && !same_value(current[index], entry.previous)) {
                ownership_conflict_ = true;
                recovery_ready_ = false;
                return make_result(
                    ipc::AppearanceResultCode::OwnershipConflict,
                    ERROR_TRANSACTIONAL_CONFLICT, mode,
                    ipc::kAppearanceResultSnapshotActive
                        | ipc::kAppearanceResultOwnershipConflict);
            }
            entry.previous = current[index];
            entry.expected = make_dword(mode == ipc::AppearanceMode::Dark ? 0u : 1u);
        }
    }

    data.notification_pending = true;
    if (!journal_.save(data, error)) {
        recovery_ready_ = false;
        return make_result(ipc::AppearanceResultCode::JournalFailure, error, mode);
    }

    for (const auto* name : kAppearanceValues) {
        const RegistryValue expected = make_dword(mode == ipc::AppearanceMode::Dark ? 0u : 1u);
        if (!registry_.write(kPersonalizeKey, name, REG_DWORD,
                expected.data.data(), expected.data.size(), error)) {
            recovery_ready_ = false;
            return make_result(
                ipc::AppearanceResultCode::RegistryWriteFailed, error, mode,
                ipc::kAppearanceResultSnapshotActive);
        }
        RegistryValue readback;
        if (!registry_.read(kPersonalizeKey, name, readback, error)) {
            recovery_ready_ = false;
            return make_result(
                ipc::AppearanceResultCode::RegistryReadFailed, error, mode,
                ipc::kAppearanceResultSnapshotActive);
        }
        if (!same_value(readback, expected)) {
            recovery_ready_ = false;
            return make_result(
                ipc::AppearanceResultCode::ReadbackMismatch, ERROR_INVALID_DATA, mode,
                ipc::kAppearanceResultSnapshotActive);
        }
    }

    if (!notifier_.notify(error)) {
        recovery_ready_ = false;
        return make_result(
            ipc::AppearanceResultCode::NotificationFailed, error, mode,
            ipc::kAppearanceResultSnapshotActive | ipc::kAppearanceResultReadbackVerified);
    }

    data.notification_pending = false;
    if (!journal_.save(data, error)) {
        recovery_ready_ = false;
        return make_result(
            ipc::AppearanceResultCode::JournalFailure, error, mode,
            ipc::kAppearanceResultSnapshotActive | ipc::kAppearanceResultReadbackVerified
                | ipc::kAppearanceResultNotificationSent);
    }

    ownership_conflict_ = false;
    return make_result(
        ipc::AppearanceResultCode::Success, ERROR_SUCCESS, mode,
        ipc::kAppearanceResultSnapshotActive | ipc::kAppearanceResultReadbackVerified
            | ipc::kAppearanceResultNotificationSent);
}

bool WindowsAppearanceEngine::restore_journal(
    DWORD& error_code, bool& ownership_conflict, bool& changed) noexcept {
    ownership_conflict = false;
    changed = false;

    AppearanceRecoveryJournalData data;
    if (!journal_.load(data, error_code)) return false;
    if (!data.active) {
        error_code = ERROR_SUCCESS;
        return true;
    }
    if (!validate_journal(data)) {
        error_code = ERROR_INVALID_DATA;
        return false;
    }

    bool pending_notification = data.notification_pending;
    for (auto& entry : data.entries) {
        RegistryValue current;
        if (!registry_.read(kPersonalizeKey, entry.value_name, current, error_code)) {
            return false;
        }

        if (entry.restored && same_value(current, entry.original)) continue;
        const bool owned = same_value(current, entry.expected)
            || same_value(current, entry.previous)
            || same_value(current, entry.original);
        if (!owned) {
            ownership_conflict = true;
            continue;
        }

        if (!same_value(current, entry.original)) {
            data.notification_pending = true;
            if (!journal_.save(data, error_code)) return false;

            const bool written = entry.original.exists
                ? registry_.write(kPersonalizeKey, entry.value_name,
                    entry.original.type, entry.original.data.data(),
                    entry.original.data.size(), error_code)
                : registry_.erase(kPersonalizeKey, entry.value_name, error_code);
            if (!written) return false;
            changed = true;

            RegistryValue readback;
            if (!registry_.read(kPersonalizeKey, entry.value_name, readback, error_code)
                || !same_value(readback, entry.original)) {
                if (error_code == ERROR_SUCCESS) error_code = ERROR_INVALID_DATA;
                return false;
            }
        }

        entry.restored = true;
        entry.expected = entry.original.exists
            ? entry.original : RegistryValue{};
        entry.previous = entry.expected;
        data.notification_pending = data.notification_pending || changed;
        if (!journal_.save(data, error_code)) return false;
    }

    if (ownership_conflict) {
        // Preserve externally modified entries and keep their original snapshot.
        if (!journal_.save(data, error_code)) return false;
    }

    if (pending_notification || changed || data.notification_pending) {
        if (!notifier_.notify(error_code)) return false;
        data.notification_pending = false;
        if (!journal_.save(data, error_code)) return false;
    }

    if (ownership_conflict) {
        error_code = ERROR_TRANSACTIONAL_CONFLICT;
        return true;
    }

    if (!journal_.clear(error_code)) return false;
    error_code = ERROR_SUCCESS;
    return true;
}

ipc::AppearanceResultPayload WindowsAppearanceEngine::restore() noexcept {
    bool conflict = false;
    bool changed = false;
    DWORD error = ERROR_SUCCESS;
    if (!restore_journal(error, conflict, changed)) {
        recovery_ready_ = false;
        return make_result(ipc::AppearanceResultCode::RestoreFailed, error,
            ipc::AppearanceMode::Unknown,
            ipc::kAppearanceResultSnapshotActive);
    }
    ownership_conflict_ = conflict;
    if (conflict) {
        recovery_ready_ = false;
        return make_result(ipc::AppearanceResultCode::OwnershipConflict,
            ERROR_TRANSACTIONAL_CONFLICT, ipc::AppearanceMode::Unknown,
            ipc::kAppearanceResultSnapshotActive
                | ipc::kAppearanceResultOwnershipConflict);
    }
    recovery_ready_ = true;
    return make_result(ipc::AppearanceResultCode::Success, ERROR_SUCCESS,
        ipc::AppearanceMode::Unknown,
        changed ? ipc::kAppearanceResultNotificationSent : 0u);
}

} // namespace craybridge::windows
