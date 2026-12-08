#pragma once

#include <Windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <winrt/Windows.UI.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <string_view>

namespace craybridge::taskbar_tap {

class TaskbarTintController final {
public:
    TaskbarTintController();

    ~TaskbarTintController();

    TaskbarTintController(const TaskbarTintController&) = delete;
    TaskbarTintController& operator=(const TaskbarTintController&) = delete;

    void register_taskbar(std::uint64_t frame_handle, HWND window);
    void register_background(
        std::uint64_t frame_handle,
        winrt::Windows::UI::Xaml::Shapes::Shape shape);
    void unregister_taskbar(std::uint64_t frame_handle) noexcept;

    [[nodiscard]] HRESULT apply(std::uint32_t rgb, std::uint8_t alpha,
        std::uint32_t& taskbar_count) noexcept;
    [[nodiscard]] HRESULT restore(std::uint32_t& taskbar_count) noexcept;

private:
    struct CallbackLifetime {
        std::recursive_mutex mutex;
        TaskbarTintController* owner = nullptr;
    };

    struct TaskbarEntry {
        HWND window = nullptr;
        winrt::Windows::UI::Xaml::Shapes::Shape background{nullptr};
        winrt::Windows::UI::Xaml::Media::Brush original_fill{nullptr};
        winrt::Windows::UI::Xaml::Media::Brush applied_fill{nullptr};
        bool original_fill_captured = false;
        std::int64_t fill_changed_token = 0;
    };

    struct DispatchResult {
        HANDLE completed = nullptr;
        HRESULT status = E_FAIL;
        std::uint32_t count = 0;
        std::atomic<bool> cancelled{false};
        ~DispatchResult();
    };

    [[nodiscard]] HRESULT dispatch(
        std::wstring_view operation,
        std::function<HRESULT(std::uint32_t&)> action,
        std::uint32_t& taskbar_count) noexcept;
    void on_fill_changed(
        const winrt::Windows::UI::Xaml::DependencyObject& sender,
        const winrt::Windows::UI::Xaml::DependencyProperty& property);
    void apply_to_registered(TaskbarEntry& entry);
    static winrt::Windows::UI::Color make_color(
        std::uint32_t rgb, std::uint8_t alpha) noexcept;

    winrt::Windows::System::DispatcherQueue dispatcher_{nullptr};
    std::shared_ptr<CallbackLifetime> callback_lifetime_;
    std::unordered_map<std::uint64_t, TaskbarEntry> taskbars_;
    bool has_requested_color_ = false;
    std::uint32_t requested_rgb_ = 0;
    std::uint8_t requested_alpha_ = 255;
};

} // namespace craybridge::taskbar_tap
