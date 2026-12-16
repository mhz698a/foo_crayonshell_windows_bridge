#include "windows_wallpaper_engine.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <bcrypt.h>
#include <sddl.h>
#include <ShlObj.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <stdexcept>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace craybridge::windows {
namespace {

constexpr std::uint32_t kJournalMagic = 0x57504243u; // "CBPW".
constexpr std::uint32_t kJournalVersion = 1;
constexpr std::size_t kMaximumJournalBytes = 4u * 1024u * 1024u;
constexpr std::uint32_t kMaximumMonitors = 64;
constexpr std::uint32_t kMaximumSlideshowItems = 4096;
constexpr std::uint32_t kMaximumOwnedHistory = 256;
constexpr std::uint32_t kMaximumStringChars = 32760;
constexpr std::uint32_t kAppliedImage = 1;
constexpr std::uint32_t kAppliedSolidColor = 2;

#pragma pack(push, 1)
struct JournalHeader {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t payload_size;
    std::uint32_t checksum;
};
#pragma pack(pop)

static_assert(sizeof(JournalHeader) == 16);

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
void append_value(std::vector<std::uint8_t>& output, const T& value) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
    output.insert(output.end(), bytes, bytes + sizeof(T));
}

void append_string(std::vector<std::uint8_t>& output, std::wstring_view value) {
    if (value.size() > kMaximumStringChars) {
        throw std::length_error("Wallpaper journal string is too long.");
    }
    const auto length = static_cast<std::uint32_t>(value.size());
    append_value(output, length);
    if (!value.empty()) {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(value.data());
        output.insert(output.end(), bytes, bytes + value.size() * sizeof(wchar_t));
    }
}

template <typename T>
bool take_value(const std::vector<std::uint8_t>& input,
                std::size_t& offset, T& value) noexcept {
    if (offset > input.size() || input.size() - offset < sizeof(T)) return false;
    std::memcpy(&value, input.data() + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

bool take_string(const std::vector<std::uint8_t>& input,
                 std::size_t& offset, std::wstring& value) {
    std::uint32_t length = 0;
    if (!take_value(input, offset, length) || length > kMaximumStringChars) return false;
    const std::size_t bytes = static_cast<std::size_t>(length) * sizeof(wchar_t);
    if (offset > input.size() || input.size() - offset < bytes) return false;
    value.resize(length);
    if (bytes != 0) std::memcpy(value.data(), input.data() + offset, bytes);
    offset += bytes;
    return value.find(L'\0') == std::wstring::npos;
}

bool serialize_journal(const WallpaperJournalData& data,
                       std::vector<std::uint8_t>& output) {
    if (!data.active || data.monitors.empty()
        || data.monitors.size() > kMaximumMonitors
        || data.slideshow_items.size() > kMaximumSlideshowItems
        || data.owned_paths.size() > kMaximumOwnedHistory
        || data.owned_colors.size() > kMaximumOwnedHistory
        || (data.applied_kind != kAppliedImage
            && data.applied_kind != kAppliedSolidColor)) {
        return false;
    }

    std::vector<std::uint8_t> payload;
    payload.reserve(4096);
    const std::uint32_t flags = (data.slideshow_configured ? 1u : 0u)
        | (data.desktop_enabled ? 2u : 0u)
        | (data.applied_confirmed ? 4u : 0u);
    append_value(payload, flags);
    append_value(payload, data.slideshow_options);
    append_value(payload, data.slideshow_tick);
    append_value(payload, static_cast<std::uint32_t>(data.background_color));
    append_value(payload, static_cast<std::uint32_t>(data.position));
    append_value(payload, static_cast<std::uint32_t>(data.monitors.size()));
    append_value(payload, static_cast<std::uint32_t>(data.slideshow_items.size()));
    append_value(payload, data.applied_kind);
    append_value(payload, static_cast<std::uint32_t>(data.applied_color));
    append_string(payload, data.applied_path);
    append_value(payload, static_cast<std::uint32_t>(data.owned_paths.size()));
    append_value(payload, static_cast<std::uint32_t>(data.owned_colors.size()));
    for (const auto& path : data.owned_paths) append_string(payload, path);
    for (const auto color : data.owned_colors) {
        append_value(payload, static_cast<std::uint32_t>(color));
    }

    for (const auto& monitor : data.monitors) {
        if (monitor.monitor_id.empty()) return false;
        append_string(payload, monitor.monitor_id);
        append_string(payload, monitor.wallpaper_path);
    }
    for (const auto& item : data.slideshow_items) {
        if (item.empty()) return false;
        append_string(payload, item);
    }

    if (payload.size() > kMaximumJournalBytes - sizeof(JournalHeader)) return false;
    JournalHeader header{};
    header.magic = kJournalMagic;
    header.version = kJournalVersion;
    header.payload_size = static_cast<std::uint32_t>(payload.size());
    header.checksum = crc32(payload.data(), payload.size());

    output.clear();
    output.reserve(sizeof(header) + payload.size());
    append_value(output, header);
    output.insert(output.end(), payload.begin(), payload.end());
    return true;
}

bool deserialize_journal(const std::vector<std::uint8_t>& input,
                         WallpaperJournalData& output) {
    output = {};
    if (input.size() < sizeof(JournalHeader) || input.size() > kMaximumJournalBytes) return false;

    JournalHeader header{};
    std::memcpy(&header, input.data(), sizeof(header));
    if (header.magic != kJournalMagic || header.version != kJournalVersion
        || header.payload_size != input.size() - sizeof(JournalHeader)) return false;

    const auto* payload_start = input.data() + sizeof(JournalHeader);
    if (crc32(payload_start, header.payload_size) != header.checksum) return false;

    std::vector<std::uint8_t> payload(payload_start, input.data() + input.size());
    std::size_t offset = 0;
    std::uint32_t flags = 0;
    std::uint32_t background_color = 0;
    std::uint32_t position = 0;
    std::uint32_t monitor_count = 0;
    std::uint32_t slideshow_count = 0;
    std::uint32_t applied_color = 0;
    std::uint32_t owned_path_count = 0;
    std::uint32_t owned_color_count = 0;

    if (!take_value(payload, offset, flags)
        || (flags & ~7u) != 0
        || !take_value(payload, offset, output.slideshow_options)
        || !take_value(payload, offset, output.slideshow_tick)
        || !take_value(payload, offset, background_color)
        || !take_value(payload, offset, position)
        || !take_value(payload, offset, monitor_count)
        || !take_value(payload, offset, slideshow_count)
        || !take_value(payload, offset, output.applied_kind)
        || !take_value(payload, offset, applied_color)
        || monitor_count == 0 || monitor_count > kMaximumMonitors
        || slideshow_count > kMaximumSlideshowItems
        || (output.applied_kind != kAppliedImage
            && output.applied_kind != kAppliedSolidColor)) return false;

    output.active = true;
    output.slideshow_configured = (flags & 1u) != 0;
    output.desktop_enabled = (flags & 2u) != 0;
    output.applied_confirmed = (flags & 4u) != 0;
    output.background_color = static_cast<COLORREF>(background_color);
    output.position = static_cast<DESKTOP_WALLPAPER_POSITION>(position);
    output.applied_color = static_cast<COLORREF>(applied_color);

    // Keep this order aligned with serialize_journal(): applied_path is
    // written before the owned-path and owned-color counters.
    if (!take_string(payload, offset, output.applied_path)
        || !take_value(payload, offset, owned_path_count)
        || !take_value(payload, offset, owned_color_count)
        || owned_path_count > kMaximumOwnedHistory
        || owned_color_count > kMaximumOwnedHistory) return false;

    output.owned_paths.reserve(owned_path_count);
    for (std::uint32_t i = 0; i < owned_path_count; ++i) {
        std::wstring path;
        if (!take_string(payload, offset, path) || path.empty()) return false;
        output.owned_paths.push_back(std::move(path));
    }
    output.owned_colors.reserve(owned_color_count);
    for (std::uint32_t i = 0; i < owned_color_count; ++i) {
        std::uint32_t color = 0;
        if (!take_value(payload, offset, color) || (color & 0xff000000u) != 0) return false;
        output.owned_colors.push_back(static_cast<COLORREF>(color));
    }
    output.monitors.reserve(monitor_count);
    for (std::uint32_t i = 0; i < monitor_count; ++i) {
        WallpaperMonitorSnapshot monitor;
        if (!take_string(payload, offset, monitor.monitor_id)
            || !take_string(payload, offset, monitor.wallpaper_path)
            || monitor.monitor_id.empty()) return false;
        output.monitors.push_back(std::move(monitor));
    }
    output.slideshow_items.reserve(slideshow_count);
    for (std::uint32_t i = 0; i < slideshow_count; ++i) {
        std::wstring item;
        if (!take_string(payload, offset, item) || item.empty()) return false;
        output.slideshow_items.push_back(std::move(item));
    }
    return offset == payload.size()
        && (!output.slideshow_configured || !output.slideshow_items.empty());
}

bool current_user_security_descriptor(PSECURITY_DESCRIPTOR& output,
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

DWORD hresult_error(HRESULT result) noexcept {
    if (result == S_OK || result == S_FALSE) return ERROR_SUCCESS;
    if (HRESULT_FACILITY(result) == FACILITY_WIN32) return HRESULT_CODE(result);
    return ERROR_GEN_FAILURE;
}

bool write_all(HANDLE file, const std::uint8_t* bytes,
               std::size_t size, DWORD& error_code) noexcept {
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

std::wstring normalize_path(std::wstring value) {
    std::replace(value.begin(), value.end(), L'/', L'\\');
    std::transform(value.begin(), value.end(), value.begin(),
        [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return value;
}

bool same_path(std::wstring_view left, std::wstring_view right) {
    return normalize_path(std::wstring(left)) == normalize_path(std::wstring(right));
}

bool read_monitor_wallpaper(IDesktopWallpaper* wallpaper,
                            std::wstring_view monitor_id,
                            std::wstring& output,
                            HRESULT& result) noexcept {
    output.clear();
    std::wstring id(monitor_id);
    PWSTR path = nullptr;
    result = wallpaper->GetWallpaper(id.c_str(), &path);
    if (result == S_OK || result == S_FALSE) {
        try {
            if (path) output.assign(path);
        } catch (...) {
            if (path) ::CoTaskMemFree(path);
            result = E_OUTOFMEMORY;
            return false;
        }
        if (path) ::CoTaskMemFree(path);
        result = S_OK;
        return true;
    }
    if (path) ::CoTaskMemFree(path);
    return false;
}

} // namespace

bool encode_wallpaper_journal(
    const WallpaperJournalData& data,
    std::vector<std::uint8_t>& output) {
    return serialize_journal(data, output);
}

bool decode_wallpaper_journal(
    const std::vector<std::uint8_t>& input,
    WallpaperJournalData& output) {
    return deserialize_journal(input, output);
}

std::filesystem::path default_wallpaper_recovery_journal_path(
    const std::filesystem::path& accent_journal_path) {
    return accent_journal_path.parent_path() / L"wallpaper-recovery.bin";
}

WindowsWallpaperEngine::WindowsWallpaperEngine(
    std::filesystem::path journal_path) noexcept
    : journal_path_(std::move(journal_path)) {}

WindowsWallpaperEngine::~WindowsWallpaperEngine() {
    if (wallpaper_) {
        wallpaper_->Release();
        wallpaper_ = nullptr;
    }
}

bool WindowsWallpaperEngine::initialize(DWORD& error_code) noexcept {
    if (initialized_) {
        error_code = ERROR_SUCCESS;
        return wallpaper_ != nullptr;
    }
    if (journal_path_.empty() || !journal_path_.is_absolute()) {
        error_code = ERROR_INVALID_NAME;
        last_error_ = error_code;
        initialized_ = true;
        return false;
    }

    const HRESULT created = ::CoCreateInstance(
        CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL,
        IID_PPV_ARGS(&wallpaper_));
    if (FAILED(created)) {
        error_code = hresult_error(created);
        last_error_ = error_code;
        initialized_ = true;
        return false;
    }

    initialized_ = true;
    error_code = ERROR_SUCCESS;
    last_error_ = ERROR_SUCCESS;
    return true;
}

bool WindowsWallpaperEngine::ensure_journal_directory(DWORD& error_code) noexcept {
    if (journal_path_.empty()) {
        error_code = ERROR_INVALID_NAME;
        return false;
    }

    try {
        const auto directory = journal_path_.parent_path();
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
        if (!current_user_security_descriptor(descriptor, error_code)) return false;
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

bool WindowsWallpaperEngine::load_journal(
    WallpaperJournalData& data, DWORD& error_code) noexcept {
    data = {};
    if (journal_path_.empty()) {
        error_code = ERROR_INVALID_NAME;
        return false;
    }

    const DWORD attributes = ::GetFileAttributesW(journal_path_.c_str());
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

    const DWORD profile_attributes = ::GetFileAttributesW(
        journal_path_.parent_path().parent_path().c_str());
    const DWORD directory_attributes = ::GetFileAttributesW(
        journal_path_.parent_path().c_str());
    if (profile_attributes == INVALID_FILE_ATTRIBUTES
        || directory_attributes == INVALID_FILE_ATTRIBUTES
        || !(profile_attributes & FILE_ATTRIBUTE_DIRECTORY)
        || !(directory_attributes & FILE_ATTRIBUTE_DIRECTORY)
        || (profile_attributes & FILE_ATTRIBUTE_REPARSE_POINT)
        || (directory_attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        error_code = ERROR_ACCESS_DENIED;
        return false;
    }

    HANDLE file = ::CreateFileW(
        journal_path_.c_str(), GENERIC_READ | READ_CONTROL,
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
        || size.QuadPart < static_cast<LONGLONG>(sizeof(JournalHeader))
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

    try {
        if (!deserialize_journal(bytes, data)) {
            error_code = ERROR_INVALID_DATA;
            return false;
        }
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool WindowsWallpaperEngine::save_journal(
    const WallpaperJournalData& data, DWORD& error_code) noexcept {
    if (!data.active) return clear_journal(error_code);
    if (!ensure_journal_directory(error_code)) return false;

    std::vector<std::uint8_t> bytes;
    try {
        if (!serialize_journal(data, bytes)) {
            error_code = ERROR_INVALID_DATA;
            return false;
        }
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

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
        temporary = journal_path_;
        temporary += L".tmp-" + suffix;
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!current_user_security_descriptor(descriptor, error_code)) return false;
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
    const DWORD write_error = error_code;
    ::CloseHandle(file);

    if (!written) {
        ::DeleteFileW(temporary.c_str());
        error_code = write_error;
        return false;
    }

    if (!::MoveFileExW(
            temporary.c_str(), journal_path_.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error_code = ::GetLastError();
        ::DeleteFileW(temporary.c_str());
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool WindowsWallpaperEngine::clear_journal(DWORD& error_code) noexcept {
    const DWORD attributes = ::GetFileAttributesW(journal_path_.c_str());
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
    if (!::DeleteFileW(journal_path_.c_str())) {
        error_code = ::GetLastError();
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool WindowsWallpaperEngine::capture_original(
    WallpaperJournalData& data, DWORD& error_code) noexcept {
    try {
    if (!wallpaper_) {
            error_code = ERROR_NOT_SUPPORTED;
            return false;
        }

        data = {};
        UINT monitor_count = 0;
        HRESULT result = wallpaper_->GetMonitorDevicePathCount(&monitor_count);
        if (FAILED(result) || monitor_count == 0 || monitor_count > kMaximumMonitors) {
            error_code = FAILED(result) ? hresult_error(result) : ERROR_INVALID_DATA;
            return false;
        }

        result = wallpaper_->GetBackgroundColor(&data.background_color);
        if (FAILED(result)) {
            error_code = hresult_error(result);
            return false;
        }
        result = wallpaper_->GetPosition(&data.position);
        if (FAILED(result)) {
            error_code = hresult_error(result);
            return false;
        }

        DESKTOP_SLIDESHOW_STATE slideshow_state{};
        result = wallpaper_->GetStatus(&slideshow_state);
        if (FAILED(result)) {
            error_code = hresult_error(result);
            return false;
        }
        data.slideshow_configured = (slideshow_state & DSS_SLIDESHOW) != 0;
        data.desktop_enabled = (slideshow_state & DSS_ENABLED) != 0;

        if (data.slideshow_configured) {
            IShellItemArray* items = nullptr;
            result = wallpaper_->GetSlideshow(&items);
            if (FAILED(result) || !items) {
                if (items) items->Release();
                error_code = FAILED(result) ? hresult_error(result) : ERROR_INVALID_DATA;
                return false;
            }

            DWORD item_count = 0;
            result = items->GetCount(&item_count);
            if (FAILED(result) || item_count == 0 || item_count > kMaximumSlideshowItems) {
                items->Release();
                error_code = FAILED(result) ? hresult_error(result) : ERROR_INVALID_DATA;
                return false;
            }

            for (DWORD index = 0; index < item_count; ++index) {
                IShellItem* item = nullptr;
                result = items->GetItemAt(index, &item);
                if (FAILED(result) || !item) {
                    if (item) item->Release();
                    items->Release();
                    error_code = FAILED(result) ? hresult_error(result) : ERROR_INVALID_DATA;
                    return false;
                }
                PWSTR display_name = nullptr;
                result = item->GetDisplayName(SIGDN_FILESYSPATH, &display_name);
                item->Release();
                if (FAILED(result) || !display_name || *display_name == L'\0') {
                    if (display_name) ::CoTaskMemFree(display_name);
                    items->Release();
                    error_code = FAILED(result) ? hresult_error(result) : ERROR_INVALID_DATA;
                    return false;
                }
                data.slideshow_items.emplace_back(display_name);
                ::CoTaskMemFree(display_name);
            }
            items->Release();

            UINT slideshow_tick = 0;
            DESKTOP_SLIDESHOW_OPTIONS options{};
            result = wallpaper_->GetSlideshowOptions(&options, &slideshow_tick);
            if (FAILED(result)) {
                error_code = hresult_error(result);
                return false;
            }
            data.slideshow_options = static_cast<std::uint32_t>(options);
            data.slideshow_tick = slideshow_tick;
        }

        data.monitors.reserve(monitor_count);
        for (UINT index = 0; index < monitor_count; ++index) {
            PWSTR monitor_id = nullptr;
            result = wallpaper_->GetMonitorDevicePathAt(index, &monitor_id);
            if (FAILED(result) || !monitor_id || *monitor_id == L'\0') {
                if (monitor_id) ::CoTaskMemFree(monitor_id);
                error_code = FAILED(result) ? hresult_error(result) : ERROR_INVALID_DATA;
                return false;
            }

            WallpaperMonitorSnapshot monitor;
            monitor.monitor_id.assign(monitor_id);
            ::CoTaskMemFree(monitor_id);

            if (!read_monitor_wallpaper(
                    wallpaper_, monitor.monitor_id, monitor.wallpaper_path, result)) {
                error_code = hresult_error(result);
                return false;
            }
            data.monitors.push_back(std::move(monitor));
        }

        if (!data.slideshow_configured) {
            data.desktop_enabled = std::any_of(data.monitors.begin(), data.monitors.end(),
                [](const WallpaperMonitorSnapshot& monitor) {
                    return !monitor.wallpaper_path.empty();
                });
        }

        data.active = true;
        error_code = ERROR_SUCCESS;
        return true;
        } catch (...) {
            error_code = ERROR_NOT_ENOUGH_MEMORY;
            return false;
        }
    }

    bool WindowsWallpaperEngine::current_state_is_owned(
        const WallpaperJournalData& data,
        bool& wallpaper_external,
        bool& color_external,
        DWORD& error_code) noexcept {
        try {
            wallpaper_external = false;
            color_external = false;
            if (!wallpaper_) {
                error_code = ERROR_NOT_SUPPORTED;
                return false;
            }

            COLORREF current_color = 0;
            HRESULT result = wallpaper_->GetBackgroundColor(&current_color);
            if (FAILED(result)) {
                error_code = hresult_error(result);
                return false;
            }

            for (const auto& original_monitor : data.monitors) {
                std::wstring current_path;
                if (!read_monitor_wallpaper(
                        wallpaper_, original_monitor.monitor_id, current_path, result)) {
                    error_code = hresult_error(result);
                    return false;
                }

                const bool matches_original = same_path(
                    current_path, original_monitor.wallpaper_path)
                    && !(data.applied_confirmed
                        && data.applied_kind == kAppliedImage
                        && original_monitor.wallpaper_path.empty());

                bool matches_applied = false;
                if (data.applied_kind == kAppliedSolidColor) {
                    matches_applied = current_path.empty();
                    if (!matches_applied && !data.applied_confirmed) {
                        matches_applied = std::any_of(data.owned_paths.begin(), data.owned_paths.end(),
                            [&current_path](const std::wstring& owned) {
                                return same_path(current_path, owned);
                            });
                    }
                } else {
                    matches_applied = !data.applied_path.empty()
                        && same_path(current_path, data.applied_path);
                }

                if (!matches_applied && !data.applied_confirmed) {
                    matches_applied = std::any_of(data.owned_paths.begin(), data.owned_paths.end(),
                        [&current_path](const std::wstring& owned) {
                            return same_path(current_path, owned);
                        });
                    if (!matches_applied && current_path.empty()) {
                        matches_applied = std::any_of(data.owned_colors.begin(), data.owned_colors.end(),
                            [current_color](COLORREF owned) { return current_color == owned; });
                    }
                }

                if (!matches_original && !matches_applied) wallpaper_external = true;
            }

            bool matches_owned_color = current_color == data.background_color;
            if (!matches_owned_color) {
                matches_owned_color = std::any_of(data.owned_colors.begin(), data.owned_colors.end(),
                    [current_color](COLORREF owned) { return current_color == owned; });
            }
            color_external = !matches_owned_color;

            error_code = ERROR_SUCCESS;
            return true;
        } catch (...) {
            error_code = ERROR_NOT_ENOUGH_MEMORY;
            return false;
        }
    }

    bool WindowsWallpaperEngine::restore_snapshot(
        const WallpaperJournalData& data,
        bool& external_changes,
        DWORD& error_code) noexcept {
        try {
        external_changes = false;
        if (!wallpaper_) {
            error_code = ERROR_NOT_SUPPORTED;
            return false;
        }

        bool wallpaper_external = false;
        bool color_external = false;
        if (!current_state_is_owned(
                data, wallpaper_external, color_external, error_code)) return false;
        external_changes = wallpaper_external || color_external;

        HRESULT result = S_OK;
        if (data.slideshow_configured) {
            if (wallpaper_external) {
                // A manually changed wallpaper/slideshow remains untouched.
                if (!color_external) {
                    COLORREF current_color = 0;
                    result = wallpaper_->GetBackgroundColor(&current_color);
                    if (FAILED(result)) {
                        error_code = hresult_error(result);
                        return false;
                    }
                    if (current_color != data.background_color) {
                        result = wallpaper_->SetBackgroundColor(data.background_color);
                        if (FAILED(result)) {
                            error_code = hresult_error(result);
                            return false;
                        }
                    }
                }
            } else {
                std::vector<PCIDLIST_ABSOLUTE> pidls;
                pidls.reserve(data.slideshow_items.size());
                for (const auto& path : data.slideshow_items) {
                    PIDLIST_ABSOLUTE pidl = nullptr;
                    result = ::SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr);
                    if (FAILED(result) || !pidl) {
                        if (pidl) ::CoTaskMemFree(pidl);
                        error_code = FAILED(result) ? hresult_error(result) : ERROR_INVALID_DATA;
                        return false;
                    }
                    pidls.push_back(pidl);
                }

                IShellItemArray* items = nullptr;
                result = ::SHCreateShellItemArrayFromIDLists(
                    static_cast<UINT>(pidls.size()), pidls.data(), &items);
                for (const auto pidl : pidls) {
                    ::CoTaskMemFree(const_cast<PIDLIST_ABSOLUTE>(pidl));
                }
                if (FAILED(result) || !items) {
                    if (items) items->Release();
                    error_code = FAILED(result) ? hresult_error(result) : ERROR_INVALID_DATA;
                    return false;
                }

                result = wallpaper_->SetSlideshow(items);
                items->Release();
                if (FAILED(result)) {
                    error_code = hresult_error(result);
                    return false;
                }
                result = wallpaper_->SetSlideshowOptions(
                    static_cast<DESKTOP_SLIDESHOW_OPTIONS>(data.slideshow_options),
                    data.slideshow_tick);
                if (FAILED(result)) {
                    error_code = hresult_error(result);
                    return false;
                }
                if (!color_external) {
                    COLORREF current_color = 0;
                    result = wallpaper_->GetBackgroundColor(&current_color);
                    if (FAILED(result)) {
                        error_code = hresult_error(result);
                        return false;
                    }
                    if (current_color != data.background_color) {
                        result = wallpaper_->SetBackgroundColor(data.background_color);
                        if (FAILED(result)) {
                            error_code = hresult_error(result);
                            return false;
                        }
                    }
                }
                result = wallpaper_->Enable(data.desktop_enabled ? TRUE : FALSE);
                if (FAILED(result)) {
                    error_code = hresult_error(result);
                    return false;
                }
            }
        } else {
            for (const auto& original_monitor : data.monitors) {
                std::wstring current_path;
                if (!read_monitor_wallpaper(
                        wallpaper_, original_monitor.monitor_id, current_path, result)) {
                    error_code = hresult_error(result);
                    return false;
                }

                const bool matches_original = same_path(
                    current_path, original_monitor.wallpaper_path);
                bool matches_applied = false;
                if (data.applied_kind == kAppliedSolidColor) {
                    matches_applied = current_path.empty();
                } else {
                    matches_applied = !data.applied_path.empty()
                        && same_path(current_path, data.applied_path);
                }
                if (!matches_applied && !data.applied_confirmed) {
                    matches_applied = std::any_of(data.owned_paths.begin(), data.owned_paths.end(),
                        [&current_path](const std::wstring& owned) {
                            return same_path(current_path, owned);
                        });
                    if (!matches_applied && current_path.empty()) {
                        COLORREF pending_color = 0;
                        result = wallpaper_->GetBackgroundColor(&pending_color);
                        if (FAILED(result)) {
                            error_code = hresult_error(result);
                            return false;
                        }
                        matches_applied = std::any_of(data.owned_colors.begin(), data.owned_colors.end(),
                            [pending_color](COLORREF owned) { return pending_color == owned; });
                    }
                }
                if (!matches_original && !matches_applied) {
                    external_changes = true;
                    continue;
                }

                if (!matches_original && !original_monitor.wallpaper_path.empty()) {
                    result = wallpaper_->SetWallpaper(
                        original_monitor.monitor_id.c_str(),
                        original_monitor.wallpaper_path.c_str());
                    if (FAILED(result)) {
                        error_code = hresult_error(result);
                        return false;
                    }
                }
            }

            COLORREF current_color = 0;
            result = wallpaper_->GetBackgroundColor(&current_color);
            if (FAILED(result)) {
                error_code = hresult_error(result);
                return false;
            }
            bool color_owned = current_color == data.background_color;
            if (!color_owned) {
                color_owned = std::any_of(data.owned_colors.begin(), data.owned_colors.end(),
                    [current_color](COLORREF owned) { return current_color == owned; });
            }
            if (color_owned && current_color != data.background_color) {
                result = wallpaper_->SetBackgroundColor(data.background_color);
                if (FAILED(result)) {
                    error_code = hresult_error(result);
                    return false;
                }
            } else if (!color_owned) {
                external_changes = true;
            }

            if (!wallpaper_external) {
                result = wallpaper_->Enable(data.desktop_enabled ? TRUE : FALSE);
                if (FAILED(result)) {
                    error_code = hresult_error(result);
                    return false;
                }
            }
        }

        error_code = ERROR_SUCCESS;
        return true;
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
}

bool WindowsWallpaperEngine::recover_pending(DWORD& error_code) noexcept {
    if (!initialized_ && !initialize(error_code)) {
        recovery_ready_ = false;
        return false;
    }
    if (!wallpaper_) {
        recovery_ready_ = false;
        error_code = ERROR_NOT_SUPPORTED;
        return false;
    }

    WallpaperJournalData data;
    if (!load_journal(data, error_code)) {
        recovery_ready_ = false;
        last_error_ = error_code;
        return false;
    }
    if (!data.active) {
        recovery_ready_ = true;
        error_code = ERROR_SUCCESS;
        last_error_ = ERROR_SUCCESS;
        return true;
    }

    bool external_changes = false;
    if (!restore_snapshot(data, external_changes, error_code)) {
        recovery_ready_ = false;
        last_error_ = error_code;
        return false;
    }
    if (!clear_journal(error_code)) {
        recovery_ready_ = false;
        last_error_ = error_code;
        return false;
    }

    recovery_ready_ = true;
    external_changes_preserved_ = external_changes;
    state_ = external_changes
        ? ipc::WallpaperState::ExternalChangesPreserved
        : ipc::WallpaperState::Restored;
    error_code = ERROR_SUCCESS;
    last_error_ = ERROR_SUCCESS;
    return true;
}

ipc::WallpaperCapabilitiesPayload WindowsWallpaperEngine::capabilities() noexcept {
    ipc::WallpaperCapabilitiesPayload output{};
    if (!wallpaper_) {
        output.hresult = static_cast<std::uint32_t>(E_NOINTERFACE);
        return output;
    }

    UINT count = 0;
    const HRESULT result = wallpaper_->GetMonitorDevicePathCount(&count);
    if (FAILED(result)) {
        output.hresult = static_cast<std::uint32_t>(result);
        return output;
    }
    output.monitor_count = count;
    if (count > 0) output.flags |= ipc::kWallpaperCapabilityPerMonitor;
    if (!recovery_ready_ && last_error_ != ERROR_SUCCESS) {
        output.hresult = static_cast<std::uint32_t>(HRESULT_FROM_WIN32(last_error_));
    }
    if (recovery_ready_) output.flags |= ipc::kWallpaperCapabilityRecoveryReady;
    if (recovery_ready_) output.flags |= ipc::kWallpaperCapabilitySupported;
    return output;
}

ipc::WallpaperStatusPayload WindowsWallpaperEngine::make_status(
    ipc::WallpaperState state, HRESULT result, DWORD error_code) noexcept {
    ipc::WallpaperStatusPayload output{};
    output.state = state;
    output.hresult = static_cast<std::uint32_t>(result);
    output.win32_error = error_code;
    if (wallpaper_) {
        UINT count = 0;
        if (SUCCEEDED(wallpaper_->GetMonitorDevicePathCount(&count))) {
            output.monitor_count = count;
        }
        COLORREF color = 0;
        if (SUCCEEDED(wallpaper_->GetBackgroundColor(&color))) {
            output.color_rgb =
                (static_cast<std::uint32_t>(GetRValue(color)) << 16)
                | (static_cast<std::uint32_t>(GetGValue(color)) << 8)
                | static_cast<std::uint32_t>(GetBValue(color));
        }
    }
    if (external_changes_preserved_) {
        output.flags |= ipc::kWallpaperStatusExternalChangesPreserved;
    }
    return output;
}

ipc::WallpaperStatusPayload WindowsWallpaperEngine::status() noexcept {
    if (!wallpaper_) {
        return make_status(ipc::WallpaperState::Unsupported,
            E_NOINTERFACE, last_error_);
    }
    if (!recovery_ready_) {
        return make_status(ipc::WallpaperState::Error,
            HRESULT_FROM_WIN32(last_error_), last_error_);
    }

    WallpaperJournalData data;
    DWORD error = ERROR_SUCCESS;
    if (!load_journal(data, error)) {
        return make_status(ipc::WallpaperState::Error,
            HRESULT_FROM_WIN32(error), error);
    }

    if (data.active) {
        bool wallpaper_external = false;
        bool color_external = false;
        if (!current_state_is_owned(data, wallpaper_external, color_external, error)) {
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }
        if (wallpaper_external || color_external) {
            external_changes_preserved_ = true;
            state_ = ipc::WallpaperState::ExternalChangesPreserved;
        }
    }

    return make_status(state_, S_OK);
}

ipc::WallpaperStatusPayload WindowsWallpaperEngine::apply_image(
    std::wstring_view path) noexcept {
    if (!wallpaper_ || !recovery_ready_) {
        return make_status(wallpaper_ ? ipc::WallpaperState::Error
                                     : ipc::WallpaperState::Unsupported,
            E_UNEXPECTED, recovery_ready_ ? ERROR_NOT_SUPPORTED : last_error_);
    }
    if (external_changes_preserved_) {
        return make_status(ipc::WallpaperState::ExternalChangesPreserved, S_OK);
    }
    if (path.empty() || path.size() > kMaximumStringChars
        || path.find(L'\0') != std::wstring_view::npos) {
        return make_status(ipc::WallpaperState::Error,
            E_INVALIDARG, ERROR_INVALID_PARAMETER);
    }

    try {
        const std::wstring native_path(path);
        if (!std::filesystem::path(native_path).is_absolute()) {
            return make_status(ipc::WallpaperState::Error,
                E_INVALIDARG, ERROR_INVALID_NAME);
        }
        const DWORD attributes = ::GetFileAttributesW(native_path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES
            || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            const DWORD error = attributes == INVALID_FILE_ATTRIBUTES
                ? ::GetLastError() : ERROR_DIRECTORY;
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }

        WallpaperJournalData data;
        DWORD error = ERROR_SUCCESS;
        if (!load_journal(data, error)) {
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }
        if (data.active) {
            bool wallpaper_external = false;
            bool color_external = false;
            if (!current_state_is_owned(data, wallpaper_external, color_external, error)) {
                return make_status(ipc::WallpaperState::Error,
                    HRESULT_FROM_WIN32(error), error);
            }
            if (wallpaper_external || color_external) {
                bool preserved = false;
                if (!restore_snapshot(data, preserved, error) || !clear_journal(error)) {
                    return make_status(ipc::WallpaperState::Error,
                        HRESULT_FROM_WIN32(error), error);
                }
                external_changes_preserved_ = true;
                state_ = ipc::WallpaperState::ExternalChangesPreserved;
                return make_status(state_, S_OK);
            }
        } else if (!capture_original(data, error)) {
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }
        if (std::find(data.owned_paths.begin(), data.owned_paths.end(), native_path)
            == data.owned_paths.end()) {
            if (data.owned_paths.size() >= kMaximumOwnedHistory) {
                data.owned_paths.erase(data.owned_paths.begin());
            }
            data.owned_paths.push_back(native_path);
        }
        data.applied_kind = kAppliedImage;
        data.applied_path = native_path;
        data.applied_confirmed = false;
        if (!save_journal(data, error)) {
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }

        HRESULT result = wallpaper_->SetWallpaper(nullptr, native_path.c_str());
        if (SUCCEEDED(result)) result = wallpaper_->Enable(TRUE);
        if (FAILED(result)) {
            return make_status(ipc::WallpaperState::Error, result, hresult_error(result));
        }
        data.applied_confirmed = true;
        if (!save_journal(data, error)) {
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }
        state_ = ipc::WallpaperState::ImageApplied;
        last_error_ = ERROR_SUCCESS;
        return make_status(state_, S_OK);
    } catch (...) {
        return make_status(ipc::WallpaperState::Error,
            E_OUTOFMEMORY, ERROR_NOT_ENOUGH_MEMORY);
    }
}

ipc::WallpaperStatusPayload WindowsWallpaperEngine::apply_solid_color(
    std::uint32_t rgb) noexcept {
    try {
    if (!wallpaper_ || !recovery_ready_) {
            return make_status(wallpaper_ ? ipc::WallpaperState::Error
                                         : ipc::WallpaperState::Unsupported,
                E_UNEXPECTED, recovery_ready_ ? ERROR_NOT_SUPPORTED : last_error_);
        }
        if (external_changes_preserved_) {
            return make_status(ipc::WallpaperState::ExternalChangesPreserved, S_OK);
        }
        if ((rgb & 0xff000000u) != 0) {
            return make_status(ipc::WallpaperState::Error,
                E_INVALIDARG, ERROR_INVALID_PARAMETER);
        }

        WallpaperJournalData data;
        DWORD error = ERROR_SUCCESS;
        if (!load_journal(data, error)) {
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }
        if (data.active) {
            bool wallpaper_external = false;
            bool color_external = false;
            if (!current_state_is_owned(data, wallpaper_external, color_external, error)) {
                return make_status(ipc::WallpaperState::Error,
                    HRESULT_FROM_WIN32(error), error);
            }
            if (wallpaper_external || color_external) {
                bool preserved = false;
                if (!restore_snapshot(data, preserved, error) || !clear_journal(error)) {
                    return make_status(ipc::WallpaperState::Error,
                        HRESULT_FROM_WIN32(error), error);
                }
                external_changes_preserved_ = true;
                state_ = ipc::WallpaperState::ExternalChangesPreserved;
                return make_status(state_, S_OK);
            }
        } else if (!capture_original(data, error)) {
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }

        const COLORREF solid_color = RGB((rgb >> 16) & 0xffu, (rgb >> 8) & 0xffu, rgb & 0xffu);
        if (std::find(data.owned_colors.begin(), data.owned_colors.end(), solid_color)
            == data.owned_colors.end()) {
            if (data.owned_colors.size() >= kMaximumOwnedHistory) {
                data.owned_colors.erase(data.owned_colors.begin());
            }
            data.owned_colors.push_back(solid_color);
        }
        data.applied_kind = kAppliedSolidColor;
        data.applied_color = solid_color;
        data.applied_path.clear();
        data.applied_confirmed = false;
        if (!save_journal(data, error)) {
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }

        HRESULT result = wallpaper_->SetBackgroundColor(data.applied_color);
        if (SUCCEEDED(result)) result = wallpaper_->Enable(FALSE);
        if (FAILED(result)) {
            return make_status(ipc::WallpaperState::Error, result, hresult_error(result));
        }
        data.applied_confirmed = true;
        if (!save_journal(data, error)) {
            return make_status(ipc::WallpaperState::Error,
                HRESULT_FROM_WIN32(error), error);
        }
        state_ = ipc::WallpaperState::SolidColorApplied;
        external_changes_preserved_ = false;
        last_error_ = ERROR_SUCCESS;
        return make_status(state_, S_OK);
    } catch (...) {
        return make_status(ipc::WallpaperState::Error,
            E_OUTOFMEMORY, ERROR_NOT_ENOUGH_MEMORY);
    }
}

ipc::WallpaperStatusPayload WindowsWallpaperEngine::restore() noexcept {
    if (!wallpaper_ || !recovery_ready_) {
        return make_status(wallpaper_ ? ipc::WallpaperState::Error
                                     : ipc::WallpaperState::Unsupported,
            E_UNEXPECTED, recovery_ready_ ? ERROR_NOT_SUPPORTED : last_error_);
    }

    WallpaperJournalData data;
    DWORD error = ERROR_SUCCESS;
    if (!load_journal(data, error)) {
        return make_status(ipc::WallpaperState::Error,
            HRESULT_FROM_WIN32(error), error);
    }
    if (!data.active) {
        const auto output = make_status(
            external_changes_preserved_
                ? ipc::WallpaperState::ExternalChangesPreserved
                : ipc::WallpaperState::Restored,
            S_OK);
        external_changes_preserved_ = false;
        state_ = ipc::WallpaperState::Restored;
        return output;
    }

    bool external_changes = false;
    if (!restore_snapshot(data, external_changes, error)) {
        last_error_ = error;
        return make_status(ipc::WallpaperState::Error,
            HRESULT_FROM_WIN32(error), error);
    }
    if (!clear_journal(error)) {
        last_error_ = error;
        return make_status(ipc::WallpaperState::Error,
            HRESULT_FROM_WIN32(error), error);
    }

    external_changes_preserved_ = external_changes;
    state_ = external_changes
        ? ipc::WallpaperState::ExternalChangesPreserved
        : ipc::WallpaperState::Restored;
    last_error_ = ERROR_SUCCESS;
    auto output = make_status(state_, S_OK);
    if (external_changes) {
        output.flags |= ipc::kWallpaperStatusExternalChangesPreserved;
    }
    external_changes_preserved_ = false;
    state_ = ipc::WallpaperState::Restored;
    return output;
}

} // namespace craybridge::windows
