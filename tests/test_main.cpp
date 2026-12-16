#include <iostream>

bool run_color_value_tests();
bool run_ipc_protocol_tests();
bool run_windows_accent_engine_tests();
bool run_windows_appearance_engine_tests();
bool run_http_payload_tests();
bool run_taskbar_tap_protocol_tests();
bool run_recovery_journal_tests();
bool run_windows_wallpaper_journal_tests();

int main() {
    if (!run_color_value_tests()
        || !run_ipc_protocol_tests()
        || !run_windows_accent_engine_tests()
        || !run_windows_appearance_engine_tests()
        || !run_http_payload_tests()
        || !run_taskbar_tap_protocol_tests()
        || !run_recovery_journal_tests()
        || !run_windows_wallpaper_journal_tests()) {
        std::cerr << "Windows bridge tests failed.\n";
        return 1;
    }

    std::cout << "All Windows bridge tests passed.\n";
    return 0;
}
