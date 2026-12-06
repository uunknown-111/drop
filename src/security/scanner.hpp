#pragma once

#include "core/types.hpp"
#include <functional>
#include <string>

namespace drop {

class SecurityScanner {
public:
    // Runs magic-byte spoofing check + Windows Defender CLI (-DisableRemediation)
    static ScanOutcome ScanStagedFile(const std::wstring& stagingPath, const std::wstring& targetFileName);

    // Atomically moves staged file into chosen destination folder (resolving filename collisions)
    static bool MoveToFolder(const std::wstring& stagingPath, const std::wstring& destDir, const std::wstring& targetFileName, std::wstring& outFinalPath);

    // Atomically moves staged file into user's Downloads folder (resolving filename collisions)
    static bool MoveToDownloads(const std::wstring& stagingPath, const std::wstring& targetFileName, std::wstring& outFinalPath);

    // Permanently deletes the staged file
    static bool DeleteStagedFile(const std::wstring& stagingPath);

    // Opens Explorer highlighting the downloaded file
    static void RevealInExplorer(const std::wstring& filePath);

    // Returns default Downloads folder path
    static std::wstring GetDownloadsFolder();

    // Opens native Windows 11 folder picker dialog
    static std::wstring PickFolderDialog(HWND owner, const std::wstring& initialDir);

private:
    static bool CheckMagicByteSpoofing(const std::wstring& filePath, const std::wstring& targetFileName, std::wstring& outReason);
    static std::wstring FindDefenderCliPath();
    static bool RunDefenderScan(const std::wstring& filePath, bool& outThreatFound, std::wstring& outDetail);
};

} // namespace drop
