#pragma once
#include <windows.h>
#include <msctf.h>
#include <wrl/client.h>

namespace snowdesktop::status_bar_input_method::detail
{
// Each reader stays in its own apartment. The bar's UI thread queries the
// current profile, while its worker only looks up descriptions by identity.
class ProfileReader
{
public:
    explicit ProfileReader(decltype(&CoCreateInstance) create = &CoCreateInstance) noexcept
        : create_(create) {}
    ProfileReader(const ProfileReader&) = delete;
    ProfileReader& operator=(const ProfileReader&) = delete;

    HRESULT Active(TF_INPUTPROCESSORPROFILE& active) noexcept
    {
        active = {};
        if (!manager_)
        {
            HRESULT result = EnsureProfiles();
            if (SUCCEEDED(result)) result = profiles_.As(&manager_);
            if (FAILED(result)) { Reset(); return result; }
        }
        const HRESULT result = manager_->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD, &active);
        if (result != S_OK) active = {};
        // S_FALSE is a valid "no active profile", not a broken interface.
        // Failed providers are discarded so the next sample can reconnect.
        if (FAILED(result)) Reset();
        return result;
    }

    HRESULT Description(const TF_INPUTPROCESSORPROFILE& active, BSTR* description) noexcept
    {
        if (!description) return E_POINTER;
        *description = nullptr;
        HRESULT result = EnsureProfiles();
        if (SUCCEEDED(result)) result = profiles_->GetLanguageProfileDescription(active.clsid,
            active.langid, active.guidProfile, description);
        if (FAILED(result)) Reset();
        return result;
    }

private:
    HRESULT EnsureProfiles() noexcept
    {
        return profiles_ ? S_OK : create_(CLSID_TF_InputProcessorProfiles, nullptr,
            CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&profiles_));
    }
    void Reset() noexcept { manager_.Reset(); profiles_.Reset(); }
    decltype(&CoCreateInstance) create_;
    Microsoft::WRL::ComPtr<ITfInputProcessorProfiles> profiles_;
    Microsoft::WRL::ComPtr<ITfInputProcessorProfileMgr> manager_;
};
}
