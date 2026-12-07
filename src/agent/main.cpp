#include <Windows.h>

#include <iostream>
#include <string_view>

#include "../shared/agent_ipc_protocol.h"
#include "../shared/version.h"

namespace {

constexpr int kInvalidArgumentsExitCode = 2;
constexpr int kPipeFailureExitCode = 3;
constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\CrayonShellWindowsBridge_";

bool read_all(HANDLE pipe, void* destination, DWORD size) noexcept {
    auto* bytes = static_cast<unsigned char*>(destination);
    DWORD offset = 0;
    while (offset < size) {
        DWORD received = 0;
        if (!::ReadFile(pipe, bytes + offset, size - offset, &received, nullptr)
            || received == 0) {
            return false;
        }
        offset += received;
    }
    return true;
}

bool write_all(HANDLE pipe, const void* source, DWORD size) noexcept {
    const auto* bytes = static_cast<const unsigned char*>(source);
    DWORD offset = 0;
    while (offset < size) {
        DWORD written = 0;
        if (!::WriteFile(pipe, bytes + offset, size - offset, &written, nullptr)
            || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

bool send_message(HANDLE pipe, craybridge::windows::ipc::MessageType type) noexcept {
    const auto frame = craybridge::windows::ipc::make_frame(type);
    return write_all(pipe, &frame, sizeof(frame));
}

bool is_expected_pipe(std::wstring_view name) noexcept {
    constexpr std::wstring_view prefix{kPipePrefix};
    return name.size() > prefix.size()
        && name.substr(0, prefix.size()) == prefix
        && name.find_first_of(L"\\r\\n\\t") == std::wstring_view::npos;
}

int run_agent(std::wstring_view pipe_name) {
    if (!is_expected_pipe(pipe_name)) {
        std::wcerr << L"Invalid bridge pipe name.\\n";
        return kInvalidArgumentsExitCode;
    }

    std::wstring name(pipe_name);
    if (!::WaitNamedPipeW(name.c_str(), 5000)) {
        std::wcerr << L"Bridge pipe was not available.\\n";
        return kPipeFailureExitCode;
    }

    HANDLE pipe = ::CreateFileW(
        name.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        std::wcerr << L"Unable to connect to the bridge pipe.\\n";
        return kPipeFailureExitCode;
    }

    DWORD mode = PIPE_READMODE_BYTE;
    if (!::SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)
        || !send_message(pipe, craybridge::windows::ipc::MessageType::Hello)) {
        ::CloseHandle(pipe);
        return kPipeFailureExitCode;
    }

    int exit_code = 0;
    for (;;) {
        craybridge::windows::ipc::FrameHeader request{};
        if (!read_all(pipe, &request, sizeof(request))
            || !craybridge::windows::ipc::is_valid_frame(request)) {
            exit_code = kPipeFailureExitCode;
            break;
        }

        using craybridge::windows::ipc::MessageType;
        switch (request.type) {
        case MessageType::Ping:
            if (!send_message(pipe, MessageType::Pong)) {
                exit_code = kPipeFailureExitCode;
            }
            break;

        case MessageType::Shutdown:
            if (!send_message(pipe, MessageType::Acknowledgement)) {
                exit_code = kPipeFailureExitCode;
            }
            ::CloseHandle(pipe);
            return exit_code;

        default:
            exit_code = kPipeFailureExitCode;
            break;
        }

        if (exit_code != 0) break;
    }

    ::CloseHandle(pipe);
    return exit_code;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--version") {
        std::wcout
            << L"CrayonShell.WindowsAgent "
            << CRAYONSHELL_WINDOWS_BRIDGE_VERSION
            << L" (protocol "
            << craybridge::windows::kAgentProtocolMajor
            << L"."
            << craybridge::windows::kAgentProtocolMinor
            << L")\\n";
        return 0;
    }

    if (argc == 3 && std::wstring_view(argv[1]) == L"--pipe") {
        return run_agent(argv[2]);
    }

    std::wcerr
        << L"Usage: CrayonShell.WindowsAgent.exe --version | --pipe <local-pipe>\\n";
    return kInvalidArgumentsExitCode;
}
