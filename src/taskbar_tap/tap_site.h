#pragma once

#include <Windows.h>
#include <ocidl.h>
#include <mutex>
#include <winrt/base.h>

#include "visual_tree_watcher.h"

namespace craybridge::taskbar_tap {

class TapSite : public winrt::implements<TapSite, IObjectWithSite, winrt::non_agile> {
public:
    static DWORD WINAPI install(void* parameter) noexcept;
    static void set_module(HINSTANCE module) noexcept;
    static winrt::com_ptr<VisualTreeWatcher> get_watcher() noexcept;

private:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) override;
    HRESULT STDMETHODCALLTYPE GetSite(REFIID iid, void** site) noexcept override;

    static HINSTANCE s_module;
    static std::mutex s_watcher_mutex;
    static winrt::com_ptr<VisualTreeWatcher> s_watcher;
    winrt::com_ptr<IUnknown> m_site;
};

} // namespace craybridge::taskbar_tap
