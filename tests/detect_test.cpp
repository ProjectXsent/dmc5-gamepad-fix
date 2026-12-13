// Drives spoof.cpp with a synthetic DirectInput entry and repeats the WMI calls
// DMC5 makes (transcribed from its detection routine). Runs under Windows or Wine.
#include "../src/spoof.cpp"
#include <cstdarg>
#include <cwchar>

wchar_t g_dir[MAX_PATH];
void Log(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); }
void Pad_Start() {}
static ULONGLONG g_appearsAt = 0;   // simulates SDL reopening a replugged pad late
bool Pad_HasDevice(DWORD v) { return v == MAKELONG(0x0079, 0x0006) && GetTickCount64() >= g_appearsAt; }

static bool GameIsXInput(DWORD vidPid)
{
    CoInitialize(nullptr);
    const GUID clsid = kClsidWbemLocator;
    const GUID iid = { 0xdc12a687, 0x737f, 0x11cf, { 0x88, 0x4d, 0x00, 0xaa, 0x00, 0x4b, 0x2e, 0x24 } };
    IWbemLocator* loc = nullptr;
    if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, iid, (void**)&loc)) || !loc) return false;
    BSTR ns = SysAllocString(L"\\\\.\\root\\cimv2"), cls = SysAllocString(L"Win32_PNPEntity"),
         prop = SysAllocString(L"DeviceID");
    IWbemServices* svc = nullptr;
    bool found = false;
    if (SUCCEEDED(loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc)) && svc) {
        CoSetProxyBlanket(svc, 10, 0, nullptr, 3, 3, nullptr, 0);
        IEnumWbemClassObject* en = nullptr;
        if (SUCCEEDED(svc->CreateInstanceEnum(cls, 0, nullptr, &en)) && en) {
            IWbemClassObject* objs[20] = {};
            ULONG got = 0;
            while (!found && SUCCEEDED(en->Next(10000, 20, objs, &got)) && got) {
                for (ULONG i = 0; i < got && !found; ++i) {
                    VARIANT v; VariantInit(&v);
                    if (SUCCEEDED(objs[i]->Get(prop, 0, &v, nullptr, nullptr)) && v.vt == VT_BSTR &&
                        wcsstr(v.bstrVal, L"IG_")) {
                        unsigned vid = 0, pid = 0;
                        if (const wchar_t* p = wcsstr(v.bstrVal, L"VID_")) swscanf(p, L"VID_%4X", &vid);
                        if (const wchar_t* p = wcsstr(v.bstrVal, L"PID_")) swscanf(p, L"PID_%4X", &pid);
                        printf("  device id: %ls\n", v.bstrVal);
                        found = MAKELONG(vid, pid) == vidPid;
                    }
                    objs[i]->Release();
                }
            }
            en->Release();
        }
        svc->Release();
    }
    loc->Release();
    return found;
}

static BOOL CALLBACK GameCallback(LPCDIDEVICEINSTANCEW inst, LPVOID out)
{
    *(bool*)out = GameIsXInput(inst->guidProduct.Data1);
    return DIENUM_CONTINUE;
}

static bool Run(DWORD vidPid, DWORD devType)
{
    DIDEVICEINSTANCEW inst{};
    inst.dwSize = sizeof(inst);
    inst.guidProduct.Data1 = vidPid;
    inst.dwDevType = devType;
    bool result = false;
    EnumCtx c{GameCallback, &result};
    EnumFilter(&inst, &c);
    return result;
}

int main()
{
    Spoof_Install();
    int fails = 0;
    auto expect = [&](const char* name, bool got, bool want) {
        printf("%s: %s\n", name, got == want ? "PASS" : "FAIL");
        fails += got != want;
    };
    expect("SDL pad seen as XInput", Run(MAKELONG(0x0079, 0x0006), DI8DEVTYPE_GAMEPAD), true);
    expect("second run still works", Run(MAKELONG(0x0079, 0x0006), DI8DEVTYPE_GAMEPAD), true);
    expect("unknown pad left alone", Run(MAKELONG(0x1111, 0x2222), DI8DEVTYPE_GAMEPAD), false);
    expect("outside enumeration left alone", GameIsXInput(MAKELONG(0x0079, 0x0006)), false);

    g_appearsAt = GetTickCount64() + 500;
    expect("pad that SDL opens late", Run(MAKELONG(0x0079, 0x0006), DI8DEVTYPE_GAMEPAD), true);
    g_appearsAt = 0;

    IDirectInput8W* di = nullptr;
    const HRESULT hr = DirectInput8Create(GetModuleHandleW(nullptr), 0x800, IID_IDirectInput8W, (void**)&di, nullptr);
    expect("wrapped DirectInput8Create", SUCCEEDED(hr) && di, true);
    if (di) {
        bool dummy = false;
        expect("real enumeration passes through",
               SUCCEEDED(di->EnumDevices(DI8DEVCLASS_ALL, GameCallback, &dummy, DIEDFL_ATTACHEDONLY)), true);
        di->Release();
    }
    printf("failures: %d\n", fails);
    return fails;
}
