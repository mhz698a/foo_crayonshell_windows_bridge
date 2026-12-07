// This TAP is adapted from the ExplorerTAP/XAML Diagnostics architecture in
// TranslucentTB 2026.4 (GPL-3.0); see third_party/TranslucentTB-2026.4/.
#include "taskbar_tint_controller.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace craybridge::taskbar_tap {
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxm = winrt::Windows::UI::Xaml::Media;
namespace wuxs = winrt::Windows::UI::Xaml::Shapes;

TaskbarTintController::TaskbarTintController()
    : dispatcher_(winrt::Windows::System::DispatcherQueue::GetForCurrentThread()) {}

TaskbarTintController::~TaskbarTintController() {
    for (auto& [handle, entry] : taskbars_) {
        try {
            if (entry.background && entry.fill_changed_token != 0) {
                entry.background.UnregisterPropertyChangedCallback(
                    wuxs::Shape::FillProperty(), entry.fill_changed_token);
            }
        } catch (...) {
        }
    }
}

TaskbarTintController::DispatchResult::~DispatchResult() {
    if (completed) ::CloseHandle(completed);
}

winrt::Windows::UI::Color TaskbarTintController::make_color(
    std::uint32_t rgb, std::uint8_t alpha) noexcept {
    winrt::Windows::UI::Color color{};
    color.A = alpha;
    color.R = static_cast<std::uint8_t>((rgb >> 16) & 0xff);
    color.G = static_cast<std::uint8_t>((rgb >> 8) & 0xff);
    color.B = static_cast<std::uint8_t>(rgb & 0xff);
    return color;
}

HRESULT TaskbarTintController::dispatch(
    std::function<HRESULT(std::uint32_t&)> action,
    std::uint32_t& taskbar_count) noexcept {
    taskbar_count = 0;
    if (!dispatcher_) return HRESULT_FROM_WIN32(ERROR_NOT_READY);

    std::shared_ptr<DispatchResult> result;
    try {
        result = std::make_shared<DispatchResult>();
        result->completed = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!result->completed) return HRESULT_FROM_WIN32(::GetLastError());

        if (!dispatcher_.TryEnqueue(
            [result, action = std::move(action)]() mutable {
                try {
                    result->status = action(result->count);
                } catch (...) {
                    result->status = winrt::to_hresult();
                }
                ::SetEvent(result->completed);
            })) {
            return HRESULT_FROM_WIN32(ERROR_NOT_READY);
        }
    } catch (...) {
        return E_OUTOFMEMORY;
    }

    const DWORD wait = ::WaitForSingleObject(result->completed, 2500);
    if (wait != WAIT_OBJECT_0) {
        return wait == WAIT_TIMEOUT
            ? HRESULT_FROM_WIN32(ERROR_TIMEOUT)
            : HRESULT_FROM_WIN32(::GetLastError());
    }
    taskbar_count = result->count;
    return result->status;
}

void TaskbarTintController::register_taskbar(
    std::uint64_t frame_handle, HWND window) {
    taskbars_[frame_handle].window = window;
}

void TaskbarTintController::register_background(
    std::uint64_t frame_handle, wuxs::Shape shape) {
    const auto found = taskbars_.find(frame_handle);
    if (found == taskbars_.end()) return;

    auto& entry = found->second;
    if (entry.background && entry.fill_changed_token != 0) {
        entry.background.UnregisterPropertyChangedCallback(
            wuxs::Shape::FillProperty(), entry.fill_changed_token);
    }

    entry.background = shape;
    entry.original_fill = shape.Fill();
    entry.applied_fill = nullptr;
    entry.original_fill_captured = true;
    entry.fill_changed_token = shape.RegisterPropertyChangedCallback(
        wuxs::Shape::FillProperty(),
        [this](const wux::DependencyObject& sender,
               const wux::DependencyProperty& property) {
            on_fill_changed(sender, property);
        });

    if (has_requested_color_ && entry.original_fill_captured) apply_to_registered(entry);
}

void TaskbarTintController::unregister_taskbar(std::uint64_t frame_handle) noexcept {
    const auto found = taskbars_.find(frame_handle);
    if (found == taskbars_.end()) return;

    auto& entry = found->second;
    try {
        if (entry.background && entry.fill_changed_token != 0) {
            entry.background.UnregisterPropertyChangedCallback(
                wuxs::Shape::FillProperty(), entry.fill_changed_token);
        }
    } catch (...) {
    }
    taskbars_.erase(found);
}

void TaskbarTintController::on_fill_changed(
    const wux::DependencyObject& sender,
    const wux::DependencyProperty&) {
    for (auto& [handle, entry] : taskbars_) {
        if (winrt::get_abi(entry.background) == winrt::get_abi(sender)) {
            const auto current_fill = entry.background.Fill();
            if (current_fill == entry.applied_fill) return;

            // Windows may replace its taskbar background Brush when it rebuilds
            // XAML or applies its own theme. Capture that new baseline before
            // reapplying our requested tint.
            entry.original_fill = current_fill;
            entry.original_fill_captured = true;
            if (has_requested_color_ && entry.original_fill_captured) {
                apply_to_registered(entry);
            }
            return;
        }
    }
}

void TaskbarTintController::apply_to_registered(TaskbarEntry& entry) {
    if (!entry.background || !entry.original_fill_captured) return;
    wuxm::SolidColorBrush brush(make_color(requested_rgb_, requested_alpha_));
    entry.applied_fill = brush;
    entry.background.Fill(brush);
}

HRESULT TaskbarTintController::apply(
    std::uint32_t rgb, std::uint8_t alpha,
    std::uint32_t& taskbar_count) noexcept {
    if ((rgb & 0xff000000u) != 0) return E_INVALIDARG;
    return dispatch([this, rgb, alpha](std::uint32_t& count) -> HRESULT {
        requested_rgb_ = rgb;
        requested_alpha_ = alpha;
        has_requested_color_ = true;
        for (auto& [handle, entry] : taskbars_) {
            if (entry.background && entry.original_fill_captured) {
                apply_to_registered(entry);
                ++count;
            }
        }
        return count == 0 ? HRESULT_FROM_WIN32(ERROR_IO_PENDING) : S_OK;
    }, taskbar_count);
}

HRESULT TaskbarTintController::restore(std::uint32_t& taskbar_count) noexcept {
    return dispatch([this](std::uint32_t& count) -> HRESULT {
        has_requested_color_ = false;
        for (auto& [handle, entry] : taskbars_) {
            if (entry.background && entry.original_fill_captured) {
                entry.applied_fill = nullptr;
                entry.background.Fill(entry.original_fill);
                ++count;
            }
        }
        return S_OK;
    }, taskbar_count);
}

} // namespace craybridge::taskbar_tap
