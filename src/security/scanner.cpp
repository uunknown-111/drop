#include "security/scanner.hpp"

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

namespace drop {

namespace {
std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    return s;
}

bool IsMediaOrDocExtension(const std::wstring& ext) {
    static const wchar_t* kNonExecExts[] = {
        L".mp4", L".mkv", L".avi", L".mov", L".webm", L".mp3", L".wav", L".flac",
        L".jpg", L".jpeg", L".png", L".gif", L".webp", L".pdf", L".txt", L".srt"
    };
    for (const auto* e : kNonExecExts) {
        if (ext == e) return true;
    }
    return false;
}
} // namespace

bool SecurityScanner::CheckMagicByteSpoofing(const std::wstring& filePath, const std::wstring& targetFileName, std::wstring& outReason) {
    std::filesystem::path target(targetFileName);
    std::wstring ext = ToLower(target.extension().wstring());
    if (!IsMediaOrDocExtension(ext)) {
        return true; // Executables/archives allowed to have MZ/ZIP headers
    }

    std::ifstream ifs(filePath, std::ios::binary);
    if (!ifs) return true;

    unsigned char header[16]{};
    ifs.read(reinterpret_cast<char*>(header), sizeof(header));
    std::streamsize n = ifs.gcount();
    if (n < 4) return true;

    // Windows PE executable ("MZ") masquerading as media/document
    if (header[0] == 'M' && header[1] == 'Z') {
        outReason = L"Spoofed file: Windows executable (PE) disguised as " + ext;
        return false;
    }
    // Linux ELF binary
    if (header[0] == 0x7F && header[1] == 'E' && header[2] == 'L' && header[3] == 'F') {
        outReason = L"Spoofed file: ELF binary disguised as " + ext;
        return false;
    }
    // Windows batch/powershell/script masquerading as video/image
    if (header[0] == '#' && header[1] == '!') {
        outReason = L"Spoofed file: Executable script disguised as " + ext;
        return false;
    }
    return true;
}

std::wstring SecurityScanner::FindDefenderCliPath() {
    // 1. Check latest Platform directory in ProgramData
    wchar_t progData[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"ProgramData", progData, MAX_PATH) > 0) {
        std::filesystem::path platformRoot = std::filesystem::path(progData) / L"Microsoft" / L"Windows Defender" / L"Platform";
        std::error_code ec;
        if (std::filesystem::exists(platformRoot, ec)) {
            std::filesystem::path newest;
            for (const auto& entry : std::filesystem::directory_iterator(platformRoot, ec)) {
                if (entry.is_directory()) {
                    auto candidate = entry.path() / L"MpCmdRun.exe";
                    if (std::filesystem::exists(candidate, ec)) {
                        if (newest.empty() || entry.path().filename() > newest.parent_path().filename()) {
                            newest = candidate;
                        }
                    }
                }
            }
            if (!newest.empty()) return newest.wstring();
        }
    }

    // 2. Fallback to standard Program Files path
    wchar_t progFiles[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"ProgramFiles", progFiles, MAX_PATH) > 0) {
        std::filesystem::path fallback = std::filesystem::path(progFiles) / L"Windows Defender" / L"MpCmdRun.exe";
        std::error_code ec;
        if (std::filesystem::exists(fallback, ec)) {
            return fallback.wstring();
        }
    }
    return {};
}

bool SecurityScanner::RunDefenderScan(const std::wstring& filePath, bool& outThreatFound, std::wstring& outDetail) {
    outThreatFound = false;
    std::wstring cli = FindDefenderCliPath();
    if (cli.empty()) {
        outDetail = L"Defender CLI not found (local check passed)";
        return false;
    }

    // -DisableRemediation ensures Defender reports threat without auto-deleting,
    // allowing user to choose [Force Keep] or [Delete & Clean].
    std::wstring cmdLine = L"\"" + cli + L"\" -Scan -ScanType 3 -File \"" + filePath + L"\" -DisableRemediation";

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hReadPipe = nullptr;
    HANDLE hWritePipe = nullptr;
    if (!CreatePipe(&hReadPipe, &hWritePipe, &sa, 0)) {
        outDetail = L"Could not start scanner pipe";
        return false;
    }
    SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = hWritePipe;
    si.hStdError = hWritePipe;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');

    BOOL created = CreateProcessW(
        nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi
    );
    CloseHandle(hWritePipe);

    if (!created) {
        CloseHandle(hReadPipe);
        outDetail = L"Could not launch Windows Defender";
        return false;
    }

    std::string output;
    char buf[512];
    DWORD readBytes = 0;
    while (ReadFile(hReadPipe, buf, sizeof(buf) - 1, &readBytes, nullptr) && readBytes > 0) {
        buf[readBytes] = '\0';
        output.append(buf);
    }
    CloseHandle(hReadPipe);

    WaitForSingleObject(pi.hProcess, 60000);
    DWORD exitCode = 0;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (exitCode == 2) {
        outThreatFound = true;
        // Try extracting threat name from output if present
        auto pos = output.find("Threat");
        if (pos != std::string::npos) {
            auto endLine = output.find_first_of("\r\n", pos);
            std::string line = output.substr(pos, (endLine == std::string::npos) ? 64 : std::min<size_t>(64, endLine - pos));
            int wlen = MultiByteToWideChar(CP_UTF8, 0, line.c_str(), -1, nullptr, 0);
            if (wlen > 1) {
                std::wstring wline(wlen - 1, L'\0');
                MultiByteToWideChar(CP_UTF8, 0, line.c_str(), -1, wline.data(), wlen);
                outDetail = L"Defender: " + wline;
                return true;
            }
        }
        outDetail = L"Windows Defender flagged potential threat";
        return true;
    }

    if (exitCode == 0) {
        outDetail = L"Verified clean by Windows Defender";
        return true;
    }

    outDetail = L"Local checks passed (Defender exited with code " + std::to_wstring(exitCode) + L")";
    return false;
}

ScanOutcome SecurityScanner::ScanStagedFile(const std::wstring& stagingPath, const std::wstring& targetFileName) {
    ScanOutcome outcome{};
    outcome.stagingPath = stagingPath;

    // 1. Magic-byte spoofing check
    std::wstring spoofReason;
    if (!CheckMagicByteSpoofing(stagingPath, targetFileName, spoofReason)) {
        outcome.clean = false;
        outcome.reason = spoofReason;
        return outcome;
    }

    // 2. Windows Defender CLI scan
    bool threatFound = false;
    std::wstring detail;
    RunDefenderScan(stagingPath, threatFound, detail);
    if (threatFound) {
        outcome.clean = false;
        outcome.reason = detail;
    } else {
        outcome.clean = true;
        outcome.reason = detail.empty() ? L"Verified clean" : detail;
    }
    return outcome;
}

std::wstring SecurityScanner::GetDownloadsFolder() {
    PWSTR downloads = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &downloads)) && downloads) {
        result = downloads;
        CoTaskMemFree(downloads);
    }
    return result;
}

bool SecurityScanner::MoveToFolder(const std::wstring& stagingPath, const std::wstring& destDir, const std::wstring& targetFileName, std::wstring& outFinalPath) {
    std::wstring resolvedDir = destDir.empty() ? GetDownloadsFolder() : destDir;
    if (resolvedDir.empty()) return false;

    std::filesystem::path dlDir(resolvedDir);
    std::error_code ec;
    std::filesystem::create_directories(dlDir, ec);

    std::filesystem::path base(targetFileName);
    std::wstring stem = base.stem().wstring();
    std::wstring ext  = base.extension().wstring();

    std::filesystem::path candidate = dlDir / base.filename();
    int suffix = 1;
    while (std::filesystem::exists(candidate, ec)) {
        candidate = dlDir / (stem + L" (" + std::to_wstring(suffix++) + L")" + ext);
    }

    if (MoveFileExW(stagingPath.c_str(), candidate.c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
        outFinalPath = candidate.wstring();
        return true;
    }
    return false;
}

bool SecurityScanner::MoveToDownloads(const std::wstring& stagingPath, const std::wstring& targetFileName, std::wstring& outFinalPath) {
    return MoveToFolder(stagingPath, GetDownloadsFolder(), targetFileName, outFinalPath);
}

std::wstring SecurityScanner::PickFolderDialog(HWND owner, const std::wstring& initialDir) {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return {};
    }

    DWORD options = 0;
    if (SUCCEEDED(dlg->GetOptions(&options))) {
        dlg->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    dlg->SetTitle(L"Select Download Folder");

    if (!initialDir.empty()) {
        Microsoft::WRL::ComPtr<IShellItem> startFolder;
        if (SUCCEEDED(SHCreateItemFromParsingName(initialDir.c_str(), nullptr, IID_PPV_ARGS(&startFolder)))) {
            dlg->SetFolder(startFolder.Get());
        }
    }

    if (FAILED(dlg->Show(owner))) {
        return {};
    }

    Microsoft::WRL::ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) {
        return {};
    }

    PWSTR path = nullptr;
    std::wstring result;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
        result = path;
        CoTaskMemFree(path);
    }
    return result;
}

bool SecurityScanner::DeleteStagedFile(const std::wstring& stagingPath) {
    if (stagingPath.empty()) return true;
    return DeleteFileW(stagingPath.c_str()) != 0 || GetLastError() == ERROR_FILE_NOT_FOUND;
}

void SecurityScanner::RevealInExplorer(const std::wstring& filePath) {
    if (filePath.empty()) return;
    std::wstring params = L"/select,\"" + filePath + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
}

} // namespace drop
