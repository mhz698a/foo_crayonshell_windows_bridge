// This TAP is adapted from the ExplorerTAP/XAML Diagnostics architecture in
// TranslucentTB 2026.4 (GPL-3.0); see third_party/TranslucentTB-2026.4/.
#include "visual_tree_watcher.h"

#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <oleauto.h>

#include <thread>

namespace craybridge::taskbar_tap {
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxh = winrt::Windows::UI::Xaml::Hosting;
namespace wuxs = winrt::Windows::UI::Xaml::Shapes;

namespace {
struct BstrHolder {
    BSTR value = nullptr;
    ~BstrHolder() { if (value) ::SysFreeString(value); }
};
}

VisualTreeWatcher::VisualTreeWatcher(winrt::com_ptr<IUnknown> site, HANDLE ready_event)
    : m_diagnostics(site.as<IXamlDiagnostics>()), m_controller(),
      m_ready_event(ready_event) {
    std::thread([self = get_strong()] {
        HRESULT advise_result = E_FAIL;
        try {
            advise_result =
                self->m_diagnostics.as<IVisualTreeService3>()->AdviseVisualTreeChange(self.get());
        } catch (...) {
            advise_result = winrt::to_hresult();
        }
        if (self->m_ready_event) ::SetEvent(self->m_ready_event);
        if (FAILED(advise_result)) {
            OutputDebugStringA(
                "CrayonShell Explorer TAP: AdviseVisualTreeChange failed.\\n");
        }
    }).detach();
}

HRESULT VisualTreeWatcher::apply(
    std::uint32_t rgb, std::uint8_t alpha, std::uint32_t& count) noexcept {
    return m_controller.apply(rgb, alpha, count);
}

HRESULT VisualTreeWatcher::restore(std::uint32_t& count) noexcept {
    return m_controller.restore(count);
}

HRESULT STDMETHODCALLTYPE VisualTreeWatcher::OnVisualTreeChange(
    ParentChildRelation relation, VisualElement element,
    VisualMutationType mutation_type) try {
    BstrHolder file_name{element.SrcInfo.FileName};
    BstrHolder hash{element.SrcInfo.Hash};
    BstrHolder name{element.Name};
    BstrHolder type{element.Type};

    switch (mutation_type) {
    case Add: {
        const std::wstring_view type_view{type.value, type.value ? ::SysStringLen(type.value) : 0};
        if (type_view == winrt::name_of<wuxh::DesktopWindowXamlSource>()) {
            m_xaml_sources.insert(element.Handle);
        } else if (type_view == L"Taskbar.TaskbarFrame") {
            const auto root_content =
                from_handle<wux::UIElement>(element.Handle).XamlRoot().Content();
            for (auto it = m_xaml_sources.begin(); it != m_xaml_sources.end(); ++it) {
                const auto source = from_handle<wuxh::DesktopWindowXamlSource>(*it);
                wux::UIElement content{nullptr};
                try {
                    content = source.Content();
                } catch (const winrt::hresult_wrong_thread&) {
                    continue;
                }
                if (content == root_content) {
                    const auto native_source = source.as<IDesktopWindowXamlSourceNative>();
                    HWND hwnd = nullptr;
                    winrt::check_hresult(native_source->get_WindowHandle(&hwnd));
                    m_controller.register_taskbar(element.Handle, hwnd);
                    m_xaml_sources.erase(it);
                    break;
                }
            }
        } else if (type_view == winrt::name_of<wuxs::Rectangle>()) {
            const std::wstring_view name_view{
                name.value, name.value ? ::SysStringLen(name.value) : 0};
            if (name_view == L"BackgroundFill") {
                auto parent = find_parent(
                    L"TaskbarFrame",
                    from_handle<wux::FrameworkElement>(relation.Parent));
                if (parent) {
                    InstanceHandle frame_handle = 0;
                    winrt::check_hresult(m_diagnostics->GetHandleFromIInspectable(
                        static_cast<::IInspectable*>(winrt::get_abi(parent)),
                        &frame_handle));
                    m_controller.register_background(
                        frame_handle, from_handle<wuxs::Rectangle>(element.Handle));
                }
            }
        }
        break;
    }
    case Remove:
        m_controller.unregister_taskbar(element.Handle);
        m_xaml_sources.erase(element.Handle);
        break;
    default:
        break;
    }
    return S_OK;
} catch (...) {
    return winrt::to_hresult();
}

HRESULT STDMETHODCALLTYPE VisualTreeWatcher::OnElementStateChanged(
    InstanceHandle, VisualElementState, LPCWSTR) noexcept {
    return S_OK;
}

wux::FrameworkElement VisualTreeWatcher::find_parent(
    std::wstring_view name, wux::FrameworkElement element) {
    const auto parent =
        wux::Media::VisualTreeHelper::GetParent(element).try_as<wux::FrameworkElement>();
    if (!parent) return nullptr;
    if (parent.Name() == name) return parent;
    return find_parent(name, parent);
}

} // namespace craybridge::taskbar_tap
