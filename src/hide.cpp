// Hides native gamepads from the game only. Everything here patches the EXE's
// import table, so SDL (inside this DLL) and system DLLs are left untouched.
#define DIRECTINPUT_VERSION 0x0800
#include "common.h"
#include <dinput.h>
extern "C" {
#include <hidsdi.h>
}
#include <cstring>
#include <new>
#include <vector>

namespace {

// ---- IAT patching ----

bool PatchIAT(const char* dll, const char* func, void* hook, void** original)
{
    auto base = (BYTE*)GetModuleHandleW(nullptr);
    auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;

    for (auto d = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); d->Name; ++d) {
        if (_stricmp((const char*)(base + d->Name), dll) != 0 || !d->OriginalFirstThunk) continue;
        auto names = (IMAGE_THUNK_DATA*)(base + d->OriginalFirstThunk);
        auto iat = (IMAGE_THUNK_DATA*)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++iat) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto by = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((const char*)by->Name, func) != 0) continue;
            DWORD old;
            if (!VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) return false;
            *original = (void*)iat->u1.Function;
            iat->u1.Function = (ULONG_PTR)hook;
            VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
            return true;
        }
    }
    return false;
}

// ---- DirectInput: wrapper object that skips game controllers in enumeration ----

bool IsPad(DWORD devType)
{
    const DWORD t = GET_DIDEVICE_TYPE(devType);
    return t != DI8DEVTYPE_MOUSE && t != DI8DEVTYPE_KEYBOARD &&
           t != DI8DEVTYPE_DEVICE && t != DI8DEVTYPE_SCREENPOINTER;
}

struct EnumCtx { LPDIENUMDEVICESCALLBACKW cb; void* ref; };

BOOL CALLBACK EnumFilter(LPCDIDEVICEINSTANCEW inst, LPVOID ref)
{
    auto c = (EnumCtx*)ref;
    return IsPad(inst->dwDevType) ? DIENUM_CONTINUE : c->cb(inst, c->ref);
}

struct SemCtx { LPDIENUMDEVICESBYSEMANTICSCBW cb; void* ref; };

BOOL CALLBACK SemFilter(LPCDIDEVICEINSTANCEW inst, LPDIRECTINPUTDEVICE8W dev,
                        DWORD flags, DWORD remaining, LPVOID ref)
{
    auto c = (SemCtx*)ref;
    return IsPad(inst->dwDevType) ? DIENUM_CONTINUE : c->cb(inst, dev, flags, remaining, c->ref);
}

class DInputProxy final : public IDirectInput8W {
    IDirectInput8W* real;
    LONG refs = 1;
public:
    explicit DInputProxy(IDirectInput8W* r) : real(r) {}

    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (IsEqualGUID(iid, IID_IUnknown) || IsEqualGUID(iid, IID_IDirectInput8W)) {
            *out = this; AddRef(); return S_OK;
        }
        return real->QueryInterface(iid, out);
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs); }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG n = InterlockedDecrement(&refs);
        if (!n) { real->Release(); delete this; }
        return n;
    }
    STDMETHODIMP CreateDevice(REFGUID g, LPDIRECTINPUTDEVICE8W* d, LPUNKNOWN u) override {
        return real->CreateDevice(g, d, u);
    }
    STDMETHODIMP EnumDevices(DWORD type, LPDIENUMDEVICESCALLBACKW cb, LPVOID ref, DWORD flags) override {
        if (!cb) return DIERR_INVALIDPARAM;
        EnumCtx c{cb, ref};
        return real->EnumDevices(type, EnumFilter, &c, flags);
    }
    STDMETHODIMP GetDeviceStatus(REFGUID g) override { return real->GetDeviceStatus(g); }
    STDMETHODIMP RunControlPanel(HWND w, DWORD f) override { return real->RunControlPanel(w, f); }
    STDMETHODIMP Initialize(HINSTANCE h, DWORD v) override { return real->Initialize(h, v); }
    STDMETHODIMP FindDevice(REFGUID g, LPCWSTR n, LPGUID out) override {
        return real->FindDevice(g, n, out);
    }
    STDMETHODIMP EnumDevicesBySemantics(LPCWSTR user, LPDIACTIONFORMATW fmt,
            LPDIENUMDEVICESBYSEMANTICSCBW cb, LPVOID ref, DWORD flags) override {
        if (!cb) return DIERR_INVALIDPARAM;
        SemCtx c{cb, ref};
        return real->EnumDevicesBySemantics(user, fmt, SemFilter, &c, flags);
    }
    STDMETHODIMP ConfigureDevices(LPDICONFIGUREDEVICESCALLBACK cb, LPDICONFIGUREDEVICESPARAMSW p,
                                  DWORD flags, LPVOID ref) override {
        return real->ConfigureDevices(cb, p, flags, ref);
    }
};

using DI8Create_t = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
DI8Create_t oDI8Create;

HRESULT WINAPI hkDI8Create(HINSTANCE h, DWORD ver, REFIID iid, LPVOID* out, LPUNKNOWN outer)
{
    const HRESULT hr = oDI8Create(h, ver, iid, out, outer);
    if (SUCCEEDED(hr) && out && *out && IsEqualGUID(iid, IID_IDirectInput8W)) {
        if (auto* p = new (std::nothrow) DInputProxy((IDirectInput8W*)*out)) {
            *out = static_cast<IDirectInput8W*>(p);
            Log("DirectInput8Create wrapped");
        }
    } else {
        Log("DirectInput8Create passed through (hr=%08lx)", hr);
    }
    return hr;
}

// ---- HID: gamepads fail to identify ----

using GetAttr_t = BOOLEAN(WINAPI*)(HANDLE, PHIDD_ATTRIBUTES);
using GetPrep_t = BOOLEAN(WINAPI*)(HANDLE, PHIDP_PREPARSED_DATA*);
GetAttr_t oGetAttr;
GetPrep_t oGetPrep;

bool IsPadHandle(HANDLE h)
{
    // Resolved at run time so these calls bypass our own hooks.
    static HMODULE hid = GetModuleHandleW(L"hid.dll");
    static auto getPrep = (GetPrep_t)(void*)GetProcAddress(hid, "HidD_GetPreparsedData");
    static auto freePrep = (BOOLEAN(WINAPI*)(PHIDP_PREPARSED_DATA))(void*)GetProcAddress(hid, "HidD_FreePreparsedData");
    static auto getCaps = (NTSTATUS(WINAPI*)(PHIDP_PREPARSED_DATA, PHIDP_CAPS))(void*)GetProcAddress(hid, "HidP_GetCaps");

    PHIDP_PREPARSED_DATA data = nullptr;
    if (!getPrep || !freePrep || !getCaps || !getPrep(h, &data)) return false;
    HIDP_CAPS caps{};
    const bool pad = getCaps(data, &caps) == HIDP_STATUS_SUCCESS && caps.UsagePage == 0x01 &&
                     (caps.Usage == 0x04 || caps.Usage == 0x05 || caps.Usage == 0x08);
    freePrep(data);
    return pad;
}

BOOLEAN WINAPI hkGetAttr(HANDLE h, PHIDD_ATTRIBUTES a)
{
    return IsPadHandle(h) ? FALSE : oGetAttr(h, a);
}

BOOLEAN WINAPI hkGetPrep(HANDLE h, PHIDP_PREPARSED_DATA* d)
{
    return IsPadHandle(h) ? FALSE : oGetPrep(h, d);
}

// ---- Raw input: drop the game's joystick/gamepad registrations ----

using RegRaw_t = BOOL(WINAPI*)(PCRAWINPUTDEVICE, UINT, UINT);
RegRaw_t oRegRaw;

BOOL WINAPI hkRegRaw(PCRAWINPUTDEVICE devs, UINT count, UINT size)
{
    if (!devs || size != sizeof(RAWINPUTDEVICE)) return oRegRaw(devs, count, size);
    std::vector<RAWINPUTDEVICE> keep;
    for (UINT i = 0; i < count; ++i) {
        const auto& d = devs[i];
        const bool pad = d.usUsagePage == 0x01 &&
                         (d.usUsage == 0x04 || d.usUsage == 0x05 || d.usUsage == 0x08);
        if (pad) Log("Blocked raw input registration, usage %u", d.usUsage);
        else keep.push_back(d);
    }
    return keep.empty() ? TRUE : oRegRaw(keep.data(), (UINT)keep.size(), size);
}

} // namespace

void Hide_Install()
{
    const bool di = PatchIAT("DINPUT8.dll", "DirectInput8Create", (void*)hkDI8Create, (void**)&oDI8Create);
    const bool ha = PatchIAT("HID.DLL", "HidD_GetAttributes", (void*)hkGetAttr, (void**)&oGetAttr);
    const bool hp = PatchIAT("HID.DLL", "HidD_GetPreparsedData", (void*)hkGetPrep, (void**)&oGetPrep);
    const bool ri = PatchIAT("USER32.dll", "RegisterRawInputDevices", (void*)hkRegRaw, (void**)&oRegRaw);
    Log("Hooks: DirectInput=%d HidAttributes=%d HidPreparsed=%d RawInput=%d", di, ha, hp, ri);
}
