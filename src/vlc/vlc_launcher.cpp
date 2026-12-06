#include "vlc/vlc_launcher.hpp"
#include "core/utf.hpp"

#include <windows.h>
#include <winhttp.h>
#include <shlobj.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace drop {

namespace {
std::wstring ReadRegString(HKEY root, const wchar_t* subKey, const wchar_t* valueName) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) return {};
    wchar_t buf[1024]{};
    DWORD cb = sizeof(buf);
    DWORD type = 0;
    std::wstring out;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        out = buf;
    }
    RegCloseKey(hKey);
    return out;
}

std::wstring GetVlcRcPath() {
    PWSTR appData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        dir = appData;
        CoTaskMemFree(appData);
    }
    if (dir.empty()) return {};
    return (std::filesystem::path(dir) / L"vlc" / L"vlcrc").wstring();
}

std::string UrlEncodeComponent(const std::string& s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '/' || c == ':') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0x0F]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::wstring PathToFileUri(const std::wstring& winPath) {
    std::wstring p = winPath;
    for (wchar_t& c : p) {
        if (c == L'\\') c = L'/';
    }
    if (!p.empty() && p[0] != L'/') {
        p = L"file:///" + p;
    } else {
        p = L"file://" + p;
    }
    return p;
}

bool HttpLocalVlcGet(const std::wstring& pathAndQuery, DWORD timeoutMs, DWORD& outStatus, std::string& outBody) {
    outStatus = 0;
    outBody.clear();
    HINTERNET hSession = WinHttpOpen(L"Drop/2.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

    HINTERNET hConn = WinHttpConnect(hSession, L"127.0.0.1", VlcLauncher::kHttpPort, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        return false;
    }

    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", pathAndQuery.c_str(), nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    bool ok = false;
    if (hReq) {
        // Basic auth for username="" password="drop" -> Base64(":drop") = "OmRyb3A="
        const wchar_t* hdr = L"Authorization: Basic OmRyb3A=\r\n";
        if (WinHttpSendRequest(hReq, hdr, static_cast<DWORD>(wcslen(hdr)),
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hReq, nullptr)) {
            DWORD sz = sizeof(outStatus);
            WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &outStatus, &sz, WINHTTP_NO_HEADER_INDEX);
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                std::string chunk(avail, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(hReq, chunk.data(), avail, &read) || read == 0) break;
                chunk.resize(read);
                outBody.append(chunk);
            }
            ok = (outStatus == 200);
        }
        WinHttpCloseHandle(hReq);
    }
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return ok;
}

std::string ExtractJsonField(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    auto p = json.find(needle);
    if (p == std::string::npos) return {};
    p = json.find(':', p + needle.size());
    if (p == std::string::npos) return {};
    p = json.find('"', p + 1);
    if (p == std::string::npos) return {};
    ++p;
    std::string val;
    for (size_t i = p; i < json.size(); ++i) {
        char c = json[i];
        if (c == '\\' && i + 1 < json.size()) {
            char n = json[++i];
            if (n == '"' || n == '\\' || n == '/') val.push_back(n);
            else if (n == 'n') val.push_back(' ');
        } else if (c == '"') {
            break;
        } else {
            val.push_back(c);
        }
    }
    return val;
}
} // namespace

std::wstring VlcLauncher::FindInstalledVlcExe() {
    const wchar_t* regKeys[] = {
        L"SOFTWARE\\VideoLAN\\VLC",
        L"SOFTWARE\\WOW6432Node\\VideoLAN\\VLC"
    };
    for (const wchar_t* rk : regKeys) {
        std::wstring installDir = ReadRegString(HKEY_LOCAL_MACHINE, rk, L"InstallDir");
        if (!installDir.empty()) {
            auto candidate = std::filesystem::path(installDir) / L"vlc.exe";
            if (std::filesystem::exists(candidate)) return candidate.wstring();
        }
        std::wstring direct = ReadRegString(HKEY_LOCAL_MACHINE, rk, L"");
        if (!direct.empty() && std::filesystem::exists(direct)) return direct;
    }

    const wchar_t* fallbacks[] = {
        L"C:\\Program Files\\VideoLAN\\VLC\\vlc.exe",
        L"C:\\Program Files (x86)\\VideoLAN\\VLC\\vlc.exe"
    };
    for (const wchar_t* fb : fallbacks) {
        if (std::filesystem::exists(fb)) return fb;
    }
    return {};
}

bool VlcLauncher::IsVlcInstalled() {
    return !FindInstalledVlcExe().empty();
}

bool VlcLauncher::IsLiveSyncConfigured() {
    std::wstring rcPath = GetVlcRcPath();
    if (rcPath.empty() || !std::filesystem::exists(rcPath)) return false;
    std::ifstream ifs(rcPath, std::ios::binary);
    std::string line;
    bool hasHttp = false, hasPwd = false;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("extraintf=", 0) == 0 && line.find("http") != std::string::npos) hasHttp = true;
        if (line == "http-password=drop") hasPwd = true;
    }
    return hasHttp && hasPwd;
}

bool VlcLauncher::SetLiveSyncConfigured(bool enable) {
    std::wstring rcPath = GetVlcRcPath();
    if (rcPath.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(rcPath).parent_path(), ec);

    std::vector<std::string> lines;
    {
        std::ifstream ifs(rcPath, std::ios::binary);
        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
    }

    auto setOrAdd = [&](const std::string& key, const std::string& val, bool removeKey) {
        std::string prefix = key + "=";
        std::string commented = "#" + prefix;
        bool updated = false;
        for (auto& l : lines) {
            if (l.rfind(prefix, 0) == 0 || l.rfind(commented, 0) == 0) {
                if (removeKey) {
                    l = commented + val;
                } else {
                    l = prefix + val;
                }
                updated = true;
                break;
            }
        }
        if (!updated && !removeKey) {
            lines.push_back(prefix + val);
        }
    };

    if (enable) {
        setOrAdd("extraintf", "http", false);
        setOrAdd("http-host", "127.0.0.1", false);
        setOrAdd("http-port", std::to_string(kHttpPort), false);
        setOrAdd("http-password", "drop", false);
        setOrAdd("subsdec-encoding", "UTF-8", false);
        setOrAdd("freetype-font", "Nirmala UI", false);
    } else {
        setOrAdd("extraintf", "", true);
    }

    std::ofstream ofs(rcPath, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    for (const auto& l : lines) {
        ofs << l << "\n";
    }
    return true;
}

VlcStatus VlcLauncher::QueryLiveStatus() {
    VlcStatus st{};
    DWORD code = 0;
    std::string body;
    if (!HttpLocalVlcGet(L"/requests/status.json", 400, code, body)) {
        return st;
    }
    st.reachable = true;
    std::string stateStr = ExtractJsonField(body, "state");
    st.playing = (stateStr == "playing" || stateStr == "paused");
    std::string fn = ExtractJsonField(body, "filename");
    if (fn.empty()) fn = ExtractJsonField(body, "title");
    st.currentTitle = Utf8ToWide(fn);
    return st;
}

bool VlcLauncher::ApplySubtitleLive(const std::wstring& srtPath) {
    if (srtPath.empty() || !std::filesystem::exists(srtPath)) return false;
    std::wstring uri = PathToFileUri(srtPath);
    std::string enc = UrlEncodeComponent(WideToUtf8(uri));
    std::wstring q = L"/requests/status.json?command=addsubtitle&val=" + Utf8ToWide(enc);

    DWORD code = 0;
    std::string body;
    return HttpLocalVlcGet(q, 1000, code, body);
}

bool VlcLauncher::LaunchVideo(const std::wstring& mediaOrStreamUrl, const std::wstring& subFilePath) {
    std::wstring vlcExe = FindInstalledVlcExe();
    if (vlcExe.empty()) return false;

    std::wstring cmd = L"\"" + vlcExe + L"\"";
    if (!mediaOrStreamUrl.empty()) {
        cmd += L" \"" + mediaOrStreamUrl + L"\"";
    }
    if (!subFilePath.empty() && std::filesystem::exists(subFilePath)) {
        cmd += L" --sub-file=\"" + subFilePath + L"\"";
    }
    cmd += L" --subsdec-encoding=UTF-8";
    cmd += L" --freetype-font=\"Nirmala UI\"";
    cmd += L" --extraintf=http --http-host=127.0.0.1 --http-port=" + std::to_wstring(kHttpPort) + L" --http-password=drop";

    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(vlcExe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                             0, nullptr, nullptr, &si, &pi);
    if (!ok) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

} // namespace drop
