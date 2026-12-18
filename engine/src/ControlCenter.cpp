// ControlCenter.cpp — Light, low-overhead Dear ImGui (DirectX 11) control center.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx11.h"
#include "MeterSharedState.h"
#include "Version.h"

// Forward declare message handler from imgui_impl_win32.cpp
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

static const GUID kGuidSubtypeDolbyDigital = KSDATAFORMAT_SUBTYPE_IEC61937_DOLBY_DIGITAL;
static const GUID kGuidSubtypeDts = KSDATAFORMAT_SUBTYPE_IEC61937_DTS;

constexpr UINT WM_TRAYICON = WM_USER + 101;
constexpr UINT ID_TRAY_RESTORE = 2001;
constexpr UINT ID_TRAY_TOGGLE = 2002;
constexpr UINT ID_TRAY_EXIT = 2003;

struct AudioDevice {
    std::wstring name;
    std::wstring id;
    bool isSpdif = false;
    bool supportsAc3 = false;
    bool supportsDts = false;
    bool supportsPcm = true;
};
using Kv = std::map<std::string, std::string>;

// DirectX 11 global state
ID3D11Device*           g_pd3dDevice = nullptr;
ID3D11DeviceContext*    g_pd3dDeviceContext = nullptr;
IDXGISwapChain*         g_pSwapChain = nullptr;
ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;
HWND                    g_hWnd = nullptr;
HICON                   g_hAppIconBig = nullptr;
HICON                   g_hAppIconSmall = nullptr;
NOTIFYICONDATAW         g_notifyIconData{};

// Process & File paths
PROCESS_INFORMATION g_engine{};
bool g_engineEnabled = true;
std::wstring g_exeDir;
std::wstring g_configPath;
std::wstring g_controlPath;
std::wstring g_logPath;

// Audio devices & settings state
std::vector<AudioDevice> g_captureDevices;
std::vector<AudioDevice> g_renderDevices;
int g_selectedInDevice = 0;
int g_selectedOutDevice = 0;
bool g_showAllRenderDevices = false;
int g_activePage = 0; // 0=Home, 1=Monitoring, 2=Settings, 3=About
float g_uiDpiScale = 1.0f;
bool g_imguiRendererReady = false;
inline float Ui(float value) { return value * g_uiDpiScale; }

// Settings
int g_outputMode = 0; // 0=DTS 5.1, 1=AC3 5.1, 2=PCM Stereo
int g_dtsBitrate = 0; // 0=Full 1536k, 1=Half 768k
int g_ac3Bitrate = 0; // 0=640k, 1=448k
int g_latencyPreset = 2; // 0=Extreme, 1=Fast, 2=Balanced, 3=Safe, 4=Relaxed
int g_safeFrames = 128;
bool g_useCustomSafeFrames = false;
int g_upmixMode = 0; // 0=Dynamic; 11=Adaptive Matrix; 12=DSU-style; 13=Auro-Matic-style; 14=Pro Logic II-style
int g_speakerLayout = 2; // 0=5.1, 1=4.1 (no Center), 2=4.0 (no Center/Sub)
bool g_loopback = true;
bool g_outAutoSpdif = true;
int  g_reloadId = 1;

std::array<int, 6> g_gainDb{{0, 0, 0, 0, 0, 0}};
std::array<bool, 6> g_channelMute{{false, false, false, false, false, false}};

// Telemetry & meters
MeterSharedMemory g_meterMem;
std::array<float, 6> g_smoothedPeaks{{0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}};
std::array<float, 6> g_peakHold{{0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}};
std::array<int, 6> g_peakHoldFrames{{0, 0, 0, 0, 0, 0}};

const std::array<const char*, 6> kChannelNames{{"FL", "FR", "C", "LFE", "SL", "SR"}};
const std::array<const char*, 6> kChannelFullNames{{
    "전방 왼쪽", "전방 오른쪽", "센터(대사)", "서브우퍼 / LFE", "서라운드 왼쪽", "서라운드 오른쪽"
}};
const std::array<const char*, 6> kGainKeys{{"fl_db", "fr_db", "c_db", "lfe_db", "sl_db", "sr_db"}};

// String helpers
std::wstring ExeDirectory() {
    std::wstring path(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (n == 0 || n >= path.size()) return L".";
    path.resize(n);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : path.substr(0, slash);
}

std::string ToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, out.data(), n, nullptr, nullptr);
    out.resize(static_cast<size_t>(n - 1));
    return out;
}

std::string ToAnsi(const std::wstring& value) {
    if (value.empty()) return {};
    const int n = WideCharToMultiByte(CP_ACP, 0, value.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_ACP, 0, value.c_str(), -1, out.data(), n, nullptr, nullptr);
    out.resize(static_cast<size_t>(n - 1));
    return out;
}

std::wstring ToWide(const std::string& value) {
    if (value.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, out.data(), n);
    out.resize(static_cast<size_t>(n - 1));
    return out;
}

std::string Trim(std::string s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

// Config file I/O
Kv ReadKv(const std::wstring& path) {
    Kv values;
    std::ifstream in{std::filesystem::path(path), std::ios::binary};
    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        values[Trim(line.substr(0, eq))] = Trim(line.substr(eq + 1));
    }
    return values;
}

bool WriteTextAtomic(const std::wstring& path, const std::string& content) {
    const std::wstring temp = path + L".tmp";
    {
        std::ofstream out{std::filesystem::path(temp), std::ios::binary | std::ios::trunc};
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) return false;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

bool WriteKvAtomic(const std::wstring& path, const Kv& values) {
    std::ostringstream out;
    for (const auto& item : values) out << item.first << '=' << item.second << "\r\n";
    return WriteTextAtomic(path, out.str());
}

bool WriteControlFile(bool stop, int reloadId = 0) {
    std::ostringstream out;
    out << "stop=" << (stop ? 1 : 0) << "\r\n";
    out << "reload=" << reloadId << "\r\n";
    for (size_t i = 0; i < g_gainDb.size(); ++i) {
        int val = g_channelMute[i] ? -60 : g_gainDb[i];
        out << kGainKeys[i] << '=' << val << "\r\n";
    }
    return WriteTextAtomic(g_controlPath, out.str());
}

static bool ProbeDeviceFormat(IMMDevice* dev, const GUID& subFormat, int rate) {
    if (!dev) return false;
    IAudioClient* client = nullptr;
    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client))) || !client)
        return false;

    WAVEFORMATEXTENSIBLE_IEC61937 w{};
    w.FormatExt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    w.FormatExt.Format.nChannels = 2;
    w.FormatExt.Format.nSamplesPerSec = rate;
    w.FormatExt.Format.wBitsPerSample = 16;
    w.FormatExt.Format.nBlockAlign = 4;
    w.FormatExt.Format.nAvgBytesPerSec = rate * 4;
    w.FormatExt.Samples.wValidBitsPerSample = 16;
    w.FormatExt.dwChannelMask = KSAUDIO_SPEAKER_5POINT1;
    w.FormatExt.SubFormat = subFormat;

    // 1. Try extended format (MSDN standard)
    w.FormatExt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE_IEC61937) - sizeof(WAVEFORMATEX);
    w.dwEncodedSamplesPerSec = rate;
    w.dwEncodedChannelCount = 6;
    w.dwAverageBytesPerSec = 0;
    HRESULT hr = client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &w.FormatExt.Format, nullptr);
    if (hr == S_OK) {
        client->Release();
        return true;
    }

    // 2. Try non-extended format (Kodi / broad compatibility)
    w.FormatExt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    hr = client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &w.FormatExt.Format, nullptr);
    client->Release();
    return (hr == S_OK);
}

bool IsOutputAllowedForMode(const AudioDevice& dev, int mode) {
    if (mode == 0) return dev.supportsDts;
    if (mode == 1) return dev.supportsAc3;
    return dev.supportsPcm;
}

// Device enumeration
std::vector<AudioDevice> EnumerateDevices(EDataFlow flow) {
    std::vector<AudioDevice> result;
    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || !enumerator) return result;
    IMMDeviceCollection* collection = nullptr;
    hr = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection);
    if (SUCCEEDED(hr) && collection) {
        UINT count = 0;
        collection->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            IMMDevice* device = nullptr;
            if (FAILED(collection->Item(i, &device)) || !device) continue;
            LPWSTR id = nullptr;
            IPropertyStore* store = nullptr;
            std::wstring name = L"(unnamed audio device)";
            std::wstring deviceId;
            bool isSpdif = false;
            if (SUCCEEDED(device->GetId(&id)) && id) deviceId = id;
            if (id) CoTaskMemFree(id);
            if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
                    name = pv.pwszVal;
                PropVariantClear(&pv);

                PropVariantInit(&pv);
                if (SUCCEEDED(store->GetValue(PKEY_AudioEndpoint_FormFactor, &pv)) && pv.vt == VT_UI4)
                    isSpdif = (pv.ulVal == 5 /* SPDIF */);
                PropVariantClear(&pv);

                store->Release();
            }

            bool supportsAc3 = false;
            bool supportsDts = false;
            if (flow == eRender) {
                supportsAc3 = ProbeDeviceFormat(device, kGuidSubtypeDolbyDigital, 48000);
                supportsDts = ProbeDeviceFormat(device, kGuidSubtypeDts, 48000);
            }

            if (!deviceId.empty()) {
                AudioDevice dev;
                dev.name = name;
                dev.id = deviceId;
                dev.isSpdif = isSpdif;
                dev.supportsAc3 = supportsAc3;
                dev.supportsDts = supportsDts;
                dev.supportsPcm = true;
                result.push_back(dev);
            }
            device->Release();
        }
        collection->Release();
    }
    enumerator->Release();
    return result;
}

void RefreshDevices() {
    g_captureDevices = EnumerateDevices(eCapture);
    g_renderDevices = EnumerateDevices(eRender);
}

int FindDeviceById(const std::vector<AudioDevice>& devices, const std::string& id) {
    if (id.empty()) return -1;
    for (size_t i = 0; i < devices.size(); ++i)
        if (ToUtf8(devices[i].id) == id) return static_cast<int>(i);
    return -1;
}

int FindDeviceBySubstring(const std::vector<AudioDevice>& devices, const std::string& sub) {
    for (size_t i = 0; i < devices.size(); ++i)
        if (ToUtf8(devices[i].name).find(sub) != std::string::npos) return static_cast<int>(i);
    return -1;
}

// Engine process management
void CloseProcessHandles() {
    if (g_engine.hThread) CloseHandle(g_engine.hThread);
    if (g_engine.hProcess) CloseHandle(g_engine.hProcess);
    ZeroMemory(&g_engine, sizeof(g_engine));
}

bool EngineRunning() {
    if (!g_engine.hProcess) return false;
    DWORD code = 0;
    if (!GetExitCodeProcess(g_engine.hProcess, &code)) return false;
    return code == STILL_ACTIVE;
}

void KillOrphanedEngineProcesses() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"engine.exe") == 0) {
                if (g_engine.hProcess && pe.th32ProcessID == g_engine.dwProcessId) continue;
                HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (hProc) {
                    TerminateProcess(hProc, 0);
                    CloseHandle(hProc);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

void StopEngine() {
    if (g_engine.hProcess && EngineRunning()) {
        WriteControlFile(true); // Signal graceful stop
        DWORD wait = WaitForSingleObject(g_engine.hProcess, 1500);
        if (wait == WAIT_TIMEOUT) {
            TerminateProcess(g_engine.hProcess, 3);
            WaitForSingleObject(g_engine.hProcess, 1000);
        }
    }
    CloseProcessHandles();
    KillOrphanedEngineProcesses();
    WriteControlFile(false);
}

bool StartEngine() {
    StopEngine();

    const std::wstring enginePath = g_exeDir + L"\\engine.exe";
    const DWORD attrs = GetFileAttributesW(enginePath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        return false;
    }

    std::wstring command = L"\"" + enginePath + L"\" --hidden --log \"" + g_logPath + L"\"";
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(enginePath.c_str(), mutableCommand.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, g_exeDir.c_str(), &si, &pi)) {
        return false;
    }

    g_engine = pi;
    CloseHandle(g_engine.hThread);
    g_engine.hThread = nullptr;
    return true;
}

void SaveConfiguration(int reloadId = 0) {
    Kv cfg = ReadKv(g_configPath);

    const auto& inDevs = g_loopback ? g_renderDevices : g_captureDevices;
    if (g_selectedInDevice >= 0 && static_cast<size_t>(g_selectedInDevice) < inDevs.size()) {
        cfg["in_id"] = ToUtf8(inDevs[static_cast<size_t>(g_selectedInDevice)].id);
        cfg["in"] = ToUtf8(inDevs[static_cast<size_t>(g_selectedInDevice)].name);
    }

    if (g_outAutoSpdif) {
        cfg["out_spdif"] = "1";
        cfg.erase("out_id");
        cfg.erase("out");
    } else {
        if (g_selectedOutDevice >= 0 && static_cast<size_t>(g_selectedOutDevice) < g_renderDevices.size()) {
            cfg["out_id"] = ToUtf8(g_renderDevices[static_cast<size_t>(g_selectedOutDevice)].id);
            cfg["out"] = ToUtf8(g_renderDevices[static_cast<size_t>(g_selectedOutDevice)].name);
        }
        cfg.erase("out_spdif");
    }

    cfg["loopback"] = g_loopback ? "1" : "0";

    if (g_outputMode == 0) {
        cfg["output_mode"] = "dts";
        cfg["dts_rate"] = (g_dtsBitrate == 0) ? "full" : "half";
    } else if (g_outputMode == 1) {
        cfg["output_mode"] = "ac3";
        cfg["bitrate"] = (g_ac3Bitrate == 0) ? "640000" : "448000";
    } else {
        cfg["output_mode"] = "pcm";
    }

    const char* latencies[] = {"extreme", "fast", "balanced", "safe", "relaxed"};
    cfg["latency"] = latencies[std::clamp(g_latencyPreset, 0, 4)];
    if (g_useCustomSafeFrames)
        cfg["safe"] = std::to_string(std::clamp(g_safeFrames, 32, 1536));
    else
        cfg.erase("safe");

    const char* upmixes[] = {"dynamic", "front", "3.0", "2.1", "always", "always_front",
                             "dual_stereo", "off", "time_domain", "time_domain_51",
                             "ffmpeg_surround_native51", "adaptive_matrix_native51",
                             "dsu_native51", "auro_matic_native51", "prologic2_native51"};
    cfg["upmix"] = upmixes[std::clamp(g_upmixMode, 0, 14)];
    const char* speakerLayouts[] = {"5.1", "4.1", "4.0"};
    cfg["speaker_layout"] = speakerLayouts[std::clamp(g_speakerLayout, 0, 2)];

    WriteKvAtomic(g_configPath, cfg);
    WriteControlFile(false, reloadId);
}

void TriggerApplySettings() {
    g_reloadId++;
    SaveConfiguration(g_reloadId);
    if (!EngineRunning()) {
        StartEngine();
    }
}

void LoadConfiguration() {
    Kv cfg = ReadKv(g_configPath);

    g_loopback = (cfg.find("loopback") == cfg.end()) || (cfg["loopback"] == "1");
    g_outAutoSpdif = (cfg["out_spdif"] == "1") || (cfg.find("out_id") == cfg.end() && cfg.find("out") == cfg.end());

    RefreshDevices();

    const auto& inDevs = g_loopback ? g_renderDevices : g_captureDevices;
    g_selectedInDevice = FindDeviceById(inDevs, cfg["in_id"]);
    if (g_selectedInDevice < 0 && !cfg["in"].empty())
        g_selectedInDevice = FindDeviceBySubstring(inDevs, cfg["in"]);
    if (g_selectedInDevice < 0)
        g_selectedInDevice = FindDeviceBySubstring(inDevs, g_loopback ? "CABLE Input" : "CABLE Output");
    if (g_selectedInDevice < 0 && !inDevs.empty()) g_selectedInDevice = 0;

    g_selectedOutDevice = FindDeviceById(g_renderDevices, cfg["out_id"]);
    if (g_selectedOutDevice < 0 && !cfg["out"].empty())
        g_selectedOutDevice = FindDeviceBySubstring(g_renderDevices, cfg["out"]);
    if (g_selectedOutDevice < 0)
        g_selectedOutDevice = FindDeviceBySubstring(g_renderDevices, "Realtek Digital");
    if (g_selectedOutDevice < 0 && !g_renderDevices.empty()) g_selectedOutDevice = 0;

    const std::string mode = cfg["output_mode"];
    if (mode == "dts") g_outputMode = 0;
    else if (mode == "pcm") g_outputMode = 2;
    else g_outputMode = 1; // ac3 default

    const std::string dtsR = cfg["dts_rate"];
    g_dtsBitrate = (dtsR == "half" || dtsR == "768000" || dtsR == "768k") ? 1 : 0;

    const std::string ac3R = cfg["bitrate"];
    g_ac3Bitrate = (ac3R == "448000" || ac3R == "448k" || ac3R == "448") ? 1 : 0;

    const std::string lat = cfg["latency"];
    if (lat == "extreme" || lat == "ultra") g_latencyPreset = 0;
    else if (lat == "fast" || lat == "low") g_latencyPreset = 1;
    else if (lat == "safe") g_latencyPreset = 3;
    else if (lat == "relaxed" || lat == "normal") g_latencyPreset = 4;
    else g_latencyPreset = 2; // balanced

    g_safeFrames = 128;
    g_useCustomSafeFrames = false;
    if (!cfg["safe"].empty()) {
        try {
            const int loadedSafeFrames = std::stoi(cfg["safe"]);
            if (loadedSafeFrames > 0) {
                g_safeFrames = std::clamp(loadedSafeFrames, 32, 1536);
                g_useCustomSafeFrames = true;
            }
        } catch (...) {
            g_useCustomSafeFrames = false;
        }
    }

    const std::string up = cfg["upmix"];
    if (up == "prologic2_native51" || up == "pro_logic_ii_native51" || up == "plii_native51") g_upmixMode = 14;
    else if (up == "auro_matic_native51" || up == "auromatic_native51" || up == "auro_matic") g_upmixMode = 13;
    else if (up == "dsu_native51" || up == "dolby_surround_native51" || up == "dsu") g_upmixMode = 12;
    else if (up == "adaptive_matrix_native51" || up == "adaptive_surround_native51" || up == "plii_matrix_native51") g_upmixMode = 11;
    else if (up == "ffmpeg_surround_native51" || up == "ffmpeg_surround_51" || up == "ffmpeg_native51") g_upmixMode = 10;
    else if (up == "time_domain_51" || up == "time_domain_native51" || up == "time_domain_untouched") g_upmixMode = 9;
    else if (up == "time_domain" || up == "matrix" || up == "low_latency") g_upmixMode = 8;
    else if (up == "off") g_upmixMode = 7;
    else if (up == "dual_stereo" || up == "dual-stereo" || up == "copy") g_upmixMode = 6;
    else if (up == "always_front" || up == "always_3.1") g_upmixMode = 5;
    else if (up == "always") g_upmixMode = 4;
    else if (up == "2.1" || up == "stereo_sub") g_upmixMode = 3;
    else if (up == "3.0" || up == "front30") g_upmixMode = 2;
    else if (up == "front" || up == "3.1" || up == "frontstage" || up == "center_lfe") g_upmixMode = 1;
    else g_upmixMode = 0; // dynamic surround (or legacy "surround")

    const std::string speakerLayout = cfg["speaker_layout"];
    if (speakerLayout == "5.1")
        g_speakerLayout = 0;
    else if (speakerLayout == "4.1" || speakerLayout == "4_1" || speakerLayout == "no_center")
        g_speakerLayout = 1;
    else
        g_speakerLayout = 2; // Empty/legacy config defaults to the existing 4.0 layout.

    // Read control gains
    std::ifstream in{std::filesystem::path(g_controlPath)};
    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = Trim(line.substr(0, eq));
        const std::string val = Trim(line.substr(eq + 1));
        for (size_t i = 0; i < kGainKeys.size(); ++i) {
            if (key == kGainKeys[i]) {
                try {
                    int db = std::stoi(val);
                    if (db <= -60) {
                        g_channelMute[i] = true;
                        g_gainDb[i] = 0;
                    } else {
                        g_channelMute[i] = false;
                        g_gainDb[i] = std::clamp(db, -60, 0);
                    }
                } catch (...) {}
            }
        }
    }
}

HICON LoadAppIcon(HINSTANCE instance, int width, int height) {
    HICON icon=reinterpret_cast<HICON>(LoadImageW(
        instance,MAKEINTRESOURCEW(101),IMAGE_ICON,width,height,LR_DEFAULTCOLOR));
    if(icon) return icon;

    const std::wstring iconPath=g_exeDir+L"\\project51.ico";
    icon=reinterpret_cast<HICON>(LoadImageW(
        nullptr,iconPath.c_str(),IMAGE_ICON,width,height,LR_LOADFROMFILE|LR_DEFAULTCOLOR));
    if(icon) return icon;

    return reinterpret_cast<HICON>(LoadImageW(
        nullptr,MAKEINTRESOURCEW(32512),IMAGE_ICON,width,height,LR_SHARED|LR_DEFAULTCOLOR));
}

// System tray helpers
void InitTrayIcon(HWND hwnd) {
    g_notifyIconData.cbSize = sizeof(NOTIFYICONDATAW);
    g_notifyIconData.hWnd = hwnd;
    g_notifyIconData.uID = 1;
    g_notifyIconData.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_notifyIconData.uCallbackMessage = WM_TRAYICON;
    g_notifyIconData.hIcon = g_hAppIconSmall ? g_hAppIconSmall : g_hAppIconBig;
    wcscpy_s(g_notifyIconData.szTip, L"Project 5.1 · DTS / AC-3");
    Shell_NotifyIconW(NIM_ADD, &g_notifyIconData);
}

void RemoveTrayIcon() {
    Shell_NotifyIconW(NIM_DELETE, &g_notifyIconData);
}

void ShowTrayContextMenu(HWND hwnd) {
    POINT pt;
    GetCursorPos(&pt);
    HMENU hMenu = CreatePopupMenu();
    InsertMenuW(hMenu, 0, MF_BYPOSITION | MF_STRING, ID_TRAY_RESTORE, L"컨트롤 센터 열기");
    const bool isRunning = EngineRunning();
    InsertMenuW(hMenu, 1, MF_BYPOSITION | MF_STRING, ID_TRAY_TOGGLE,
                isRunning ? L"출력 중지 (광출력 해제)" : L"인코딩 시작");
    InsertMenuW(hMenu, 2, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
    InsertMenuW(hMenu, 3, MF_BYPOSITION | MF_STRING, ID_TRAY_EXIT, L"프로그램 종료");

    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTALIGN | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(hMenu);
}

// DirectX 11 helpers
bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createDeviceFlags = 0;
    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                                createDeviceFlags, featureLevelArray, 2,
                                                D3D11_SDK_VERSION, &sd, &g_pSwapChain,
                                                &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res == DXGI_ERROR_UNSUPPORTED)
        res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                            createDeviceFlags, featureLevelArray, 2,
                                            D3D11_SDK_VERSION, &sd, &g_pSwapChain,
                                            &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res != S_OK) return false;

    ID3D11Texture2D* pBackBuffer = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
    pBackBuffer->Release();
    return true;
}

void CleanupRenderTarget() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

// Light Neumorphic UI system and custom vector icon set.
// Icons are drawn by ImDrawList: no external fonts, downloaded assets, or per-frame textures.
enum class ControlIcon { Brand, Pulse, Devices, Surround, Speakers, Tuning, Home, Info };

void DrawControlIcon(ImDrawList* draw, ControlIcon icon, ImVec2 c, float size, ImU32 color) {
    const float s = Ui(size) / 24.0f, t = std::max(Ui(1.5f), 2.0f * s);
    auto line = [&](float x1,float y1,float x2,float y2,float w=0.0f) {
        draw->AddLine(ImVec2(c.x+x1*s,c.y+y1*s),ImVec2(c.x+x2*s,c.y+y2*s),color,w>0?w:t);
    };
    auto dot = [&](float x,float y,float r=2.0f) {
        draw->AddCircleFilled(ImVec2(c.x+x*s,c.y+y*s),r*s,color,12);
    };
    switch(icon) {
    case ControlIcon::Brand: {
        const float h[5]={7,13,19,13,7};
        for(int i=0;i<5;++i){float x=c.x+(-8.0f+i*4.0f)*s,hh=h[i]*s;
            draw->AddLine(ImVec2(x,c.y-hh*.5f),ImVec2(x,c.y+hh*.5f),color,t+.7f*s);}
        break;
    }
    case ControlIcon::Pulse:
        line(-10,1,-6,1);line(-6,1,-3,-6);line(-3,-6,1,8);line(1,8,5,-3);line(5,-3,8,1);line(8,1,11,1);break;
    case ControlIcon::Devices:
        draw->AddRect(ImVec2(c.x-9*s,c.y-8*s),ImVec2(c.x-1*s,c.y+8*s),color,1.8f,t,0);
        draw->AddRect(ImVec2(c.x+3*s,c.y-8*s),ImVec2(c.x+11*s,c.y+8*s),color,1.8f,t,0);
        dot(-5,4,1.5f);dot(7,4,1.5f);line(-7,-4,-3,-4,t*.8f);line(5,-4,9,-4,t*.8f);break;
    case ControlIcon::Surround:
        line(0,0,-8,-7);line(0,0,8,-7);line(0,0,-8,7);line(0,0,8,7);
        dot(0,0,3);dot(-8,-7);dot(8,-7);dot(-8,7);dot(8,7);break;
    case ControlIcon::Speakers:
        draw->AddRect(ImVec2(c.x-8*s,c.y-10*s),ImVec2(c.x+4*s,c.y+10*s),color,2,t,0);
        draw->AddCircle(ImVec2(c.x-2*s,c.y-3*s),2*s,color,16,t);
        draw->AddCircle(ImVec2(c.x-2*s,c.y+5*s),3*s,color,16,t);
        line(7,-5,10,-2);line(10,-2,10,2);line(10,2,7,5);break;
    case ControlIcon::Tuning:
        line(-10,-7,10,-7);line(-10,0,10,0);line(-10,7,10,7);
        draw->AddCircleFilled(ImVec2(c.x-3*s,c.y-7*s),2.7f*s,color,16);
        draw->AddCircleFilled(ImVec2(c.x+5*s,c.y),2.7f*s,color,16);
        draw->AddCircleFilled(ImVec2(c.x-1*s,c.y+7*s),2.7f*s,color,16);break;
    case ControlIcon::Home:
        draw->AddTriangleFilled(ImVec2(c.x-11*s,c.y-1*s),ImVec2(c.x,c.y-11*s),ImVec2(c.x+11*s,c.y-1*s),color);
        draw->AddRectFilled(ImVec2(c.x-8*s,c.y-1*s),ImVec2(c.x+8*s,c.y+10*s),color,2.0f*s);
        draw->AddRectFilled(ImVec2(c.x-2*s,c.y+3*s),ImVec2(c.x+2*s,c.y+10*s),IM_COL32(245,248,255,255),1.0f*s);
        break;
    case ControlIcon::Info:
        draw->AddCircle(ImVec2(c.x,c.y),10*s,color,24,t);
        dot(0,-5,1.4f);line(0,-1,0,6,t*1.25f);break;
    }
}
bool DrawSidebarButton(const char* label, ControlIcon icon, int page, int activePage) {
    ImGui::PushID(page);
    const float width=ImGui::GetContentRegionAvail().x;
    const ImVec2 size(width,Ui(52.0f));
    const bool pressed=ImGui::InvisibleButton("##navigation",size);
    const ImVec2 a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();
    const bool hovered=ImGui::IsItemHovered();
    ImDrawList* d=ImGui::GetWindowDrawList();
    if(page==activePage) {
        d->AddRectFilledMultiColor(a,b,IM_COL32(55,137,255,255),IM_COL32(58,83,244,255),
                                   IM_COL32(58,83,244,255),IM_COL32(55,137,255,255));
        d->AddRect(a,b,IM_COL32(255,255,255,90),Ui(13.0f),Ui(1.0f),0);
    } else if(hovered) {
        d->AddRectFilled(a,b,IM_COL32(230,237,251,255),Ui(13.0f));
    }
    const ImU32 iconColor=page==activePage?IM_COL32(255,255,255,255):IM_COL32(91,108,143,255);
    const ImU32 textColor=page==activePage?IM_COL32(255,255,255,255):IM_COL32(67,81,111,255);
    DrawControlIcon(d,icon,ImVec2(a.x+Ui(27.0f),(a.y+b.y)*0.5f),22.0f,iconColor);
    d->AddText(ImVec2(a.x+Ui(51.0f),a.y+(size.y-ImGui::GetTextLineHeight())*0.5f),textColor,label);
    ImGui::PopID();
    return pressed;
}

void SetupKoreanFont(ImGuiIO& io, float pixelSize);

void ApplyUiDpiScale(float newScale) {
    newScale=std::clamp(newScale,0.75f,3.0f);
    if(std::fabs(newScale-g_uiDpiScale)<0.01f) return;
    if(ImGui::GetCurrentContext()) {
        ImGui::GetStyle().ScaleAllSizes(newScale/g_uiDpiScale);
        if(g_imguiRendererReady) {
            ImGui_ImplDX11_InvalidateDeviceObjects();
            ImGuiIO& io=ImGui::GetIO();
            io.Fonts->Clear();
            SetupKoreanFont(io,16.5f*newScale);
            io.Fonts->Build();
            ImGui_ImplDX11_CreateDeviceObjects();
            io.FontGlobalScale=1.0f;
        }
    }
    g_uiDpiScale=newScale;
}

void DrawIconTile(ImDrawList* draw, ControlIcon icon, ImVec2 p, float tile=34.0f) {
    const float px=Ui(tile);
    draw->AddRectFilled(p,ImVec2(p.x+px,p.y+px),IM_COL32(235,241,255,255),Ui(10));
    DrawControlIcon(draw,icon,ImVec2(p.x+px*.5f,p.y+px*.5f),tile*.57f,IM_COL32(57,94,235,255));
    // Reserve layout space so SameLine() places the heading after the icon, not on top of it.
    ImGui::Dummy(ImVec2(px,px));
}
void DrawSoftCardShadow(float height,float rounding=16.0f) {
    ImVec2 p=ImGui::GetCursorScreenPos();float w=ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x+Ui(1),p.y+Ui(5)),
        ImVec2(p.x+w-Ui(1),p.y+Ui(height)+Ui(5)),IM_COL32(72,88,125,18),Ui(rounding));
}
void DrawStatusPill(const char* label,ImVec4 tint) {
    ImVec2 text=ImGui::CalcTextSize(label),p=ImGui::GetCursorScreenPos();
    float h=ImGui::GetTextLineHeight()+Ui(10),w=text.x+Ui(28);
    ImDrawList* d=ImGui::GetWindowDrawList();ImU32 fg=ImGui::ColorConvertFloat4ToU32(tint);
    ImVec4 bg(tint.x,tint.y,tint.z,.12f);
    d->AddRectFilled(p,ImVec2(p.x+w,p.y+h),ImGui::ColorConvertFloat4ToU32(bg),h*.5f);
    d->AddCircleFilled(ImVec2(p.x+Ui(11),p.y+h*.5f),Ui(3.2f),fg,12);
    d->AddText(ImVec2(p.x+Ui(20),p.y+Ui(5)),fg,label);ImGui::Dummy(ImVec2(w,h));
}

bool DrawPrimaryButton(const char* label, ImVec2 size = ImVec2(0,0)) {
    ImGui::PushStyleColor(ImGuiCol_Text,ImVec4(1.0f,1.0f,1.0f,1.0f));
    const bool pressed=ImGui::Button(label,size);
    ImGui::PopStyleColor();
    return pressed;
}

bool DrawSectionCollapsingHeader(ControlIcon icon,const char* label,ImGuiTreeNodeFlags flags=0) {
    ImVec2 p=ImGui::GetCursorScreenPos();
    DrawIconTile(ImGui::GetWindowDrawList(),icon,p,32);
    ImGui::SetCursorScreenPos(ImVec2(p.x+Ui(42),p.y+Ui(1)));
    bool open=ImGui::CollapsingHeader(label,flags);
    ImVec2 after=ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(p.x,after.y+Ui(7)));
    return open;
}

// Cool-white canvas, white surfaces, and restrained blue-indigo controls.
void SetupModernAudioStyle() {
    ImGuiStyle& s=ImGui::GetStyle();ImVec4* c=s.Colors;
    s.WindowRounding=0;s.FrameRounding=9;s.PopupRounding=10;s.GrabRounding=7;
    s.ScrollbarRounding=8;s.TabRounding=8;s.WindowBorderSize=0;s.FrameBorderSize=0;
    s.ChildRounding=16;s.ChildBorderSize=1;s.ItemSpacing=ImVec2(12,10);
    s.ItemInnerSpacing=ImVec2(8,7);s.WindowPadding=ImVec2(20,18);
    s.FramePadding=ImVec2(12,8);s.IndentSpacing=18;s.ScrollbarSize=12;s.GrabMinSize=12;
    c[ImGuiCol_Text]=ImVec4(.13f,.16f,.23f,1);c[ImGuiCol_TextDisabled]=ImVec4(.48f,.53f,.62f,1);
    c[ImGuiCol_WindowBg]=ImVec4(.945f,.957f,.978f,1);c[ImGuiCol_ChildBg]=ImVec4(1,1,1,1);
    c[ImGuiCol_PopupBg]=ImVec4(1,1,1,.99f);c[ImGuiCol_Border]=ImVec4(.86f,.89f,.94f,1);
    c[ImGuiCol_BorderShadow]=ImVec4(.84f,.88f,.94f,.16f);
    c[ImGuiCol_FrameBg]=ImVec4(.94f,.96f,.985f,1);c[ImGuiCol_FrameBgHovered]=ImVec4(.90f,.93f,.99f,1);
    c[ImGuiCol_FrameBgActive]=ImVec4(.87f,.91f,.99f,1);
    c[ImGuiCol_TitleBg]=ImVec4(.945f,.957f,.978f,1);c[ImGuiCol_TitleBgActive]=ImVec4(.945f,.957f,.978f,1);
    c[ImGuiCol_TitleBgCollapsed]=ImVec4(.945f,.957f,.978f,.9f);c[ImGuiCol_MenuBarBg]=ImVec4(1,1,1,1);
    c[ImGuiCol_ScrollbarBg]=ImVec4(.93f,.95f,.98f,.7f);c[ImGuiCol_ScrollbarGrab]=ImVec4(.77f,.81f,.89f,1);
    c[ImGuiCol_ScrollbarGrabHovered]=ImVec4(.65f,.71f,.83f,1);c[ImGuiCol_ScrollbarGrabActive]=ImVec4(.52f,.60f,.76f,1);
    c[ImGuiCol_CheckMark]=ImVec4(.24f,.39f,.95f,1);c[ImGuiCol_SliderGrab]=ImVec4(.25f,.42f,.96f,1);
    c[ImGuiCol_SliderGrabActive]=ImVec4(.18f,.34f,.90f,1);
    c[ImGuiCol_Button]=ImVec4(.22f,.37f,.94f,1);c[ImGuiCol_ButtonHovered]=ImVec4(.29f,.44f,.98f,1);
    c[ImGuiCol_ButtonActive]=ImVec4(.16f,.31f,.88f,1);
    c[ImGuiCol_Header]=ImVec4(.91f,.94f,.99f,1);c[ImGuiCol_HeaderHovered]=ImVec4(.87f,.91f,.99f,1);
    c[ImGuiCol_HeaderActive]=ImVec4(.83f,.89f,.99f,1);
    c[ImGuiCol_Separator]=ImVec4(.86f,.89f,.94f,1);c[ImGuiCol_SeparatorHovered]=ImVec4(.60f,.68f,.84f,1);
    c[ImGuiCol_SeparatorActive]=ImVec4(.25f,.42f,.96f,1);
    c[ImGuiCol_Tab]=ImVec4(.92f,.95f,.99f,1);c[ImGuiCol_TabHovered]=ImVec4(.87f,.91f,.99f,1);
    c[ImGuiCol_TabSelected]=ImVec4(1,1,1,1);c[ImGuiCol_PlotLines]=ImVec4(.25f,.42f,.96f,1);
    c[ImGuiCol_PlotHistogram]=ImVec4(.35f,.39f,.91f,1);
}

void SetupKoreanFont(ImGuiIO& io, float pixelSize) {
    std::array<wchar_t, MAX_PATH> windowsDir{};
    const UINT length = GetWindowsDirectoryW(windowsDir.data(), static_cast<UINT>(windowsDir.size()));
    if (length > 0 && length < static_cast<UINT>(windowsDir.size())) {
        const std::array<const wchar_t*, 3> fontFiles{{L"malgun.ttf", L"gulim.ttc", L"batang.ttc"}};
        for (const wchar_t* fontFile : fontFiles) {
            std::wstring fontPath(windowsDir.data(), length);
            fontPath += L"\\Fonts\\";
            fontPath += fontFile;
            if (GetFileAttributesW(fontPath.c_str()) == INVALID_FILE_ATTRIBUTES) continue;

            ImFontConfig config{};
            config.OversampleH = 1;
            config.OversampleV = 1;
            config.PixelSnapH = true;
            if (ImFont* koreanFont = io.Fonts->AddFontFromFileTTF(
                    ToAnsi(fontPath).c_str(), pixelSize, &config, io.Fonts->GetGlyphRangesKorean())) {
                io.FontDefault = koreanFont;
                return;
            }
        }
    }

    // Keep the interface usable if the system font is missing.
    ImFontConfig fallback{};
    fallback.SizePixels=pixelSize;
    fallback.OversampleH=1;
    fallback.OversampleV=1;
    io.FontDefault = io.Fonts->AddFontDefault(&fallback);
}

// 6-channel VU meters renderer (100% static mathematical layout, zero jitter)
// Sample telemetry and logarithmic ballistics at 30 Hz; retain vsynced display presentation.
// Six-channel VU meter. Telemetry, ballistics and dB conversion update at 60 Hz;
// VSync can present at the display refresh rate without re-reading shared memory each frame.
void DrawSpeakerVUMeters(bool isRunning) {
    ImGui::TextColored(ImVec4(.25f,.31f,.43f,1),"실시간 6채널 레벨");
    const float colSpacing=Ui(14.0f);
    const ImVec2 avail=ImGui::GetContentRegionAvail();
    const float totalWidth=std::max(Ui(320.0f),avail.x);
    const float colWidth=(totalWidth-5.0f*colSpacing)/6.0f;
    const float barWidth=std::clamp(colWidth*.42f,Ui(24.0f),Ui(58.0f));
    const float meterHeight=std::clamp(avail.y-ImGui::GetTextLineHeight()*2.0f-Ui(44.0f),Ui(112.0f),Ui(236.0f));

    static std::array<float,6> raw{};
    static std::array<float,6> levelDb{{-60,-60,-60,-60,-60,-60}};
    static std::array<float,6> holdDb{{-60,-60,-60,-60,-60,-60}};
    static auto last=std::chrono::steady_clock::now();
    static bool first=true;
    const auto now=std::chrono::steady_clock::now();
    constexpr auto sampleInterval=std::chrono::nanoseconds(16666667); // 60.000 Hz
    if(first || now-last>=sampleInterval) {
        const float dt=first?1.0f/60.0f:
            std::clamp(std::chrono::duration<float>(now-last).count(),.001f,.050f);
        first=false;
        last=now;
        raw.fill(0.0f);
        if(isRunning && g_meterMem.IsOpen()) {
            const MeterSharedState* state=g_meterMem.Get();
            if(state && state->active) {
                for(size_t i=0;i<6;++i) raw[i]=state->peakLevels[i];
            }
        }
        const float attack=1.0f-std::exp(-dt/.015f);
        const float decay=std::exp(-dt*4.5f);
        for(size_t i=0;i<6;++i) {
            const float target=std::clamp(raw[i],0.0f,1.0f);
            if(target>=g_smoothedPeaks[i])
                g_smoothedPeaks[i]+=(target-g_smoothedPeaks[i])*attack;
            else
                g_smoothedPeaks[i]*=decay;

            if(target>=g_peakHold[i]) {
                g_peakHold[i]=target;
                g_peakHoldFrames[i]=45; // 0.75 seconds at a 60 Hz meter update
            } else if(g_peakHoldFrames[i]>0) {
                --g_peakHoldFrames[i];
            } else {
                g_peakHold[i]*=std::exp(-dt*2.5f);
            }
            levelDb[i]=g_smoothedPeaks[i]>.0001f?
                std::clamp(20.0f*std::log10(g_smoothedPeaks[i]),-60.0f,0.0f):-60.0f;
            holdDb[i]=g_peakHold[i]>.0001f?
                std::clamp(20.0f*std::log10(g_peakHold[i]),-60.0f,0.0f):-60.0f;
        }
    }

    ImDrawList* d=ImGui::GetWindowDrawList();
    ImVec2 p=ImGui::GetCursorScreenPos();
    const float headerH=ImGui::GetTextLineHeight();
    const float top=p.y+headerH+Ui(12.0f);
    const float bottom=top+meterHeight;
    const float textY=bottom+Ui(10.0f);
    for(size_t i=0;i<6;++i) {
        const float x=p.x+static_cast<float>(i)*(colWidth+colSpacing);
        const float norm=std::clamp((levelDb[i]+60.0f)/60.0f,0.0f,1.0f);
        const float bx=x+(colWidth-barWidth)*.5f;
        const ImVec2 lo(bx,top),hi(bx+barWidth,bottom);
        const char* name=kChannelNames[i];
        const ImVec2 nameSize=ImGui::CalcTextSize(name);
        d->AddText(ImVec2(x+(colWidth-nameSize.x)*.5f,p.y),IM_COL32(83,98,126,255),name);
        d->AddRectFilled(lo,hi,IM_COL32(235,240,248,255),Ui(7.0f));
        d->AddRect(lo,hi,IM_COL32(219,226,238,255),Ui(7.0f));
        if(norm>.01f) {
            const float h=norm*(meterHeight-3.0f);
            const ImVec2 f0(bx+Ui(2.0f),hi.y-h),f1(hi.x-Ui(2.0f),hi.y-Ui(2.0f));
            ImU32 c0=IM_COL32(54,137,250,255),c1=IM_COL32(80,71,232,255);
            if(levelDb[i]>-3.0f) {
                c0=IM_COL32(231,78,91,255);c1=IM_COL32(208,65,93,255);
            } else if(levelDb[i]>-12.0f) {
                c0=IM_COL32(239,165,63,255);c1=IM_COL32(225,133,58,255);
            }
            d->AddRectFilledMultiColor(f0,f1,c0,c0,c1,c1);
        }
        const float hold=std::clamp((holdDb[i]+60.0f)/60.0f,0.0f,1.0f);
        if(hold>.02f) {
            const float y=hi.y-hold*meterHeight;
            d->AddLine(ImVec2(bx+Ui(1.0f),y),ImVec2(hi.x-Ui(1.0f),y),IM_COL32(48,67,128,225),Ui(2.0f));
        }
        char label[20];
        ImU32 tc=IM_COL32(59,71,94,255);
        if(g_channelMute[i]) {
            strcpy_s(label,"음소거");tc=IM_COL32(207,75,88,255);
        } else if(levelDb[i]<=-59.5f) {
            strcpy_s(label,"무음");tc=IM_COL32(139,150,169,255);
        } else {
            snprintf(label,sizeof(label),"%.1f dB",levelDb[i]);
        }
        const ImVec2 ls=ImGui::CalcTextSize(label);
        d->AddText(ImVec2(x+(colWidth-ls.x)*.5f,textY),tc,label);
    }
    ImGui::Dummy(ImVec2(totalWidth,(textY+headerH+Ui(8.0f))-p.y));
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg) {
    case WM_TRAYICON:
        if (lParam == WM_LBUTTONDBLCLK) {
            ShowWindow(hWnd, SW_SHOW);
            ShowWindow(hWnd, SW_RESTORE);
            SetForegroundWindow(hWnd);
        } else if (lParam == WM_RBUTTONUP) {
            ShowTrayContextMenu(hWnd);
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_TRAY_RESTORE:
            ShowWindow(hWnd, SW_SHOW);
            ShowWindow(hWnd, SW_RESTORE);
            SetForegroundWindow(hWnd);
            break;
        case ID_TRAY_TOGGLE:
            if (EngineRunning()) {
                g_engineEnabled = false;
                StopEngine();
            } else {
                g_engineEnabled = true;
                SaveConfiguration();
                StartEngine();
            }
            break;
        case ID_TRAY_EXIT:
            g_engineEnabled = false;
            StopEngine();
            DestroyWindow(hWnd);
            break;
        }
        return 0;

    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_MINIMIZE) {
            ShowWindow(hWnd, SW_HIDE);
            return 0;
        }
        break;

    case WM_CLOSE:
        ShowWindow(hWnd, SW_HIDE);
        return 0; // Minimize to tray instead of quitting

    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        LONG minWidth=static_cast<LONG>(std::lround(1120.0f*g_uiDpiScale));
        LONG minHeight=static_cast<LONG>(std::lround(760.0f*g_uiDpiScale));
        MONITORINFO monitorInfo{sizeof(monitorInfo)};
        if(GetMonitorInfoW(MonitorFromWindow(hWnd,MONITOR_DEFAULTTONEAREST),&monitorInfo)) {
            const LONG workWidth=monitorInfo.rcWork.right-monitorInfo.rcWork.left;
            const LONG workHeight=monitorInfo.rcWork.bottom-monitorInfo.rcWork.top;
            minWidth=std::min(minWidth,std::max<LONG>(720,workWidth-static_cast<LONG>(Ui(48.0f))));
            minHeight=std::min(minHeight,std::max<LONG>(520,workHeight-static_cast<LONG>(Ui(48.0f))));
        }
        info->ptMinTrackSize.x=minWidth;
        info->ptMinTrackSize.y=minHeight;
        return 0;
    }

    case WM_DPICHANGED: {
        const UINT dpi=HIWORD(wParam);
        const RECT* suggested=reinterpret_cast<const RECT*>(lParam);
        if(suggested) {
            SetWindowPos(hWnd,nullptr,suggested->left,suggested->top,
                         suggested->right-suggested->left,suggested->bottom-suggested->top,
                         SWP_NOZORDER|SWP_NOACTIVATE);
        }
        if(dpi>0) ApplyUiDpiScale(static_cast<float>(dpi)/96.0f);
        return 0;
    }

    case WM_SIZE:
        if (g_pd3dDevice != nullptr && wParam != SIZE_MINIMIZED) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, (UINT)LOWORD(lParam), (UINT)HIWORD(lParam), DXGI_FORMAT_UNKNOWN, 0);
            ID3D11Texture2D* pBackBuffer = nullptr;
            g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
            g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
            pBackBuffer->Release();
        }
        return 0;

    case WM_DESTROY:
        RemoveTrayIcon();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR pCmdLine, int) {
    // Stable AppUserModelID aligns the EXE, tray, Start Menu, and pinned taskbar identity.
    (void)SetCurrentProcessExplicitAppUserModelID(L"Project51.ControlCenter");
    // Per-monitor V2 DPI awareness keeps fonts and vector controls sharp on 4K displays.
    if(!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();
    HANDLE hSingleInstanceMutex = CreateMutexW(nullptr, FALSE, L"Local\\VirtualAc3DtsControlCenter_SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existingWnd = FindWindowW(L"VirtualAc3DtsControlCenter", nullptr);
        if (existingWnd) {
            ShowWindow(existingWnd, SW_SHOW);
            ShowWindow(existingWnd, SW_RESTORE);
            SetForegroundWindow(existingWnd);
        }
        if (hSingleInstanceMutex) CloseHandle(hSingleInstanceMutex);
        return 0;
    }

    g_exeDir = ExeDirectory();
    g_configPath = g_exeDir + L"\\virtual-ac3-encoder.conf";
    g_controlPath = g_exeDir + L"\\ac3-control.ini";
    g_logPath = g_exeDir + L"\\engine.log";

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    const int initialBigW=std::max(32,GetSystemMetrics(SM_CXICON));
    const int initialBigH=std::max(32,GetSystemMetrics(SM_CYICON));
    const int initialSmallW=std::max(16,GetSystemMetrics(SM_CXSMICON));
    const int initialSmallH=std::max(16,GetSystemMetrics(SM_CYSMICON));
    g_hAppIconBig=LoadAppIcon(hInstance,initialBigW,initialBigH);
    g_hAppIconSmall=LoadAppIcon(hInstance,initialSmallW,initialSmallH);

    WNDCLASSEXW wc{};
    wc.cbSize=sizeof(WNDCLASSEXW);
    wc.style=CS_CLASSDC;
    wc.lpfnWndProc=WndProc;
    wc.hInstance=hInstance;
    wc.hIcon=g_hAppIconBig;
    wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
    wc.lpszClassName=L"VirtualAc3DtsControlCenter";
    wc.hIconSm=g_hAppIconSmall;
    RegisterClassExW(&wc);

    constexpr DWORD windowStyle=WS_OVERLAPPEDWINDOW;
    // Create a temporary logical-size window on the primary monitor, then query its
    // effective per-monitor DPI before calculating the final client and frame dimensions.
    g_uiDpiScale=1.0f;
    g_hWnd = CreateWindowW(wc.lpszClassName,L"Project 5.1",
                           windowStyle,0,0,1440,920,nullptr,nullptr,wc.hInstance,nullptr);
    if(g_hWnd) {
        UINT windowDpi=GetDpiForWindow(g_hWnd);
        if(!windowDpi) windowDpi=GetDpiForSystem();
        if(!windowDpi) windowDpi=96;
        g_uiDpiScale=std::clamp(static_cast<float>(windowDpi)/96.0f,0.75f,3.0f);

        const int bigIconW=std::max(32,MulDiv(32,static_cast<int>(windowDpi),96));
        const int bigIconH=std::max(32,MulDiv(32,static_cast<int>(windowDpi),96));
        const int smallIconW=std::max(16,MulDiv(16,static_cast<int>(windowDpi),96));
        const int smallIconH=std::max(16,MulDiv(16,static_cast<int>(windowDpi),96));
        HICON dpiBig=LoadAppIcon(hInstance,bigIconW,bigIconH);
        HICON dpiSmall=LoadAppIcon(hInstance,smallIconW,smallIconH);
        if(dpiBig) {
            if(g_hAppIconBig) DestroyIcon(g_hAppIconBig);
            g_hAppIconBig=dpiBig;
            SetClassLongPtrW(g_hWnd,GCLP_HICON,reinterpret_cast<LONG_PTR>(g_hAppIconBig));
        }
        if(dpiSmall) {
            if(g_hAppIconSmall) DestroyIcon(g_hAppIconSmall);
            g_hAppIconSmall=dpiSmall;
            SetClassLongPtrW(g_hWnd,GCLP_HICONSM,reinterpret_cast<LONG_PTR>(g_hAppIconSmall));
        }
        SendMessageW(g_hWnd,WM_SETICON,ICON_BIG,reinterpret_cast<LPARAM>(g_hAppIconBig));
        SendMessageW(g_hWnd,WM_SETICON,ICON_SMALL,reinterpret_cast<LPARAM>(g_hAppIconSmall));

        RECT frame{0,0,
            static_cast<LONG>(std::lround(1440.0f*g_uiDpiScale)),
            static_cast<LONG>(std::lround(920.0f*g_uiDpiScale))};
        AdjustWindowRectExForDpi(&frame,windowStyle,FALSE,0,windowDpi);
        int windowWidth=frame.right-frame.left;
        int windowHeight=frame.bottom-frame.top;

        MONITORINFO monitorInfo{sizeof(monitorInfo)};
        HMONITOR monitor=MonitorFromWindow(g_hWnd,MONITOR_DEFAULTTONEAREST);
        if(GetMonitorInfoW(monitor,&monitorInfo)) {
            const int workWidth=monitorInfo.rcWork.right-monitorInfo.rcWork.left;
            const int workHeight=monitorInfo.rcWork.bottom-monitorInfo.rcWork.top;
            const int margin=std::max(8,static_cast<int>(std::lround(24.0f*g_uiDpiScale)));
            windowWidth=std::min(windowWidth,std::max(640,workWidth-margin*2));
            windowHeight=std::min(windowHeight,std::max(480,workHeight-margin*2));
            const int x=monitorInfo.rcWork.left+(workWidth-windowWidth)/2;
            const int y=monitorInfo.rcWork.top+(workHeight-windowHeight)/2;
            SetWindowPos(g_hWnd,nullptr,x,y,windowWidth,windowHeight,SWP_NOZORDER|SWP_NOACTIVATE);
        } else {
            SetWindowPos(g_hWnd,nullptr,0,0,windowWidth,windowHeight,SWP_NOZORDER|SWP_NOACTIVATE);
        }
    }

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE_OLD
#define DWMWA_USE_IMMERSIVE_DARK_MODE_OLD 19
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif

    if (g_hWnd) {
        BOOL useDarkMode = FALSE;
        if (FAILED(DwmSetWindowAttribute(g_hWnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDarkMode, sizeof(useDarkMode)))) {
            DwmSetWindowAttribute(g_hWnd, DWMWA_USE_IMMERSIVE_DARK_MODE_OLD, &useDarkMode, sizeof(useDarkMode));
        }
        COLORREF captionColor = RGB(0xF1, 0xF4, 0xFA); // Matches light UI canvas
        DwmSetWindowAttribute(g_hWnd, DWMWA_CAPTION_COLOR, &captionColor, sizeof(captionColor));
    }

    if(g_hWnd) {
        if(g_hAppIconBig)
            SendMessageW(g_hWnd,WM_SETICON,ICON_BIG,reinterpret_cast<LPARAM>(g_hAppIconBig));
        if(g_hAppIconSmall)
            SendMessageW(g_hWnd,WM_SETICON,ICON_SMALL,reinterpret_cast<LPARAM>(g_hAppIconSmall));
    }

    if (!CreateDeviceD3D(g_hWnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    InitTrayIcon(g_hWnd);
    const bool startMinimized = (pCmdLine && (wcsstr(pCmdLine, L"--minimized") || wcsstr(pCmdLine, L"--tray")));
    if (!startMinimized) {
        ShowWindow(g_hWnd, SW_SHOWDEFAULT);
        UpdateWindow(g_hWnd);
    }

    // Initialize Dear ImGui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr; // Don't create imgui.ini

    SetupModernAudioStyle();
    SetupKoreanFont(io,16.5f*g_uiDpiScale);
    ImGui::GetStyle().ScaleAllSizes(g_uiDpiScale);
    io.FontGlobalScale=1.0f;
    ImGui_ImplWin32_Init(g_hWnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);
    g_imguiRendererReady=true;

    // Open telemetry shared memory
    g_meterMem.OpenConsumer();

    // Load initial settings
    LoadConfiguration();

    // Start engine automatically if not running
    if (!EngineRunning()) {
        StartEngine();
    }

    auto lastCheck = std::chrono::steady_clock::now();
    auto lastRestartAttempt = std::chrono::steady_clock::now();

    // Main render loop
    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT)
                done = true;
        }
        if (done) break;

        // Periodic check (every 500 ms) for shared memory reconnection and auto-supervision
        const auto now = std::chrono::steady_clock::now();
        if (now - lastCheck >= std::chrono::milliseconds(500)) {
            lastCheck = now;
            if (!g_meterMem.IsOpen()) g_meterMem.OpenConsumer();
            if (g_engineEnabled && !EngineRunning()) {
                if (now - lastRestartAttempt >= std::chrono::seconds(4)) {
                    lastRestartAttempt = now;
                    StartEngine();
                }
            }
        }

        // The window stays resident in the tray. Avoid driving the DX11/ImGui
        // frame loop while hidden; wake for messages or at 100 ms so engine
        // supervision and shared-memory reconnection remain responsive.
        if (!IsWindowVisible(g_hWnd)) {
            MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }

        const bool isRunning = EngineRunning();

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();


        // Main application shell: persistent navigation + responsive dashboard workspace.
        RECT rect;
        GetClientRect(g_hWnd,&rect);
        ImGui::SetNextWindowPos(ImVec2(0,0));
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(rect.right),static_cast<float>(rect.bottom)));
        ImGui::Begin("MainControlPanel",nullptr,
                     ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoCollapse|
                     ImGuiWindowFlags_NoResize|ImGuiWindowFlags_NoMove|
                     ImGuiWindowFlags_NoBringToFrontOnFocus|ImGuiWindowFlags_NoScrollbar);

        ImGui::BeginChild("NavigationSidebar",ImVec2(Ui(202.0f),0.0f),true,
                          ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::SetCursorPosY(Ui(18.0f));
        const ImVec2 brandPos=ImGui::GetCursorScreenPos();
        ImDrawList* sidebarDraw=ImGui::GetWindowDrawList();
        sidebarDraw->AddRectFilled(brandPos,ImVec2(brandPos.x+Ui(78.0f),brandPos.y+Ui(78.0f)),
                                   IM_COL32(237,242,255,255),Ui(22.0f));
        DrawControlIcon(sidebarDraw,ControlIcon::Brand,
                        ImVec2(brandPos.x+Ui(39.0f),brandPos.y+Ui(39.0f)),52.0f,
                        IM_COL32(57,91,238,255));
        ImGui::Dummy(ImVec2(Ui(78.0f),Ui(86.0f)));
        ImGui::TextColored(ImVec4(.12f,.16f,.25f,1.0f),"Project");
        ImGui::TextColored(ImVec4(.12f,.16f,.25f,1.0f),"5.1");
        ImGui::TextDisabled("v%s",VAC3_VERSION);
        ImGui::Spacing();
        ImGui::Spacing();
        if(DrawSidebarButton("Home",ControlIcon::Home,0,g_activePage))g_activePage=0;
        ImGui::Spacing();
        if(DrawSidebarButton("Monitoring",ControlIcon::Pulse,1,g_activePage))g_activePage=1;
        ImGui::Spacing();
        if(DrawSidebarButton("Settings",ControlIcon::Tuning,2,g_activePage))g_activePage=2;
        ImGui::Spacing();
        if(DrawSidebarButton("About",ControlIcon::Info,3,g_activePage))g_activePage=3;

        const float sidebarRemaining=ImGui::GetContentRegionAvail().y;
        if(sidebarRemaining>Ui(116.0f))ImGui::SetCursorPosY(ImGui::GetCursorPosY()+sidebarRemaining-Ui(108.0f));
        ImGui::Separator();
        DrawStatusPill(isRunning?"Running":"Paused",
            isRunning?ImVec4(.16f,.66f,.43f,1.0f):ImVec4(.51f,.56f,.65f,1.0f));
        ImGui::TextDisabled("Project 5.1");
        ImGui::EndChild();

        ImGui::SameLine(0.0f,Ui(12.0f));
        ImGui::BeginChild("PageWorkspace",ImVec2(0.0f,0.0f),false,
                          ImGuiWindowFlags_None);
        ImGui::TextDisabled(g_activePage==0?"DASHBOARD  /  HOME":
                            g_activePage==1?"DASHBOARD  /  MONITORING":
                            g_activePage==2?"PREFERENCES  /  SETTINGS":"INFORMATION  /  ABOUT");
        ImGui::Spacing();

        if(g_activePage==0) {
            const float availW=ImGui::GetContentRegionAvail().x;
            const float gap=ImGui::GetStyle().ItemSpacing.x;
            const float heroW=std::clamp((availW-gap)*0.38f,Ui(380.0f),Ui(580.0f));
            DrawSoftCardShadow(248.0f);
            ImGui::BeginChild("HomeHeroCard",ImVec2(heroW,Ui(248.0f)),true,
                              ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse);
            const ImVec2 heroPos=ImGui::GetCursorScreenPos();
            ImDrawList* heroDraw=ImGui::GetWindowDrawList();
            heroDraw->AddRectFilled(heroPos,ImVec2(heroPos.x+Ui(78.0f),heroPos.y+Ui(78.0f)),
                                    IM_COL32(239,243,255,255),Ui(22.0f));
            DrawControlIcon(heroDraw,ControlIcon::Brand,
                            ImVec2(heroPos.x+Ui(39.0f),heroPos.y+Ui(39.0f)),
                            54.0f,IM_COL32(55,91,239,255));

            const float heroTextX=heroPos.x+Ui(98.0f);
            const float heroTextW=std::max(Ui(190.0f),heroW-Ui(116.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(0.0f,0.0f));
            ImGui::SetCursorScreenPos(ImVec2(heroTextX,heroPos.y+Ui(2.0f)));
            ImGui::BeginChild("HomeHeroText",ImVec2(heroTextW,Ui(104.0f)),false,
                              ImGuiWindowFlags_NoBackground|ImGuiWindowFlags_NoScrollbar|
                              ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::TextColored(ImVec4(.12f,.16f,.25f,1.0f),"Project");
            ImGui::TextColored(ImVec4(.12f,.16f,.25f,1.0f),"5.1");
            ImGui::TextDisabled("Project 5.1");
            const ImVec4 statusColor=isRunning?ImVec4(.15f,.67f,.43f,1.0f):
                (g_engineEnabled?ImVec4(.82f,.54f,.14f,1.0f):ImVec4(.50f,.55f,.63f,1.0f));
            DrawStatusPill(isRunning?"Encoding":(g_engineEnabled?"Waiting":"Stopped"),statusColor);
            ImGui::EndChild();
            ImGui::PopStyleVar();

            ImGui::SetCursorScreenPos(ImVec2(heroPos.x,heroPos.y+Ui(112.0f)));
            ImGui::Separator();
            ImGui::SetCursorScreenPos(ImVec2(heroPos.x,heroPos.y+Ui(132.0f)));
            ImGui::TextDisabled("v%s  ·  DTS 5.1  ·  AC-3 5.1  ·  PCM 2.0",VAC3_VERSION);
            ImGui::SetCursorScreenPos(ImVec2(heroPos.x,heroPos.y+Ui(158.0f)));
            ImGui::TextDisabled("DirectX 11  ·  6-channel audio monitoring");
            ImGui::EndChild();
            ImGui::SameLine(0.0f,gap);

            DrawSoftCardShadow(248.0f);
            ImGui::BeginChild("HomeMeterCard",ImVec2(0.0f,Ui(248.0f)),true,ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse);
            DrawSpeakerVUMeters(isRunning);
            ImGui::EndChild();

            ImGui::Spacing();
            const float halfW=(ImGui::GetContentRegionAvail().x-gap)*0.5f;
            DrawSoftCardShadow(168.0f);
            ImGui::BeginChild("HomeChannelCard",ImVec2(halfW,Ui(168.0f)),true,ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse);
            DrawIconTile(ImGui::GetWindowDrawList(),ControlIcon::Surround,ImGui::GetCursorScreenPos(),32.0f);
            ImGui::SameLine(0.0f,Ui(10.0f));
            ImGui::Text("Channel Mode");
            ImGui::Spacing();
            ImGui::TextDisabled("Speaker layout");
            ImGui::SetNextItemWidth(-1.0f);
            const char* homeLayouts[]={"5.1  (Center + Sub)","4.1  (No Center)","4.0  (No Center / Sub)"};
            if(ImGui::Combo("##homeSpeakerLayout",&g_speakerLayout,homeLayouts,IM_ARRAYSIZE(homeLayouts)))
                TriggerApplySettings();
            ImGui::TextDisabled("Upmix routing: %s",
                g_upmixMode==8?"Time-domain Matrix":g_upmixMode==9?"Matrix + Native 5.1":
                g_upmixMode==10?"FFmpeg surround + Native 5.1":
                g_upmixMode==11?"Adaptive Matrix + Native 5.1":
                g_upmixMode==12?"DSU-style multiband":
                g_upmixMode==13?"Auro-Matic-style ambience":
                g_upmixMode==14?"Pro Logic II-style matrix":
                g_upmixMode==7?"Off":"Dynamic / selected mode");
            ImGui::EndChild();
            ImGui::SameLine(0.0f,gap);

            DrawSoftCardShadow(168.0f);
            ImGui::BeginChild("HomeStatusCard",ImVec2(0.0f,Ui(168.0f)),true,ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse);
            DrawIconTile(ImGui::GetWindowDrawList(),ControlIcon::Pulse,ImGui::GetCursorScreenPos(),32.0f);
            ImGui::SameLine(0.0f,Ui(10.0f));
            ImGui::Text("Encoding Status");
            ImGui::Spacing();
            const char* modeName=g_outputMode==0?"DTS":g_outputMode==1?"Dolby Digital AC-3":"PCM Stereo";
            const int bitRateKbps=g_outputMode==0?(g_dtsBitrate==0?1536:768):
                                  g_outputMode==1?(g_ac3Bitrate==0?640:448):0;
            ImGui::Text("Format    %s",modeName);
            if(bitRateKbps>0)ImGui::Text("Bitrate   %d kbps",bitRateKbps);
            else ImGui::Text("Bitrate   Uncompressed PCM");
            ImGui::Text("Latency   %s",g_latencyPreset==0?"Extreme":g_latencyPreset==1?"Fast":
                        g_latencyPreset==2?"Balanced":g_latencyPreset==3?"Safe":"Relaxed");
            ImGui::EndChild();

            ImGui::Spacing();
            const float outputW=(ImGui::GetContentRegionAvail().x-gap)*0.58f;
            DrawSoftCardShadow(154.0f);
            ImGui::BeginChild("HomeOutputCard",ImVec2(outputW,Ui(154.0f)),true,ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse);
            DrawIconTile(ImGui::GetWindowDrawList(),ControlIcon::Devices,ImGui::GetCursorScreenPos(),32.0f);
            ImGui::SameLine(0.0f,Ui(10.0f));
            ImGui::Text("Output Device");
            ImGui::Spacing();
            std::string outputSummary="광출력 장치 자동 검색";
            if(!g_outAutoSpdif&&g_selectedOutDevice>=0&&
               static_cast<size_t>(g_selectedOutDevice)<g_renderDevices.size())
                outputSummary=ToUtf8(g_renderDevices[static_cast<size_t>(g_selectedOutDevice)].name);
            ImGui::TextWrapped("%s",outputSummary.c_str());
            if(DrawPrimaryButton("Manage audio devices",ImVec2(Ui(156.0f),Ui(40.0f))))g_activePage=2;
            ImGui::EndChild();
            ImGui::SameLine(0.0f,gap);

            DrawSoftCardShadow(154.0f);
            ImGui::BeginChild("HomeActionsCard",ImVec2(0.0f,Ui(154.0f)),true,ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse);
            DrawIconTile(ImGui::GetWindowDrawList(),ControlIcon::Tuning,ImGui::GetCursorScreenPos(),32.0f);
            ImGui::SameLine(0.0f,Ui(10.0f));
            ImGui::Text("Quick Actions");
            ImGui::Spacing();
            if(isRunning) {
                if(DrawPrimaryButton("Stop output",ImVec2(Ui(132.0f),Ui(42.0f)))) {
                    g_engineEnabled=false;
                    StopEngine();
                }
            } else {
                if(DrawPrimaryButton("Start encoding",ImVec2(Ui(132.0f),Ui(42.0f)))) {
                    g_engineEnabled=true;
                    SaveConfiguration();
                    StartEngine();
                }
            }
            ImGui::SameLine();
            if(DrawPrimaryButton("Restart engine",ImVec2(Ui(132.0f),Ui(42.0f)))) {
                g_engineEnabled=true;
                StartEngine();
            }
            ImGui::EndChild();
        } else if(g_activePage==1) {
            ImGui::Text("Live Audio Monitoring");
            ImGui::TextDisabled("Six-channel peak levels · 60 updates per second");
            DrawSoftCardShadow(340.0f);
            ImGui::BeginChild("MonitorMeterCard",ImVec2(0.0f,Ui(340.0f)),true,ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse);
            DrawSpeakerVUMeters(isRunning);
            ImGui::EndChild();
            ImGui::Spacing();
if (DrawSectionCollapsingHeader(ControlIcon::Pulse, "실시간 진단 정보")) {
            const MeterSharedState* state = g_meterMem.IsOpen() ? g_meterMem.Get() : nullptr;
            if (state && state->version >= 4) {
                const unsigned long long dropped = ReadMeterCounter(&state->captureDroppedFrames);
                const unsigned long long underrunFrames = ReadMeterCounter(&state->outputUnderrunFrames);
                const unsigned long long underrunPackets = ReadMeterCounter(&state->outputUnderrunPackets);
                const unsigned long long wasapiErrors = ReadMeterCounter(&state->wasapiErrorCount);
                const unsigned long long eventTimeouts = ReadMeterCounter(&state->eventTimeoutCount);
                const unsigned long long driftTrim = ReadMeterCounter(&state->driftTrimFrames);
                const unsigned long long ringFill = ReadMeterCounter(&state->ringFillFrames);
                const unsigned long long ringPeak = ReadMeterCounter(&state->ringPeakFrames);
                const unsigned int ringCapacity = static_cast<unsigned int>(
                    ReadMeterLong(&state->ringCapacityFrames));
                const double rate = state->sampleRate ? static_cast<double>(state->sampleRate) : 48000.0;
                ImGui::TextWrapped("입력 누락: %llu 프레임 (%.2f ms)",
                    dropped, 1000.0 * static_cast<double>(dropped) / rate);
                ImGui::TextWrapped("출력 끊김: %llu 프레임 / %llu 패킷 (%.2f ms)",
                    underrunFrames, underrunPackets,
                    1000.0 * static_cast<double>(underrunFrames) / rate);
                ImGui::TextWrapped("WASAPI 오류: %llu  ·  렌더 이벤트 시간 초과: %llu회",
                    wasapiErrors, eventTimeouts);
                ImGui::TextWrapped("클록 드리프트 보정: %llu 프레임 (%.2f ms)",
                    driftTrim, 1000.0 * static_cast<double>(driftTrim) / rate);
                ImGui::TextWrapped("오디오 버퍼: %llu / %u 프레임  ·  최대: %llu 프레임",
                    ringFill, ringCapacity, ringPeak);

                const unsigned int queueBursts = static_cast<unsigned int>(
                    ReadMeterLong(&state->encoderQueueBursts));
                const unsigned int pendingFrames = static_cast<unsigned int>(
                    ReadMeterLong(&state->encoderPendingFrames));
                const unsigned int activeBurstRemaining = static_cast<unsigned int>(
                    ReadMeterLong(&state->currentBurstRemainingFrames));
                const unsigned int renderBufferFrames = static_cast<unsigned int>(
                    ReadMeterLong(&state->renderBufferFrames));
                const unsigned long long encodeLastUs = ReadMeterCounter(&state->encodeDurationLastUs);
                const unsigned long long encodeMaxUs = ReadMeterCounter(&state->encodeDurationMaxUs);
                const unsigned long long renderLastUs = ReadMeterCounter(&state->renderEventLastUs);
                const unsigned long long renderMaxUs = ReadMeterCounter(&state->renderEventMaxUs);
                const unsigned long long pipelineFrames =
                    ringFill + pendingFrames + renderBufferFrames;
                ImGui::TextWrapped("인코더 대기열: %u 버스트  ·  WASAPI 전 대기: %u 프레임 (%.2f ms)",
                    queueBursts, pendingFrames,
                    1000.0 * static_cast<double>(pendingFrames) / rate);
                ImGui::TextWrapped("현재 버스트 잔여: %u  ·  WASAPI 렌더 버퍼: %u 프레임 (%.2f ms)",
                    activeBurstRemaining, renderBufferFrames,
                    1000.0 * static_cast<double>(renderBufferFrames) / rate);
                ImGui::TextWrapped("파이프라인 대기 추정: %llu 프레임 (%.2f ms, 디코더·장치 지연 제외)",
                    pipelineFrames, 1000.0 * static_cast<double>(pipelineFrames) / rate);
                ImGui::TextWrapped("인코딩 시간: 최근 %llu / 최대 %llu us  ·  렌더 이벤트: 최근 %llu / 최대 %llu us",
                    encodeLastUs, encodeMaxUs, renderLastUs, renderMaxUs);

                const LONG filterState = ReadMeterLong(&state->surroundFilterState);
                const LONG filterHop = ReadMeterLong(&state->surroundFilterHopFrames);
                const unsigned long long filterFifo = ReadMeterCounter(&state->surroundFilterFifoFrames);
                const LONG filterTarget = ReadMeterLong(&state->surroundFilterTargetFrames);
                const char* filterLabel = "사용 안 함";
                switch (filterState) {
                    case 1: filterLabel = "스테레오 FFT 업믹스"; break;
                    case 2: filterLabel = "다이내믹 스테레오 FFT 업믹스"; break;
                    case 3: filterLabel = "FFT 준비 중"; break;
                    case 4: filterLabel = "네이티브 5.1 · FFT 우회"; break;
                    case 5: filterLabel = "네이티브 입력 유지 · FFT 사전 준비"; break;
                    case 6: filterLabel = "타임 도메인 매트릭스 · 입력 대기"; break;
                    case 7: filterLabel = "타임 도메인 매트릭스 적용 중 (스테레오 감지)"; break;
                    case 8: filterLabel = "네이티브 5.1 / 7.1 유지 (매트릭스 우회)"; break;
                    case 9: filterLabel = "센터 다운믹스 적용 중 (4.1 / 4.0 레이아웃)"; break;
                    case 10: filterLabel = "센터 없는 서라운드 업믹스 적용 중 (4.1 / 4.0 레이아웃)"; break;
                    case 11: filterLabel = "FFmpeg surround 업믹스 적용 중 (스테레오 입력)"; break;
                    case 12: filterLabel = "FFmpeg surround 업믹스 적용 중 (5.1 입력의 스테레오 감지)"; break;
                    case 13: filterLabel = "FFmpeg surround 필터 준비 중"; break;
                    case 14: filterLabel = "네이티브 5.1 유지 (FFmpeg surround 우회)"; break;
                    case 15: filterLabel = "적응형 다중 대역 서라운드 업믹스 (스테레오 입력)"; break;
                    case 16: filterLabel = "적응형 다중 대역 서라운드 업믹스 (5.1 입력의 스테레오 감지)"; break;
                    case 17: filterLabel = "네이티브 5.1 유지 (적응형 업믹서 우회)"; break;
                    case 18: filterLabel = "DSU 방식 다중 대역 스티어링 (스테레오 입력)"; break;
                    case 19: filterLabel = "DSU 방식 다중 대역 스티어링 (5.1 입력의 스테레오 감지)"; break;
                    case 20: filterLabel = "네이티브 5.1 유지 (DSU 방식 업믹서 우회)"; break;
                    case 21: filterLabel = "Auro-Matic 방식 적응형 초기반사 공간화 (스테레오 입력)"; break;
                    case 22: filterLabel = "Auro-Matic 방식 적응형 공간화 (5.1 입력의 스테레오 감지)"; break;
                    case 23: filterLabel = "네이티브 5.1 유지 (Auro-Matic 방식 업믹서 우회)"; break;
                    case 24: filterLabel = "Pro Logic II 방식 방향성 매트릭스 (스테레오 입력)"; break;
                    case 25: filterLabel = "Pro Logic II 방식 방향성 매트릭스 (5.1 입력의 스테레오 감지)"; break;
                    case 26: filterLabel = "네이티브 5.1 유지 (Pro Logic II 방식 업믹서 우회)"; break;
                    default: break;
                }
                ImGui::TextWrapped("업믹스 처리: %s", filterLabel);
                if (filterHop > 0) {
                    if (filterState >= 11 && filterState <= 14) {
                        ImGui::TextWrapped("FFmpeg 필터 홉: %ld 프레임 (%.2f ms)  ·  FIFO: %llu / %ld 프레임 (%.2f / %.2f ms)",
                            filterHop, 1000.0 * static_cast<double>(filterHop) / rate,
                            filterFifo, filterTarget,
                            1000.0 * static_cast<double>(filterFifo) / rate,
                            1000.0 * static_cast<double>(filterTarget) / rate);
                        ImGui::TextDisabled("FFmpeg surround 필터의 홉과 FIFO 기준이며 전체 출력 지연 시간은 아닙니다.");
                    } else {
                        ImGui::TextWrapped("FFT 홉: %ld 프레임 (%.2f ms)  ·  FIFO: %llu / %ld 프레임 (%.2f / %.2f ms)",
                            filterHop, 1000.0 * static_cast<double>(filterHop) / rate,
                            filterFifo, filterTarget,
                            1000.0 * static_cast<double>(filterFifo) / rate,
                            1000.0 * static_cast<double>(filterTarget) / rate);
                        ImGui::TextDisabled("FFT 홉과 FIFO는 업믹스 필터 기준이며 전체 출력 지연 시간은 아닙니다.");
                    }
                }
            } else {
                ImGui::TextDisabled("엔진 진단 정보를 기다리는 중입니다. 잠시 후 다시 확인해 주세요.");
            }
        }

        ImGui::Spacing();


        } else if(g_activePage==2) {
            ImGui::Text("Audio & Encoder Settings");
            ImGui::TextDisabled("Changes are applied live to the running audio engine.");
            ImGui::Spacing();
if (DrawSectionCollapsingHeader(ControlIcon::Devices, "오디오 장치 및 출력 형식", ImGuiTreeNodeFlags_DefaultOpen)) {
            // Loopback Capture Toggle
            if (ImGui::Checkbox("재생 장치에서 캡처 (렌더 전용 가상 5.1 장치에 필요)", &g_loopback)) {
                const auto& newDevs = g_loopback ? g_renderDevices : g_captureDevices;
                g_selectedInDevice = FindDeviceBySubstring(newDevs, g_loopback ? "CABLE Input" : "CABLE Output");
                if (g_selectedInDevice < 0 && !newDevs.empty()) g_selectedInDevice = 0;
                TriggerApplySettings();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("가상 5.1 렌더 전용 장치를 사용할 때 켜 두세요. VB-CABLE CABLE Output처럼 실제 녹음 장치를 선택한 경우에만 끄면 낮은 지연 시간의 공유 모드를 요청할 수 있습니다.");
            ImGui::NewLine();
            ImGui::TextDisabled(g_loopback ? "재생 장치 · Windows 기본 오디오 주기" : "녹음 장치 · 지원 시 5 ms (안정 / 여유 모드에서는 10 ms)");

            const auto& inDevs = g_loopback ? g_renderDevices : g_captureDevices;

            // Input Device
            std::string inCurrentName = (g_selectedInDevice >= 0 && static_cast<size_t>(g_selectedInDevice) < inDevs.size())
                ? ToUtf8(inDevs[static_cast<size_t>(g_selectedInDevice)].name) : "입력 장치 선택";
            const char* inComboLabel = g_loopback ? "재생 / 루프백 장치" : "녹음 장치";
            ImGui::TextDisabled("%s", inComboLabel);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##input_device", inCurrentName.c_str())) {
                for (int i = 0; i < static_cast<int>(inDevs.size()); ++i) {
                    const bool isSel = (g_selectedInDevice == i);
                    if (ImGui::Selectable(ToUtf8(inDevs[static_cast<size_t>(i)].name).c_str(), isSel)) {
                        g_selectedInDevice = i;
                        TriggerApplySettings();
                    }
                    if (isSel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            // Output S/PDIF Device. Iterate in place to avoid allocating a
            // temporary index vector on every rendered frame.
            std::string outCurrentName;
            if (g_outAutoSpdif) {
                outCurrentName = "광출력 장치 자동 검색";
            } else if (g_selectedOutDevice >= 0 && static_cast<size_t>(g_selectedOutDevice) < g_renderDevices.size()) {
                const auto& dev = g_renderDevices[static_cast<size_t>(g_selectedOutDevice)];
                outCurrentName = ToUtf8(dev.name);
                if (dev.isSpdif) outCurrentName += " [광출력]";
            } else {
                outCurrentName = "출력 장치 선택";
            }

            ImGui::TextDisabled("디지털 출력 (S/PDIF)");
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##digital_output", outCurrentName.c_str())) {
                const bool isAutoSel = g_outAutoSpdif;
                if (ImGui::Selectable("광출력 장치 자동 검색 (권장)", isAutoSel)) {
                    g_outAutoSpdif = true;
                    TriggerApplySettings();
                }
                if (isAutoSel) ImGui::SetItemDefaultFocus();

                ImGui::Separator();

                bool hasCompatibleDevice = false;
                for (int i = 0; i < static_cast<int>(g_renderDevices.size()); ++i) {
                    const auto& dev = g_renderDevices[static_cast<size_t>(i)];
                    if (!g_showAllRenderDevices && !IsOutputAllowedForMode(dev, g_outputMode)) continue;
                    hasCompatibleDevice = true;
                    const bool isSel = (!g_outAutoSpdif && g_selectedOutDevice == i);
                    std::string devLabel = ToUtf8(dev.name);
                    if (dev.isSpdif) devLabel += " [광출력]";
                    if (dev.supportsDts && dev.supportsAc3) devLabel += " (DTS + AC-3)";
                    else if (dev.supportsDts) devLabel += " (DTS)";
                    else if (dev.supportsAc3) devLabel += " (AC-3)";
                    else devLabel += " (PCM 전용)";

                    if (ImGui::Selectable(devLabel.c_str(), isSel)) {
                        g_outAutoSpdif = false;
                        g_selectedOutDevice = i;
                        TriggerApplySettings();
                    }
                    if (isSel) ImGui::SetItemDefaultFocus();
                }
                if (!hasCompatibleDevice) ImGui::TextDisabled("현재 출력 형식을 지원하는 장치가 없습니다.");
                ImGui::EndCombo();
            }

            if (ImGui::Button("장치 새로 고침")) {
                RefreshDevices();
            }

            ImGui::Checkbox("호환되지 않는 장치와 아날로그 출력도 표시", &g_showAllRenderDevices);

            // Output Format
            const char* modes[] = { "DTS 5.1 서라운드", "돌비 디지털 5.1 (AC-3)", "PCM 스테레오 2.0 (통과 출력)" };
            if (ImGui::Combo("출력 형식", &g_outputMode, modes, IM_ARRAYSIZE(modes))) {
                if (!g_outAutoSpdif && g_selectedOutDevice >= 0 && static_cast<size_t>(g_selectedOutDevice) < g_renderDevices.size()) {
                    if (!IsOutputAllowedForMode(g_renderDevices[static_cast<size_t>(g_selectedOutDevice)], g_outputMode)) {
                        g_outAutoSpdif = true; // Fallback to auto if selected device is incompatible
                    }
                }
                TriggerApplySettings();
            }

            // Bitrates
            if (g_outputMode == 0) { // DTS
                const char* dtsRates[] = { "1536 kbps (최고 음질)", "768 kbps (높은 호환성)" };
                if (ImGui::Combo("DTS 비트레이트", &g_dtsBitrate, dtsRates, IM_ARRAYSIZE(dtsRates))) {
                    TriggerApplySettings();
                }
            } else if (g_outputMode == 1) { // AC3
                const char* ac3Rates[] = { "640 kbps (최고 광출력 음질)", "448 kbps (DVD 표준)" };
                if (ImGui::Combo("AC-3 비트레이트", &g_ac3Bitrate, ac3Rates, IM_ARRAYSIZE(ac3Rates))) {
                    TriggerApplySettings();
                }
            }

        }

        ImGui::Spacing();

        // --- Surround processing and latency ---
        if (DrawSectionCollapsingHeader(ControlIcon::Surround, "서라운드 및 지연 시간", ImGuiTreeNodeFlags_DefaultOpen)) {
            const char* latencies[] = {
                "최저 지연 (AC-3 / DTS: 128 / 512 샘플)",
                "빠르게 (384 / 640 샘플)",
                "균형 (512 / 768 샘플, 권장)",
                "안정 (768 / 1024 샘플)",
                "여유 (1024 / 1536 샘플)"
            };
            if (ImGui::Combo("지연 시간 설정", &g_latencyPreset, latencies, IM_ARRAYSIZE(latencies))) {
                TriggerApplySettings();
            }

            if (ImGui::Checkbox("안전 버퍼 직접 설정 (실험적)", &g_useCustomSafeFrames)) {
                if (g_useCustomSafeFrames && g_safeFrames <= 0)
                    g_safeFrames = 128;
                TriggerApplySettings();
            }
            if (g_useCustomSafeFrames) {
                if (ImGui::SliderInt("안전 버퍼 (샘플)", &g_safeFrames, 32, 1536, "%d")) {
                    TriggerApplySettings();
                }
                ImGui::TextDisabled("값을 낮추면 지연은 줄지만 끊김이 생길 수 있습니다. 먼저 128을 사용해 보세요.");
            }

            const char* upmixes[] = {
                "자동 서라운드 (동적 5.1)",
                "전방 무대 (3.1 · 센터 + 서브우퍼)",
                "전방 무대 (3.0 · 사운드바)",
                "스테레오 + 서브우퍼 (2.1)",
                "항상 서라운드 (5.1)",
                "항상 전방 무대 (3.1)",
                "듀얼 스테레오 복사 (전방 좌우를 후방에)",
                "끔 (스테레오 2.0)",
                "타임 도메인 매트릭스 (5.1)",
                "매트릭스 + 네이티브 5.1 유지",
                "FFmpeg surround + 네이티브 5.1 유지",
                "적응형 다중 대역 매트릭스 + 네이티브 5.1 유지",
                "Dolby Surround Upmixer 방식 (DSU 다중 대역) + 네이티브 5.1 유지",
                "Auro-Matic 방식 (초기반사·공간 적응) + 네이티브 5.1 유지",
                "Dolby Pro Logic II 방식 (방향성 매트릭스) + 네이티브 5.1 유지"
            };
            if (ImGui::Combo("스테레오 업믹스", &g_upmixMode, upmixes, IM_ARRAYSIZE(upmixes))) {
                TriggerApplySettings();
            }
            if (g_upmixMode == 8)
                ImGui::TextWrapped("FFT와 FIFO를 사용하지 않습니다. 별도 서라운드 채널이 감지되지 않으면 스테레오를 매트릭스로 확장하고, 네이티브 멀티채널은 그대로 유지합니다.");
            else if (g_upmixMode == 9)
                ImGui::TextWrapped("4.1 / 4.0에서는 비전면 채널 RMS가 -66 dBFS 이상으로 40 ms 지속될 때 네이티브 5.1로 전환합니다. 전환 대기 중에는 양쪽 Front가 활성화된 경우 매트릭스를 유지하며, -72 dBFS 미만 상태가 250 ms 지속되면 매트릭스로 복귀합니다.");
            else if (g_upmixMode == 10)
                ImGui::TextWrapped("기존 매트릭스 + 네이티브 5.1 모드와 동일한 채널 감지·보호·4.1/4.0 라우팅을 사용하며, 스테레오 업믹스 계산만 FFmpeg surround 필터로 처리합니다. 네이티브 5.1 채널은 필터를 우회합니다.");
            else if (g_upmixMode == 11)
                ImGui::TextWrapped("기존 3대역 적응형 매트릭스 모드입니다. 좌우 상관도와 폭을 추적해 후방 확산을 생성합니다.");
            else if (g_upmixMode == 12)
                ImGui::TextWrapped("공개된 Dolby DSU 설계 원리인 지각 기반 다중 대역 독립 스티어링을 참고합니다. 8개 크로스오버로 만든 9개 대역의 상관도·폭·팬·트랜지언트를 따로 분석합니다. 다만 Dolby의 비공개 FFT 구현/계수와 동일한 정식 DSU는 아닙니다.");
            else if (g_upmixMode == 13)
                ImGui::TextWrapped("원본 전면 L/R은 그대로 유지하면서 적응형 초기 반사와 확산 음장을 서라운드에 추가합니다. Auro-Matic의 공개된 공간 적응 원리를 5.1 수평 채널에 맞춘 독자 구현이며, AC-3/DTS 5.1에는 실제 높이 채널이 없습니다.");
            else if (g_upmixMode == 14)
                ImGui::TextWrapped("좌우/센터/서라운드 방향성 파워를 대역별로 추적하는 매트릭스 스티어링, 10ms 서라운드 지연, 7kHz 서라운드 대역 제한을 사용합니다. Pro Logic II의 공개 동작 원리를 참고한 독자 구현이며 정식 Dolby 디코더는 아닙니다.");
            else if (g_upmixMode == 0)
                ImGui::TextWrapped("입력 신호를 자동으로 판별합니다. 스테레오는 서라운드로 확장하고, 원본 5.1 채널은 유지합니다.");

            if (g_upmixMode == 0 || g_upmixMode == 4 || g_upmixMode == 6 ||
                g_upmixMode == 9 || g_upmixMode == 10 || g_upmixMode == 11 ||
                g_upmixMode == 12 || g_upmixMode == 13 || g_upmixMode == 14) {
                const char* speakerLayouts[] = {
                    "5.1 (센터 + 서브우퍼)",
                    "4.1 (센터 없음 · 서브우퍼 사용)",
                    "4.0 (센터 · 서브우퍼 없음)"
                };
                if (ImGui::Combo("스피커 구성", &g_speakerLayout, speakerLayouts, IM_ARRAYSIZE(speakerLayouts))) {
                    TriggerApplySettings();
                }
                if (g_speakerLayout == 0) {
                    ImGui::TextWrapped("5.1: 원본 센터, LFE, 서라운드 채널을 각각 유지합니다.");
                } else if (g_speakerLayout == 1) {
                    ImGui::TextWrapped("4.1: 원본 센터를 전방 좌·우로 분배합니다. LFE와 서라운드 채널은 유지합니다.");
                } else {
                    ImGui::TextWrapped("4.0: 원본 센터와 LFE를 전방 좌·우로 분배하고, 센터·LFE 출력은 비웁니다.");
                }
            }

            const char* activeModeStr = (g_outputMode == 0) ? "DTS 5.1" : ((g_outputMode == 1) ? "돌비 디지털 (AC-3)" : "PCM 스테레오");
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.20f, 0.85f, 0.65f, 1.0f), "현재 형식: %s  ·  %s 지연 시간", activeModeStr, latencies[g_latencyPreset]);
        }

        ImGui::Spacing();

        // --- Speaker level controls ---
        if (DrawSectionCollapsingHeader(ControlIcon::Speakers, "스피커별 음량 조절", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool gainsChanged = false;

            for (size_t i = 0; i < 6; ++i) {
                ImGui::PushID(static_cast<int>(i));

                // Mute button
                if (g_channelMute[i]) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.7f, 0.2f, 0.2f, 1.0f));
                    if (ImGui::Button("음소거 해제", ImVec2(82, 0))) {
                        g_channelMute[i] = false;
                        gainsChanged = true;
                    }
                    ImGui::PopStyleColor();
                } else {
                    if (ImGui::Button("음소거", ImVec2(82, 0))) {
                        g_channelMute[i] = true;
                        gainsChanged = true;
                    }
                }

                ImGui::SameLine();
                char sliderLabel[64];
                snprintf(sliderLabel, sizeof(sliderLabel), "%s (%s)", kChannelNames[i], kChannelFullNames[i]);

                if (g_channelMute[i]) {
                    int dummy = -60;
                    ImGui::BeginDisabled();
                    ImGui::SliderInt(sliderLabel, &dummy, -60, 0, "음소거");
                    ImGui::EndDisabled();
                } else {
                    if (ImGui::SliderInt(sliderLabel, &g_gainDb[i], -60, 0, "%d dB")) {
                        gainsChanged = true;
                    }
                }

                ImGui::PopID();
            }

            ImGui::Spacing();
            if (ImGui::Button("모든 채널을 0 dB로 초기화")) {
                for (size_t i = 0; i < 6; ++i) {
                    g_gainDb[i] = 0;
                    g_channelMute[i] = false;
                }
                gainsChanged = true;
            }

            if (gainsChanged) {
                WriteControlFile(false, 0);
            }
        }


        } else {
            ImGui::BeginChild("AboutHeroCard",ImVec2(0.0f,Ui(260.0f)),true);
            const ImVec2 aboutPos=ImGui::GetCursorScreenPos();
            ImDrawList* d=ImGui::GetWindowDrawList();
            d->AddRectFilled(aboutPos,ImVec2(aboutPos.x+Ui(92.0f),aboutPos.y+Ui(92.0f)),
                             IM_COL32(239,243,255,255),Ui(24.0f));
            DrawControlIcon(d,ControlIcon::Brand,ImVec2(aboutPos.x+Ui(46.0f),aboutPos.y+Ui(46.0f)),
                            64.0f,IM_COL32(55,91,239,255));
            ImGui::Dummy(ImVec2(Ui(92.0f),Ui(102.0f)));
            ImGui::Text("Project 5.1");
            ImGui::TextDisabled("Version %s  ·  DTS 5.1  ·  AC-3 5.1  ·  PCM 2.0",VAC3_VERSION);
            ImGui::Separator();
            ImGui::TextWrapped("Windows real-time audio processor for Dolby Digital (AC-3), DTS, and PCM stereo output. The control center configures the WASAPI engine and monitors six-channel audio levels.");
            ImGui::EndChild();
            ImGui::Spacing();
            ImGui::Text("Audio engine");
            ImGui::BulletText("WASAPI capture and digital passthrough");
            ImGui::BulletText("FFmpeg AC-3 / DTS real-time encoding");
            ImGui::BulletText("Six-channel speaker routing and live trims");
            ImGui::BulletText("DirectX 11 hardware-accelerated interface");
            ImGui::Spacing();
            ImGui::TextDisabled("GitHub: estacia / virtual-ac3-encoder_Dual");
        }

        ImGui::EndChild(); // PageWorkspace
        ImGui::End(); // MainControlPanel

        // Rendering
        ImGui::Render();
        const float clear_color[4] = { 0.945f, 0.957f, 0.978f, 1.00f };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        g_pSwapChain->Present(1, 0); // VSync 60 FPS
    }

    // Cleanup
    g_meterMem.Close();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(g_hWnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    if (hSingleInstanceMutex) CloseHandle(hSingleInstanceMutex);
    CoUninitialize();

    return 0;
}
