#pragma once

#include <string>

namespace drop {

struct VlcStatus {
    bool reachable = false;
    bool playing = false;
    std::wstring currentTitle;
};

class VlcLauncher {
public:
    static constexpr unsigned short kHttpPort = 37281;

    static std::wstring FindInstalledVlcExe();
    static bool IsVlcInstalled();

    static bool IsLiveSyncConfigured();
    static bool SetLiveSyncConfigured(bool enable);

    static VlcStatus QueryLiveStatus();
    static bool ApplySubtitleLive(const std::wstring& srtPath);
    static bool LaunchVideo(const std::wstring& mediaOrStreamUrl, const std::wstring& subFilePath = L"");
};

} // namespace drop
