#include "../src/agent/windows_wallpaper_engine.h"

#include <cstdint>
#include <iostream>
#include <vector>

using namespace craybridge::windows;

namespace {

bool expect(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << "FAILED: " << message << '\n';
    return false;
}

WallpaperJournalData sample_image_journal() {
    WallpaperJournalData data;
    data.active = true;
    data.applied_confirmed = false;
    data.slideshow_configured = false;
    data.desktop_enabled = true;
    data.slideshow_options = 3;
    data.slideshow_tick = 45000;
    data.background_color = RGB(12, 34, 56);
    data.position = DWPOS_FILL;
    data.applied_kind = 1;
    data.applied_color = RGB(90, 80, 70);
    data.applied_path = L"C:\\CrayonShell\\backgrounds\\current-wallpaper.jpg";
    data.owned_paths = {
        L"C:\\CrayonShell\\backgrounds\\previous-wallpaper.png",
        data.applied_path
    };
    data.owned_colors = {
        RGB(1, 2, 3),
        RGB(90, 80, 70)
    };
    data.monitors.push_back({
        L"\\\\?\\DISPLAY#DISPLAY-A#1234",
        L"C:\\Users\\Public\\Pictures\\original-wallpaper.jpg"
    });
    return data;
}

WallpaperJournalData sample_solid_journal() {
    auto data = sample_image_journal();
    data.applied_kind = 2;
    data.applied_color = RGB(24, 48, 72);
    data.applied_path.clear();
    data.owned_colors.push_back(data.applied_color);
    return data;
}

bool equal_journal(
    const WallpaperJournalData& left,
    const WallpaperJournalData& right) {
    if (left.active != right.active
        || left.applied_confirmed != right.applied_confirmed
        || left.slideshow_configured != right.slideshow_configured
        || left.desktop_enabled != right.desktop_enabled
        || left.slideshow_options != right.slideshow_options
        || left.slideshow_tick != right.slideshow_tick
        || left.background_color != right.background_color
        || left.position != right.position
        || left.applied_kind != right.applied_kind
        || left.applied_color != right.applied_color
        || left.applied_path != right.applied_path
        || left.owned_paths != right.owned_paths
        || left.owned_colors != right.owned_colors
        || left.monitors.size() != right.monitors.size()
        || left.slideshow_items != right.slideshow_items) {
        return false;
    }

    for (std::size_t index = 0; index < left.monitors.size(); ++index) {
        if (left.monitors[index].monitor_id != right.monitors[index].monitor_id
            || left.monitors[index].wallpaper_path != right.monitors[index].wallpaper_path) {
            return false;
        }
    }
    return true;
}

bool round_trip(const WallpaperJournalData& expected, const char* label) {
    std::vector<std::uint8_t> bytes;
    WallpaperJournalData actual;
    if (!encode_wallpaper_journal(expected, bytes)) {
        std::cerr << "FAILED: " << label << " journal should serialize\n";
        return false;
    }
    if (!decode_wallpaper_journal(bytes, actual)) {
        std::cerr << "FAILED: " << label << " journal should deserialize\n";
        return false;
    }
    return expect(equal_journal(expected, actual), label);
}

} // namespace

bool run_windows_wallpaper_journal_tests() {
    bool passed = true;
    passed &= round_trip(sample_image_journal(),
        "image journal round-trip must preserve path before owned counters");
    passed &= round_trip(sample_solid_journal(),
        "solid-color journal round-trip must preserve an empty applied path");

    auto invalid = sample_image_journal();
    std::vector<std::uint8_t> corrupted;
    if (encode_wallpaper_journal(invalid, corrupted) && corrupted.size() > 20) {
        corrupted.back() ^= 0x01u;
        WallpaperJournalData output;
        passed &= expect(!decode_wallpaper_journal(corrupted, output),
            "journal decoder must reject a checksum mismatch");
    } else {
        passed &= expect(false, "journal should serialize before checksum validation");
    }

    if (!passed) std::cerr << "Wallpaper journal tests failed.\n";
    return passed;
}
