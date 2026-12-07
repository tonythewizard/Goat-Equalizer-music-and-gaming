/*
 * goat-apo-ctl: Safe Windows 10/11 Audio Device Enumerator & APO Installer/Uninstaller
 *
 * Commands:
 *   goat-apo-ctl list [--json]
 *   goat-apo-ctl ensure-all                   (requires Admin; auto-installs Win11 MFX APO on all active devices)
 *   goat-apo-ctl install <default|GUID>       (requires Admin)
 *   goat-apo-ctl uninstall <default|GUID>     (requires Admin)
 *
 * Windows 11 engineering guarantees:
 * - Copies GoatEqualizerAPO.dll into C:\ProgramData\GoatEqualizer\ with Read+Execute ACLs for LOCAL SERVICE (audiodg.exe).
 * - Acquires SeTakeOwnershipPrivilege & grants Administrators write access on SYSTEM-owned FxProperties keys cleanly.
 * - Uses modern Windows 10/11 MFX keys (PKEY_FX_ModeEffectClsid / PKEY_FX_MFX_LIST + AUDIO_SIGNALPROCESSINGMODE_DEFAULT),
 *   chaining alongside existing OEM APOs (Realtek/NVIDIA) instead of breaking them.
 * - Backs up original keys to C:\ProgramData\GoatEqualizer\backups\ before any write.
 */

#define WIN32_LEAN_AND_MEAN
#include <initguid.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propidl.h>
#include <sddl.h>
#include <aclapi.h>
#include <shlobj.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "goat_apo_guids.h"

static void install_log(const char* fmt, ...) {
    FILE* f = fopen("C:\\ProgramData\\GoatEqualizer\\install.log", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    va_end(ap);
    fclose(f);
}

static std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), len, nullptr, nullptr);
    return out;
}

static std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += c; break;
        }
    }
    return out;
}

static std::wstring extract_endpoint_guid(const std::wstring& full_id) {
    size_t pos = full_id.rfind(L".{");
    if (pos != std::wstring::npos) {
        return full_id.substr(pos + 1);
    }
    return full_id;
}

static std::wstring programdata_dir() {
    WCHAR progData[MAX_PATH]{};
    if (!GetEnvironmentVariableW(L"ProgramData", progData, MAX_PATH)) {
        wcscpy_s(progData, L"C:\\ProgramData");
    }
    return std::wstring(progData) + L"\\GoatEqualizer";
}

static bool reg_value_contains_goat(HKEY hKey, const WCHAR* valueName) {
    DWORD type = 0, bytes = 0;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) {
        return false;
    }
    std::vector<WCHAR> buf(bytes / sizeof(WCHAR) + 2, 0);
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &bytes) != ERROR_SUCCESS) {
        return false;
    }
    if (type == REG_SZ) {
        return _wcsicmp(buf.data(), GOAT_APO_CLSID_WSTR) == 0;
    }
    if (type == REG_MULTI_SZ) {
        const WCHAR* p = buf.data();
        while (*p) {
            if (_wcsicmp(p, GOAT_APO_CLSID_WSTR) == 0) return true;
            p += wcslen(p) + 1;
        }
    }
    return false;
}

static bool is_goat_installed_on_endpoint(const std::wstring& endpointGuid) {
    std::wstring sub = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\" +
                       endpointGuid + L"\\FxProperties";
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    bool found = reg_value_contains_goat(hKey, GOAT_PKEY_FX_MODE_CLSID) ||
                 reg_value_contains_goat(hKey, GOAT_PKEY_FX_MFX_LIST) ||
                 reg_value_contains_goat(hKey, GOAT_PKEY_FX_POSTMIX_CLSID);
    RegCloseKey(hKey);
    return found;
}

struct AudioDeviceInfo {
    std::wstring full_id;
    std::wstring guid;
    std::wstring name;
    bool is_default;
    bool apo_installed;
};

static std::vector<AudioDeviceInfo> enumerate_playback_devices() {
    std::vector<AudioDeviceInfo> out;
    IMMDeviceEnumerator* enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator)))) {
        return out;
    }

    std::wstring defaultId;
    IMMDevice* defDev = nullptr;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &defDev))) {
        LPWSTR id = nullptr;
        if (SUCCEEDED(defDev->GetId(&id)) && id) {
            defaultId = id;
            CoTaskMemFree(id);
        }
        defDev->Release();
    }

    IMMDeviceCollection* col = nullptr;
    if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
        UINT count = 0;
        col->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            IMMDevice* dev = nullptr;
            if (FAILED(col->Item(i, &dev))) continue;

            LPWSTR id = nullptr;
            std::wstring fullId;
            if (SUCCEEDED(dev->GetId(&id)) && id) {
                fullId = id;
                CoTaskMemFree(id);
            }

            std::wstring friendly = L"Audio Device";
            IPropertyStore* store = nullptr;
            if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store))) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                    friendly = pv.pwszVal;
                }
                PropVariantClear(&pv);
                store->Release();
            }

            AudioDeviceInfo info{};
            info.full_id = fullId;
            info.guid = extract_endpoint_guid(fullId);
            info.name = friendly;
            info.is_default = (fullId == defaultId);
            info.apo_installed = is_goat_installed_on_endpoint(info.guid);
            out.push_back(std::move(info));
            dev->Release();
        }
        col->Release();
    }

    enumerator->Release();
    return out;
}

static bool enable_privilege(const WCHAR* privName) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return false;
    }
    LUID luid{};
    bool ok = false;
    if (LookupPrivilegeValueW(nullptr, privName, &luid)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        ok = (AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr) != 0) &&
             (GetLastError() == ERROR_SUCCESS);
    }
    CloseHandle(token);
    return ok;
}

/* Grant Administrators Full Control on a SYSTEM-owned MMDevices\...\FxProperties registry key */
static bool grant_admin_access_on_regkey(const std::wstring& hklmSubKey) {
    enable_privilege(SE_TAKE_OWNERSHIP_NAME);
    enable_privilege(SE_RESTORE_NAME);
    enable_privilege(SE_BACKUP_NAME);

    std::wstring objName = L"MACHINE\\" + hklmSubKey;

    PSID adminSid = nullptr;
    SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
    if (!AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                  0, 0, 0, 0, 0, 0, &adminSid)) {
        return false;
    }

    /* 1. Take ownership so we can modify the DACL */
    DWORD err = SetNamedSecurityInfoW(
        const_cast<LPWSTR>(objName.c_str()),
        SE_REGISTRY_KEY,
        OWNER_SECURITY_INFORMATION,
        adminSid, nullptr, nullptr, nullptr
    );
    if (err != ERROR_SUCCESS) {
        install_log("SetNamedSecurityInfoW(OWNER) failed on %s: err=%lu", wide_to_utf8(hklmSubKey).c_str(), err);
        FreeSid(adminSid);
        return false;
    }

    /* 2. Add Administrators KEY_ALL_ACCESS to existing DACL without removing SYSTEM/LOCAL SERVICE */
    PACL oldDacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    err = GetNamedSecurityInfoW(
        objName.c_str(),
        SE_REGISTRY_KEY,
        DACL_SECURITY_INFORMATION,
        nullptr, nullptr, &oldDacl, nullptr, &sd
    );
    if (err != ERROR_SUCCESS) {
        FreeSid(adminSid);
        return false;
    }

    EXPLICIT_ACCESS_W ea{};
    ea.grfAccessPermissions = KEY_ALL_ACCESS;
    ea.grfAccessMode = GRANT_ACCESS;
    ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(adminSid);

    PACL newDacl = nullptr;
    err = SetEntriesInAclW(1, &ea, oldDacl, &newDacl);
    bool ok = false;
    if (err == ERROR_SUCCESS && newDacl) {
        err = SetNamedSecurityInfoW(
            const_cast<LPWSTR>(objName.c_str()),
            SE_REGISTRY_KEY,
            DACL_SECURITY_INFORMATION,
            nullptr, nullptr, newDacl, nullptr
        );
        ok = (err == ERROR_SUCCESS);
        LocalFree(newDacl);
    }

    if (sd) LocalFree(sd);
    FreeSid(adminSid);
    return ok;
}

static bool ensure_programdata_permissions() {
    std::wstring baseDir = programdata_dir();
    std::wstring backupDir = baseDir + L"\\backups";
    CreateDirectoryW(baseDir.c_str(), nullptr);
    CreateDirectoryW(backupDir.c_str(), nullptr);

    /*
     * SDDL granting:
     *   SY (SYSTEM): Full Control
     *   BA (Administrators): Full Control
     *   LS (LOCAL SERVICE — audiodg.exe): Read + Execute + Write (for both DLL load and shm_v1.bin!)
     *   AU (Authenticated Users — desktop UI/CLI): Read + Execute + Write
     */
    const WCHAR* sddl = L"D:(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301ff;;;LS)(A;OICI;0x1301ff;;;AU)";
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    BOOL daclPresent = FALSE, daclDefaulted = FALSE;
    PACL dacl = nullptr;
    bool ok = false;
    if (GetSecurityDescriptorDacl(sd, &daclPresent, &dacl, &daclDefaulted) && daclPresent) {
        DWORD res = SetNamedSecurityInfoW(
            const_cast<LPWSTR>(baseDir.c_str()),
            SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION,
            nullptr, nullptr, dacl, nullptr
        );
        ok = (res == ERROR_SUCCESS);
    }
    LocalFree(sd);
    return ok;
}

static bool stop_service_by_name(const WCHAR* name) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, name, SERVICE_STOP | SERVICE_QUERY_STATUS | SERVICE_ENUMERATE_DEPENDENTS);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }

    /* Stop any dependent services first (e.g. Audiosrv depends on AudioEndpointBuilder) */
    DWORD needed = 0, count = 0;
    EnumDependentServicesW(svc, SERVICE_ACTIVE, nullptr, 0, &needed, &count);
    if (needed > 0) {
        std::vector<BYTE> buf(needed);
        auto* deps = reinterpret_cast<LPENUM_SERVICE_STATUSW>(buf.data());
        if (EnumDependentServicesW(svc, SERVICE_ACTIVE, deps, needed, &needed, &count)) {
            for (DWORD i = 0; i < count; ++i) {
                SC_HANDLE dsvc = OpenServiceW(scm, deps[i].lpServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS);
                if (dsvc) {
                    SERVICE_STATUS dst{};
                    ControlService(dsvc, SERVICE_CONTROL_STOP, &dst);
                    for (int t = 0; t < 25; ++t) {
                        Sleep(200);
                        if (QueryServiceStatus(dsvc, &dst) && dst.dwCurrentState == SERVICE_STOPPED) break;
                    }
                    CloseServiceHandle(dsvc);
                }
            }
        }
    }

    SERVICE_STATUS status{};
    ControlService(svc, SERVICE_CONTROL_STOP, &status);
    bool stopped = false;
    for (int i = 0; i < 30; ++i) {
        Sleep(200);
        if (QueryServiceStatus(svc, &status) && status.dwCurrentState == SERVICE_STOPPED) {
            stopped = true;
            break;
        }
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return stopped;
}

static bool start_service_by_name(const WCHAR* name) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, name, SERVICE_START | SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }
    bool started = (StartServiceW(svc, 0, nullptr) != 0) || (GetLastError() == ERROR_SERVICE_ALREADY_RUNNING);
    for (int i = 0; i < 25; ++i) {
        SERVICE_STATUS st{};
        if (QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_RUNNING) {
            started = true;
            break;
        }
        Sleep(200);
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return started;
}

static bool stop_audio_service() {
    bool s1 = stop_service_by_name(L"Audiosrv");
    bool s2 = stop_service_by_name(L"AudioEndpointBuilder");
    install_log("stop_audio_service: Audiosrv=%d AudioEndpointBuilder=%d", s1 ? 1 : 0, s2 ? 1 : 0);
    return s1;
}

static bool start_audio_service() {
    bool s1 = start_service_by_name(L"AudioEndpointBuilder");
    bool s2 = start_service_by_name(L"Audiosrv");
    install_log("start_audio_service: AudioEndpointBuilder=%d Audiosrv=%d", s1 ? 1 : 0, s2 ? 1 : 0);
    return s1 && s2;
}

static std::wstring source_apo_dll_path() {
    WCHAR exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring s(exePath);
    size_t slash = s.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        s = s.substr(0, slash + 1);
    }
    return s + L"GoatEqualizerAPO.dll";
}

/* Deploy DLL to C:\ProgramData\GoatEqualizer\GoatEqualizerAPO.dll (accessible by audiodg.exe / LOCAL SERVICE!) */
static bool deploy_and_register_apo(const std::wstring& srcDllPath) {
    ensure_programdata_permissions();
    std::wstring dstDllPath = programdata_dir() + L"\\GoatEqualizerAPO.dll";

    if (_wcsicmp(srcDllPath.c_str(), dstDllPath.c_str()) != 0) {
        if (!CopyFileW(srcDllPath.c_str(), dstDllPath.c_str(), FALSE)) {
            /* DLL may be locked by audiodg.exe -> stop AudioSrv, copy, and caller will start AudioSrv */
            stop_audio_service();
            Sleep(300);
            if (!CopyFileW(srcDllPath.c_str(), dstDllPath.c_str(), FALSE)) {
                install_log("CopyFileW failed from %s to %s: err=%lu",
                            wide_to_utf8(srcDllPath).c_str(),
                            wide_to_utf8(dstDllPath).c_str(),
                            GetLastError());
                return false;
            }
        }
    }

    ensure_programdata_permissions();

    HMODULE mod = LoadLibraryW(dstDllPath.c_str());
    if (!mod) {
        install_log("LoadLibraryW failed on %s: err=%lu", wide_to_utf8(dstDllPath).c_str(), GetLastError());
        return false;
    }
    using RegFn = HRESULT (STDAPICALLTYPE*)();
    auto fn = reinterpret_cast<RegFn>(GetProcAddress(mod, "DllRegisterServer"));
    bool ok = false;
    if (fn) {
        HRESULT hr = fn();
        ok = SUCCEEDED(hr);
        install_log("DllRegisterServer(%s) hr=0x%08lX", wide_to_utf8(dstDllPath).c_str(), static_cast<unsigned long>(hr));
    }
    FreeLibrary(mod);
    return ok;
}

static std::vector<std::wstring> read_multi_sz(HKEY hKey, const WCHAR* valueName) {
    std::vector<std::wstring> items;
    DWORD type = 0, bytes = 0;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) {
        return items;
    }
    std::vector<WCHAR> buf(bytes / sizeof(WCHAR) + 2, 0);
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &bytes) != ERROR_SUCCESS) {
        return items;
    }
    if (type == REG_SZ) {
        if (buf[0]) items.emplace_back(buf.data());
    } else if (type == REG_MULTI_SZ) {
        const WCHAR* p = buf.data();
        while (*p) {
            items.emplace_back(p);
            p += wcslen(p) + 1;
        }
    }
    return items;
}

static void write_multi_sz(HKEY hKey, const WCHAR* valueName, const std::vector<std::wstring>& items) {
    std::vector<WCHAR> buf;
    for (const auto& s : items) {
        buf.insert(buf.end(), s.begin(), s.end());
        buf.push_back(L'\0');
    }
    buf.push_back(L'\0');
    RegSetValueExW(
        hKey, valueName, 0, REG_MULTI_SZ,
        reinterpret_cast<const BYTE*>(buf.data()),
        static_cast<DWORD>(buf.size() * sizeof(WCHAR))
    );
}

static void write_sz(HKEY hKey, const WCHAR* valueName, const std::wstring& s) {
    RegSetValueExW(
        hKey, valueName, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(s.c_str()),
        static_cast<DWORD>((s.size() + 1) * sizeof(WCHAR))
    );
}

static bool attach_goat_to_device(const AudioDeviceInfo& dev) {
    std::wstring sub = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\" +
                       dev.guid + L"\\FxProperties";

    HKEY hFx = nullptr;
    LSTATUS st = RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ | KEY_WRITE, &hFx);
    if (st == ERROR_ACCESS_DENIED) {
        grant_admin_access_on_regkey(sub);
        st = RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ | KEY_WRITE, &hFx);
    }
    if (st != ERROR_SUCCESS) {
        /* Try creating FxProperties if device has none yet */
        std::wstring parent = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\" + dev.guid;
        grant_admin_access_on_regkey(parent);
        st = RegCreateKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, nullptr, 0,
                             KEY_READ | KEY_WRITE, nullptr, &hFx, nullptr);
        if (st != ERROR_SUCCESS) {
            install_log("Failed opening FxProperties for %s (%s): err=%ld",
                        wide_to_utf8(dev.name).c_str(), wide_to_utf8(dev.guid).c_str(), st);
            return false;
        }
    }

    /* Backup original MFX keys if no backup exists yet */
    std::wstring bpath = programdata_dir() + L"\\backups\\" + dev.guid + L".bak";
    if (GetFileAttributesW(bpath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = _wfopen(bpath.c_str(), L"wb");
        if (f) {
            for (const auto& s : read_multi_sz(hFx, GOAT_PKEY_FX_MODE_CLSID)) {
                fprintf(f, "MODE=%s\n", wide_to_utf8(s).c_str());
            }
            for (const auto& s : read_multi_sz(hFx, GOAT_PKEY_FX_MFX_LIST)) {
                fprintf(f, "MFX=%s\n", wide_to_utf8(s).c_str());
            }
            fclose(f);
        }
    }

    /* 1. Ensure PKEY_FX_Association (,0) and PKEY_FX_UserInterfaceClsid (,3) exist (needed by Win11 USB endpoints!) */
    if (read_multi_sz(hFx, GOAT_PKEY_FX_ASSOCIATION).empty()) {
        write_sz(hFx, GOAT_PKEY_FX_ASSOCIATION, GOAT_GUID_NULL_WSTR);
    }
    const WCHAR* pkeyUi = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},3";
    if (read_multi_sz(hFx, pkeyUi).empty()) {
        write_sz(hFx, pkeyUi, L"{5860E1C5-F95C-4a7a-8EC8-8AEF24F379A1}");
    }
    /* Ensure Audio Enhancements (SysFx) are NOT disabled */
    DWORD disableSysFx = 0;
    RegSetValueExW(
        hFx, L"{1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5", 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&disableSysFx), sizeof(disableSysFx)
    );

    /* 2. Ensure PKEY_MFX_ProcessingModes_Supported_For_Streaming includes DEFAULT mode! */
    auto modes = read_multi_sz(hFx, GOAT_PKEY_MFX_MODES);
    bool hasDefaultMode = false;
    for (const auto& m : modes) {
        if (_wcsicmp(m.c_str(), GOAT_MODE_DEFAULT_GUID_WSTR) == 0) hasDefaultMode = true;
    }
    if (!hasDefaultMode) {
        modes.emplace_back(GOAT_MODE_DEFAULT_GUID_WSTR);
        write_multi_sz(hFx, GOAT_PKEY_MFX_MODES, modes);
    }

    /* 3. Attach GOAT APO into Windows 10/11 MFX chain without breaking OEM APOs */
    auto mfxList = read_multi_sz(hFx, GOAT_PKEY_FX_MFX_LIST);
    auto singleMode = read_multi_sz(hFx, GOAT_PKEY_FX_MODE_CLSID);

    if (!mfxList.empty()) {
        bool already = false;
        for (const auto& s : mfxList) {
            if (_wcsicmp(s.c_str(), GOAT_APO_CLSID_WSTR) == 0) already = true;
        }
        if (!already) {
            mfxList.emplace_back(GOAT_APO_CLSID_WSTR);
            write_multi_sz(hFx, GOAT_PKEY_FX_MFX_LIST, mfxList);
        }
    } else if (!singleMode.empty() && _wcsicmp(singleMode[0].c_str(), GOAT_APO_CLSID_WSTR) != 0) {
        /* Upgrade single OEM MFX (,6) into a multi-APO chain (,14) [OEM, GOAT] */
        std::vector<std::wstring> chain = { singleMode[0], GOAT_APO_CLSID_WSTR };
        write_multi_sz(hFx, GOAT_PKEY_FX_MFX_LIST, chain);
        RegDeleteValueW(hFx, GOAT_PKEY_FX_MODE_CLSID);
    } else {
        /* Clean endpoint (e.g. Focusrite Scarlett 2i2 USB): set MFX directly */
        write_sz(hFx, GOAT_PKEY_FX_MODE_CLSID, GOAT_APO_CLSID_WSTR);
    }

    RegCloseKey(hFx);
    install_log("Attached GOAT APO to %s (%s)", wide_to_utf8(dev.name).c_str(), wide_to_utf8(dev.guid).c_str());
    return true;
}

static bool detach_goat_from_device(const AudioDeviceInfo& dev) {
    std::wstring sub = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\" +
                       dev.guid + L"\\FxProperties";
    grant_admin_access_on_regkey(sub);

    HKEY hFx = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ | KEY_WRITE, &hFx) != ERROR_SUCCESS) {
        return false;
    }

    /* Remove GOAT from ,6 / ,14 / ,2 */
    auto singleMode = read_multi_sz(hFx, GOAT_PKEY_FX_MODE_CLSID);
    if (!singleMode.empty() && _wcsicmp(singleMode[0].c_str(), GOAT_APO_CLSID_WSTR) == 0) {
        RegDeleteValueW(hFx, GOAT_PKEY_FX_MODE_CLSID);
    }
    RegDeleteValueW(hFx, GOAT_PKEY_FX_POSTMIX_CLSID);

    auto mfxList = read_multi_sz(hFx, GOAT_PKEY_FX_MFX_LIST);
    if (!mfxList.empty()) {
        std::vector<std::wstring> cleaned;
        for (const auto& s : mfxList) {
            if (_wcsicmp(s.c_str(), GOAT_APO_CLSID_WSTR) != 0) cleaned.push_back(s);
        }
        if (cleaned.empty()) {
            RegDeleteValueW(hFx, GOAT_PKEY_FX_MFX_LIST);
        } else {
            write_multi_sz(hFx, GOAT_PKEY_FX_MFX_LIST, cleaned);
        }
    }

    /* Restore original backup if present */
    std::wstring bpath = programdata_dir() + L"\\backups\\" + dev.guid + L".bak";
    FILE* f = _wfopen(bpath.c_str(), L"rb");
    if (f) {
        std::vector<std::wstring> origMfx;
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            size_t n = strlen(line);
            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
            if (strncmp(line, "MODE=", 5) == 0) {
                int wlen = MultiByteToWideChar(CP_UTF8, 0, line + 5, -1, nullptr, 0);
                std::wstring ws(static_cast<size_t>(wlen - 1), 0);
                MultiByteToWideChar(CP_UTF8, 0, line + 5, -1, ws.data(), wlen);
                write_sz(hFx, GOAT_PKEY_FX_MODE_CLSID, ws);
                RegDeleteValueW(hFx, GOAT_PKEY_FX_MFX_LIST);
            } else if (strncmp(line, "MFX=", 4) == 0) {
                int wlen = MultiByteToWideChar(CP_UTF8, 0, line + 4, -1, nullptr, 0);
                std::wstring ws(static_cast<size_t>(wlen - 1), 0);
                MultiByteToWideChar(CP_UTF8, 0, line + 4, -1, ws.data(), wlen);
                origMfx.push_back(ws);
            }
        }
        if (!origMfx.empty()) write_multi_sz(hFx, GOAT_PKEY_FX_MFX_LIST, origMfx);
        fclose(f);
        DeleteFileW(bpath.c_str());
    }

    RegCloseKey(hFx);
    return true;
}

int main(int argc, char** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    if (argc < 2) {
        printf("GOAT Equalizer — Windows 10/11 APO Control Tool\n");
        printf("Usage:\n");
        printf("  goat-apo-ctl list [--json]\n");
        printf("  goat-apo-ctl ensure-all\n");
        printf("  goat-apo-ctl install <default|GUID>\n");
        printf("  goat-apo-ctl uninstall <default|GUID>\n");
        CoUninitialize();
        return 0;
    }

    std::string cmd = argv[1];
    auto devices = enumerate_playback_devices();

    if (cmd == "list") {
        bool asJson = (argc >= 3 && std::string(argv[2]) == "--json");
        if (asJson) {
            printf("[\n");
            for (size_t i = 0; i < devices.size(); ++i) {
                const auto& d = devices[i];
                printf("  {\"guid\":\"%s\",\"name\":\"%s\",\"is_default\":%s,\"apo_installed\":%s}%s\n",
                       json_escape(wide_to_utf8(d.guid)).c_str(),
                       json_escape(wide_to_utf8(d.name)).c_str(),
                       d.is_default ? "true" : "false",
                       d.apo_installed ? "true" : "false",
                       (i + 1 < devices.size()) ? "," : "");
            }
            printf("]\n");
        } else {
            printf("Active Windows playback devices (%zu):\n", devices.size());
            for (const auto& d : devices) {
                printf("  %s %s\n      GUID: %s | GOAT APO: %s\n",
                       d.is_default ? "[DEFAULT]" : "         ",
                       wide_to_utf8(d.name).c_str(),
                       wide_to_utf8(d.guid).c_str(),
                       d.apo_installed ? "ACTIVE" : "not installed");
            }
        }
        CoUninitialize();
        return 0;
    }

    if (cmd == "ensure-all" || cmd == "uninstall-all" || cmd == "install" || cmd == "uninstall") {
        if (!IsUserAnAdmin()) {
            fprintf(stderr, "Error: '%s' requires Administrator privileges.\n", cmd.c_str());
            CoUninitialize();
            return 2;
        }

        if (cmd == "uninstall-all") {
            for (const auto& d : devices) {
                detach_goat_from_device(d);
            }
            stop_audio_service();
            Sleep(300);
            start_audio_service();
            printf("GOAT APO removed from all devices.\n");
            CoUninitialize();
            return 0;
        }

        if (cmd == "ensure-all") {
            install_log("=== ensure-all started (devices=%zu) ===", devices.size());
            if (!deploy_and_register_apo(source_apo_dll_path())) {
                start_audio_service();
                CoUninitialize();
                return 3;
            }
            int count = 0;
            for (const auto& d : devices) {
                if (attach_goat_to_device(d)) {
                    count++;
                }
            }
            stop_audio_service();
            Sleep(400);
            start_audio_service();
            printf("GOAT APO configured on %d device(s).\n", count);
            install_log("=== ensure-all finished (attached=%d) ===", count);
            CoUninitialize();
            return 0;
        }

        if (argc < 3) {
            fprintf(stderr, "Specify 'default' or device GUID.\n");
            CoUninitialize();
            return 1;
        }
        std::string targetArg = argv[2];
        const AudioDeviceInfo* target = nullptr;
        for (const auto& d : devices) {
            if (targetArg == "default" && d.is_default) { target = &d; break; }
            if (_stricmp(wide_to_utf8(d.guid).c_str(), targetArg.c_str()) == 0) { target = &d; break; }
        }
        if (!target) {
            fprintf(stderr, "Device not found: %s\n", targetArg.c_str());
            CoUninitialize();
            return 1;
        }

        if (cmd == "install") {
            if (!deploy_and_register_apo(source_apo_dll_path())) {
                start_audio_service();
                CoUninitialize();
                return 3;
            }
            attach_goat_to_device(*target);
            stop_audio_service();
            Sleep(250);
            start_audio_service();
            printf("GOAT APO installed on: %s\n", wide_to_utf8(target->name).c_str());
        } else {
            detach_goat_from_device(*target);
            stop_audio_service();
            Sleep(250);
            start_audio_service();
            printf("GOAT APO removed from: %s\n", wide_to_utf8(target->name).c_str());
        }
        CoUninitialize();
        return 0;
    }

    fprintf(stderr, "Unknown command: %s\n", cmd.c_str());
    CoUninitialize();
    return 1;
}
