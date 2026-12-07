#include <iostream>
#include <string_view>

#include "../shared/version.h"

namespace {
constexpr int kNotImplementedExitCode = 2;
}

int wmain(int argc, wchar_t* argv[]) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--version") {
        std::cout
            << "CrayonShell.WindowsAgent "
            << CRAYONSHELL_WINDOWS_BRIDGE_VERSION
            << " (protocol "
            << craybridge::windows::kAgentProtocolMajor
            << "."
            << craybridge::windows::kAgentProtocolMinor
            << ")\n";
        return 0;
    }

    // Stage 1 only: this executable does not attach to Explorer, edit the
    // registry or run as a background process until IPC and recovery exist.
    std::cerr
        << "CrayonShell.WindowsAgent is not active yet. "
        << "Only --version is available in this build.\n";
    return kNotImplementedExitCode;
}
