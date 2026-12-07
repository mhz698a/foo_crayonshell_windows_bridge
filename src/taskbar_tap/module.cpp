// This TAP is adapted from the ExplorerTAP/XAML Diagnostics architecture in
// TranslucentTB 2026.4 (GPL-3.0); see third_party/TranslucentTB-2026.4/.
#include "constants.h"
#include "tap_site.h"

#include <combaseapi.h>
#include <winrt/base.h>

namespace {
template<class T>
struct SimpleFactory final : winrt::implements<SimpleFactory<T>, IClassFactory, winrt::non_agile> {
    HRESULT STDMETHODCALLTYPE CreateInstance(
        IUnknown* outer, REFIID iid, void** object) noexcept override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        try {
            return winrt::make<T>().as(iid, object);
        } catch (...) {
            return winrt::to_hresult();
        }
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override {
        // XAML Diagnostics owns the site for the Explorer process lifetime.
        // DllCanUnloadNow below keeps this module pinned until Explorer exits.
        return S_OK;
    }
};
}

extern "C" __declspec(dllexport) HRESULT WINAPI DllGetClassObject(
    REFCLSID clsid, REFIID iid, void** object) noexcept {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (clsid != craybridge::taskbar_tap::kTapSiteClsid) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    try {
        return winrt::make<SimpleFactory<craybridge::taskbar_tap::TapSite>>()
            .as(iid, object);
    } catch (...) {
        return winrt::to_hresult();
    }
}

extern "C" __declspec(dllexport) HRESULT WINAPI DllCanUnloadNow() noexcept {
    return S_FALSE;
}
