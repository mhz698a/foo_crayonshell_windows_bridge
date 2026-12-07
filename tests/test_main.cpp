#include <iostream>

bool run_color_value_tests();

int main() {
    if (!run_color_value_tests()) {
        std::cerr << "Windows bridge tests failed.\n";
        return 1;
    }
    std::cout << "All Windows bridge foundation tests passed.\n";
    return 0;
}
