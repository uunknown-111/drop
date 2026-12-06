#pragma once

#include "core/types.hpp"
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace drop {

class Downloader {
public:
    using CheckCallback    = std::function<void(const LinkInfo&)>;
    using ProgressCallback = std::function<void(const ProgressSnapshot&, const DownloadResumeInfo&)>;
    using CompleteCallback = std::function<void(DownloadStatus status, const DownloadResumeInfo& resumeInfo, const std::wstring& error)>;

    Downloader();
    ~Downloader();

    void CheckLinkAsync(const std::wstring& url, CheckCallback cb);
    void StartDownloadAsync(
        const LinkInfo& info,
        DownloadMode mode,
        ProgressCallback onProgress,
        CompleteCallback onComplete,
        const DownloadResumeInfo* resumeFrom = nullptr
    );
    void Pause();
    void Cancel();

    static std::wstring GetAppDataDirectory();
    static std::wstring GetStagingDirectory();
    static std::wstring SanitizeFileName(const std::wstring& name);

private:
    struct ParsedUrl {
        bool valid = false;
        bool isHttps = true;
        std::wstring host;
        uint16_t port = 443;
        std::wstring pathAndQuery;
    };

    static ParsedUrl ParseUrl(const std::wstring& url);
    static std::wstring ExtractFileNameFromHeader(const std::wstring& contentDisposition);
    static std::wstring ExtractFileNameFromUrl(const std::wstring& url);

    LinkInfo ProbeLink(const std::wstring& url);
    DownloadStatus DownloadSingleStream(
        const ParsedUrl& parsed,
        const std::wstring& stagingPath,
        uint64_t totalBytes,
        bool supportsRanges,
        DownloadResumeInfo& inOutResume,
        ProgressCallback& onProgress,
        std::wstring& outError
    );
    DownloadStatus DownloadParallelChunks(
        const ParsedUrl& parsed,
        const std::wstring& stagingPath,
        uint64_t totalBytes,
        DownloadResumeInfo& inOutResume,
        ProgressCallback& onProgress,
        std::wstring& outError
    );

    void JoinWorker();

    std::atomic<bool> cancelFlag_{ false };
    std::atomic<bool> pauseFlag_{ false };
    std::thread worker_;
    std::mutex workerMutex_;
};

} // namespace drop
