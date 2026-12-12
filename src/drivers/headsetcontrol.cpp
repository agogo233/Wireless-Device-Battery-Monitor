// In-process bridge to HeadsetControl (github.com/Sapd/HeadsetControl), which supports many more
// headsets than the built-in drivers. The HeadsetControl static library (third_party/HeadsetControl)
// is linked into the exe and queried through its C API; headsets not already handled here are added.
// Settings (headsetcontrol.h) are only sent on the user's menu click.
#include "drivers.h"
#include "headsetcontrol.h"
#include "../headset_settings.h"

#include <headsetcontrol_c.h>

#include <memory>
#include <string>

namespace {

std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::wstring FindExe() {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dir = self;
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    std::wstring local = dir + L"headsetcontrol.exe";
    if (GetFileAttributesW(local.c_str()) != INVALID_FILE_ATTRIBUTES) return local;
    wchar_t found[MAX_PATH];
    if (SearchPathW(nullptr, L"headsetcontrol.exe", nullptr, MAX_PATH, found, nullptr)) return found;
    return L"";
}

// Runs the command line (no window) and returns its stdout (empty on failure or after `timeoutMs`).
// `exitCode` gets the process's exit code, or -1 when it could not start or timed out.
std::string Run(std::wstring cmd, int timeoutMs, int* exitCode = nullptr) {
    if (exitCode) *exitCode = -1;
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return "";
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    std::string out;
    if (ok) {
        ULONGLONG end = GetTickCount64() + timeoutMs;
        char buf[4096];
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;  // pipe closed: process done
            if (avail) {
                DWORD n = 0;
                if (!ReadFile(rd, buf, sizeof(buf), &n, nullptr) || !n) break;
                out.append(buf, n);
                if (out.size() > (1 << 20)) break;
                continue;
            }
            if ((LONGLONG)end - (LONGLONG)GetTickCount64() <= 0) { TerminateProcess(pi.hProcess, 1); out.clear(); ok = FALSE; break; }
            Sleep(20);
        }
#ifdef _WIN32  // only settings (Windows) need the exit code; the battery poll reads the output
        DWORD code = 0;
        if (ok && WaitForSingleObject(pi.hProcess, 2000) == WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess, &code) && exitCode)
            *exitCode = (int)code;
#else
        (void)ok;
#endif
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(rd);
    return out;
}

// One headset as last reported by the HeadsetControl library. `caps` (headset_settings::Cap bits) and
// `eqPresets` come from the same library query and feed the opt-in settings menu.
struct HscDevice { USHORT vid, pid; DeviceStatus status; unsigned caps = 0; std::vector<std::wstring> eqPresets; };

std::vector<HscDevice> Discover() {
    std::vector<HscDevice> out;
    hsc_headset_t* headsets = nullptr;
    int count = hsc_discover(&headsets);
    for (int i = 0; i < count; i++) {
        if (!hsc_supports(headsets[i], HSC_CAP_BATTERY_STATUS)) continue;
        HscDevice h;
        h.vid = (USHORT)hsc_get_vendor_id(headsets[i]);
        h.pid = (USHORT)hsc_get_product_id(headsets[i]);
        DeviceStatus& s = h.status;
        s.key = L"hsc:" + Hex4(h.vid) + L":" + Hex4(h.pid);
        const char* name = hsc_get_name(headsets[i]);
        s.name = name && *name ? Widen(name) : L"Headset";
        s.kind = DeviceKind::Headset;
        s.via = L"HeadsetControl";
        hsc_battery_t bat;
        s.connected = false;  // query failed or battery unavailable: hide the device, like the old JSON path
        if (hsc_get_battery(headsets[i], &bat) == HSC_RESULT_OK) {
            s.charging = bat.status == HSC_BATTERY_CHARGING;
            s.connected = bat.status == HSC_BATTERY_AVAILABLE || bat.status == HSC_BATTERY_CHARGING;
            if (s.connected && bat.level_percent >= 0) s.percent = Clamp100(bat.level_percent);
        }
        // Same query already knows the settings capabilities: map the library bits (hsc_capability_t
        // indices) onto the headset_settings::Cap bits, and pick up the EQ preset names.
        const int libCaps = hsc_get_capabilities(headsets[i]);
        if (libCaps & (1 << HSC_CAP_LIGHTS)) h.caps |= headset_settings::kCapLights;
        if (libCaps & (1 << HSC_CAP_SIDETONE)) h.caps |= headset_settings::kCapSidetone;
        if (libCaps & (1 << HSC_CAP_INACTIVE_TIME)) h.caps |= headset_settings::kCapInactiveTime;
        if (libCaps & (1 << HSC_CAP_VOICE_PROMPTS)) h.caps |= headset_settings::kCapVoicePrompts;
        if (libCaps & (1 << HSC_CAP_EQUALIZER_PRESET)) {
            h.caps |= headset_settings::kCapEqPreset;
            int presets = hsc_get_equalizer_presets_count(headsets[i]);
            for (int p = 0; p < presets && p < (int)headset_settings::kMaxEqPresets; p++) {
                const char* preset = hsc_get_equalizer_preset_name(headsets[i], p);
                h.eqPresets.push_back(preset && *preset ? Widen(preset) : L"");
            }
        }
        out.push_back(h);
    }
    if (count > 0) hsc_free_headsets(headsets, count);
    return out;
}

// Discovery can take a while per headset (a short HID timeout keeps a sleeping headset from stalling
// it), so it runs on its own thread and the regular poll uses its latest result instead of waiting.
SRWLOCK g_lock = SRWLOCK_INIT;
SRWLOCK g_runLock = SRWLOCK_INIT;  // the library discovery never races an exe setting command on a device
std::vector<HscDevice> g_devices;
ULONGLONG g_updated = 0;
LONG g_running = 0;

bool TestDevice() {
    wchar_t test[8];
    return GetEnvironmentVariableW(L"WB_HSC_TEST_DEVICE", test, 8) != 0;
}

void Refresh() {
    AcquireSRWLockExclusive(&g_runLock);  // the library discovery never races an exe setting on a device
    std::vector<HscDevice> found = Discover();
    ReleaseSRWLockExclusive(&g_runLock);
    AcquireSRWLockExclusive(&g_lock);
    g_devices = found;
    g_updated = GetTickCount64();
    ReleaseSRWLockExclusive(&g_lock);
}

#ifdef _WIN32
struct ApplyJob { HWND hwnd; UINT msg; hsc::ApplyResult* result; };

DWORD WINAPI ApplyThread(LPVOID p) {
    std::unique_ptr<ApplyJob> job((ApplyJob*)p);
    hsc::ApplyResult* r = job->result;
    AcquireSRWLockExclusive(&g_runLock);
    int code = -1;
    std::string out = Run(r->command, 15000, &code);
    ReleaseSRWLockExclusive(&g_runLock);
    r->ok = code == 0;
    // Keep HeadsetControl's last non-empty line ("Successfully set lights!" or its error).
    size_t end = out.find_last_not_of(" \r\n\t");
    if (end != std::string::npos) {
        size_t start = out.find_last_of('\n', end);
        start = start == std::string::npos ? 0 : start + 1;
        r->output = Widen(out.substr(start, end - start + 1));
    } else if (code == -1) {
        r->output = L"no answer within 15 s";
    }
    if (!PostMessageW(job->hwnd, job->msg, 0, (LPARAM)r)) delete r;
    return 0;
}
#endif

DWORD WINAPI RefreshThread(LPVOID) {
    Refresh();
    InterlockedExchange(&g_running, 0);
    return 0;
}

}  // namespace

void PollHeadsetControl(PollContext& ctx) {
    // Library-wide settings are written once, before the first (synchronous) discovery, so no
    // background discovery thread ever races on them.
    static const bool hscInit = [] {
        hsc_set_device_timeout(1500);  // same short timeout the CLI bridge used
        wchar_t test[8];
        if (GetEnvironmentVariableW(L"WB_HSC_TEST_DEVICE", test, 8)) hsc_enable_test_device(true);
        return true;
    }();
    (void)hscInit;
    ULONGLONG now = GetTickCount64();
    if (g_updated == 0) {
        Refresh();  // first poll: wait for it, so the first display (and --list) is complete
    } else if (now - g_updated > 50000 && InterlockedCompareExchange(&g_running, 1, 0) == 0) {
        HANDLE t = CreateThread(nullptr, 0, RefreshThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else InterlockedExchange(&g_running, 0);
    }
    AcquireSRWLockShared(&g_lock);
    std::vector<HscDevice> devices = g_devices;
    ReleaseSRWLockShared(&g_lock);
    for (const HscDevice& h : devices)
        if (!ctx.IsClaimed(h.vid, h.pid)) ctx.Add(h.status, h.vid, h.pid);
}

namespace hsc {

std::vector<Info> Devices() {
    std::vector<Info> out;
    AcquireSRWLockShared(&g_lock);
    for (const HscDevice& h : g_devices) out.push_back({ h.vid, h.pid, h.caps, h.eqPresets });
    ReleaseSRWLockShared(&g_lock);
    return out;
}

#ifdef _WIN32
bool ApplyAsync(HWND hwnd, UINT msg, const std::wstring& key, const std::wstring& pref, int value,
                const std::vector<std::wstring>& argv) {
    static const std::wstring exe = FindExe();
    if (exe.empty() || argv.empty()) return false;
    std::vector<std::wstring> args = argv;
    if (TestDevice()) args.push_back(L"--test-device");
    auto* r = new ApplyResult{ key, pref, value, false, headset_settings::CommandLine(exe, args), L"" };
    auto* job = new ApplyJob{ hwnd, msg, r };
    HANDLE t = CreateThread(nullptr, 0, ApplyThread, job, 0, nullptr);
    if (!t) { delete r; delete job; return false; }
    CloseHandle(t);
    return true;
}
#endif

}  // namespace hsc
