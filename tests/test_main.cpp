#include <iostream>

bool run_color_value_tests();
bool run_ipc_protocol_tests();
bool run_windows_accent_engine_tests();

int main() {
    if (!run_color_value_tests()
        || !run_ipc_protocol_tests()
        || !run_windows_accent_engine_tests()) {
        std::cerr << "Windows bridge tests failed.\n";
        return 1;
    }

    std::cout << "All Windows bridge tests passed.\n";
    return 0;
}
