// This TAP is adapted from the ExplorerTAP/XAML Diagnostics architecture in
// TranslucentTB 2026.4 (GPL-3.0); see third_party/TranslucentTB-2026.4/.
#include "taskbar_tint_controller.h"
#include "../shared/event_log.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

namespace craybridge::taskbar_tap {
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxm = winrt::Windows::UI::Xaml::Media;
namespace wuxs = winrt::Windows::UI::Xaml::Shapes;

TaskbarTintController::TaskbarTintController()
    : dispatcher_(winrt::Windows::System::DispatcherQueue::GetForCurrentThread()),
      callback_lifetime_(std::make_shared<CallbackLifetime>()) {
    callback_lifetime_->owner = this;
}

TaskbarTintController::~TaskbarTintController() {
    // Invalidate queued dispatcher work and property-change callbacks before
    // releasing the XAML elements they may otherwise access.
    if (callback_lifetime_) {
        std::lock_guard<std::recursive_mutex> lock(callback_lifetime_->mutex);
        callback_lifetime_->owner = nullptr;
    }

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
    std::wstring_view operation,
    std::function<HRESULT(std::uint32_t&)> action,
    std::uint32_t& taskbar_count) noexcept {
    taskbar_count = 0;
    if (!dispatcher_) {
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"ExplorerTAP", L"dispatch-taskbar-operation", ERROR_NOT_READY,
            HRESULT_FROM_WIN32(ERROR_NOT_READY), ::GetCurrentProcessId(),
            L"DispatcherQueue::GetForCurrentThread returned no queue for the taskbar XAML controller.");
        return HRESULT_FROM_WIN32(ERROR_NOT_READY);
    }

    std::shared_ptr<DispatchResult> result;
    const std::weak_ptr<CallbackLifetime> lifetime = callback_lifetime_;
    try {
        result = std::make_shared<DispatchResult>();
        result->completed = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!result->completed) return HRESULT_FROM_WIN32(::GetLastError());

        if (!dispatcher_.TryEnqueue(
            [result, lifetime, action = std::move(action)]() mutable {
                const auto callback_lifetime = lifetime.lock();
                if (!callback_lifetime
                    || result->cancelled.load(std::memory_order_acquire)) {
                    result->status = HRESULT_FROM_WIN32(ERROR_CANCELLED);
                    ::SetEvent(result->completed);
                    return;
                }

                std::lock_guard<std::recursive_mutex> lifetime_lock(
                    callback_lifetime->mutex);
                if (!callback_lifetime->owner
                    || result->cancelled.load(std::memory_order_acquire)) {
                    result->status = HRESULT_FROM_WIN32(ERROR_CANCELLED);
                    ::SetEvent(result->completed);
                    return;
                }

                try {
                    result->status = action(result->count);
                } catch (...) {
                    result->status = winrt::to_hresult();
                    craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                        L"ExplorerTAP", L"dispatcher-taskbar-action", ERROR_SUCCESS,
                        result->status, ::GetCurrentProcessId(),
                        L"A queued taskbar operation threw while executing on the XAML DispatcherQueue.");
                }
                ::SetEvent(result->completed);
            })) {
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"enqueue-taskbar-dispatcher-operation", ERROR_NOT_READY,
                HRESULT_FROM_WIN32(ERROR_NOT_READY), ::GetCurrentProcessId(),
                L"DispatcherQueue::TryEnqueue rejected the requested taskbar brush operation.");
            return HRESULT_FROM_WIN32(ERROR_NOT_READY);
        }
    } catch (...) {
        return E_OUTOFMEMORY;
    }

    const auto wait_started = std::chrono::steady_clock::now();
    constexpr DWORD kDispatcherWaitTimeoutMs = 2500;
    const DWORD wait = ::WaitForSingleObject(result->completed, kDispatcherWaitTimeoutMs);
    if (wait != WAIT_OBJECT_0) {
        const DWORD wait_error = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ::GetLastError();
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - wait_started).count();
        if (wait == WAIT_TIMEOUT) {
            // The dispatcher may still own the queued closure. Mark it
            // cancelled so it cannot execute a stale operation after this
            // request has already timed out.
            result->cancelled.store(true, std::memory_order_release);
            try {
                const std::wstring details = L"operation=" + std::wstring(operation)
                    + L"; waitDurationMs=" + std::to_wstring(elapsed_ms)
                    + L"; waitTimeoutMs=" + std::to_wstring(kDispatcherWaitTimeoutMs)
                    + L"; queuedWorkCancelled=true";
                craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                    L"ExplorerTAP", L"wait-for-taskbar-dispatcher", ERROR_TIMEOUT,
                    HRESULT_FROM_WIN32(ERROR_TIMEOUT), ::GetCurrentProcessId(), details);
            } catch (...) {
                ::OutputDebugStringW(L"CrayonShell ExplorerTAP: dispatcher timeout logging failed.\n");
            }
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
        try {
            const std::wstring details = L"operation=" + std::wstring(operation)
                + L"; waitResult=" + std::to_wstring(wait)
                + L"; win32Error=" + std::to_wstring(wait_error)
                + L"; waitDurationMs=" + std::to_wstring(elapsed_ms);
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"wait-for-taskbar-dispatcher", wait_error,
                HRESULT_FROM_WIN32(wait_error), ::GetCurrentProcessId(), details);
        } catch (...) {
            ::OutputDebugStringW(L"CrayonShell ExplorerTAP: dispatcher wait logging failed.\n");
        }
        return HRESULT_FROM_WIN32(wait_error);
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
    // Property-change notifications can outlive the visual-tree event that
    // registered them. Use a guarded weak lifetime instead of retaining a raw
    // controller pointer in a delegate owned by Explorer's XAML tree.
    const std::weak_ptr<CallbackLifetime> lifetime = callback_lifetime_;
    entry.fill_changed_token = shape.RegisterPropertyChangedCallback(
        wuxs::Shape::FillProperty(),
        [lifetime](const wux::DependencyObject& sender,
                   const wux::DependencyProperty& property) {
            const auto callback_lifetime = lifetime.lock();
            if (!callback_lifetime) return;

            std::lock_guard<std::recursive_mutex> lock(callback_lifetime->mutex);
            if (callback_lifetime->owner) {
                try {
                    callback_lifetime->owner->on_fill_changed(sender, property);
                } catch (...) {
                    const HRESULT error = winrt::to_hresult();
                    craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                        L"ExplorerTAP", L"taskbar-background-property-callback", ERROR_SUCCESS,
                        error, ::GetCurrentProcessId(),
                        L"Shape.Fill property-change callback failed while reconciling a Windows brush replacement.");
                }
            }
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
    return dispatch(L"apply", [this, rgb, alpha](std::uint32_t& count) -> HRESULT {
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
    return dispatch(L"restore", [this](std::uint32_t& count) -> HRESULT {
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
