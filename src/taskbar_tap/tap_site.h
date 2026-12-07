#pragma once

#include <Windows.h>
#include <ocidl.h>
#include <winrt/base.h>

#include "visual_tree_watcher.h"

namespace craybridge::taskbar_tap {

class TapSite final : public winrt::implements<TapSite, IObjectWithSite, winrt::non_agile> {
public:
    static DWORD WINAPI install(void* parameter) noexcept;
    static void set_module(HINSTANCE module) noexcept;
    static void set_ready_event(HANDLE event) noexcept;
    static winrt::com_ptr<VisualTreeWatcher> get_watcher() noexcept;

private:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) override;
    HRESULT STDMETHODCALLTYPE GetSite(REFIID iid, void** site) noexcept override;

    static HINSTANCE s_module;
    static HANDLE s_ready_event;
    static winrt::weak_ref<VisualTreeWatcher> s_watcher;
    winrt::com_ptr<IUnknown> m_site;
};

} // namespace craybridge::taskbar_tap
