#pragma once

#include <xamlOM.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <winrt/base.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Media.h>

#include <string_view>
#include <unordered_set>

#include "taskbar_tint_controller.h"

namespace craybridge::taskbar_tap {

struct VisualTreeWatcher :
    winrt::implements<VisualTreeWatcher, IVisualTreeServiceCallback2> {
    explicit VisualTreeWatcher(winrt::com_ptr<IUnknown> site,
        HANDLE ready_event);

    VisualTreeWatcher(const VisualTreeWatcher&) = delete;
    VisualTreeWatcher& operator=(const VisualTreeWatcher&) = delete;

    [[nodiscard]] HRESULT apply(std::uint32_t rgb, std::uint8_t alpha,
        std::uint32_t& count) noexcept;
    [[nodiscard]] HRESULT restore(std::uint32_t& count) noexcept;

private:
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation,
        VisualElement element, VisualMutationType mutation_type) override;
    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle element,
        VisualElementState state, LPCWSTR context) noexcept override;

    [[nodiscard]] winrt::Windows::UI::Xaml::FrameworkElement find_parent(
        std::wstring_view name,
        winrt::Windows::UI::Xaml::FrameworkElement element);

    template<class T>
    T from_handle(InstanceHandle handle) {
        winrt::Windows::Foundation::IInspectable object;
        winrt::check_hresult(m_diagnostics->GetIInspectableFromHandle(
            handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(object))));
        return object.as<T>();
    }

    winrt::com_ptr<IXamlDiagnostics> m_diagnostics;
    TaskbarTintController m_controller;
    std::unordered_set<InstanceHandle> m_xaml_sources;
    HANDLE m_ready_event = nullptr;
};

} // namespace craybridge::taskbar_tap
