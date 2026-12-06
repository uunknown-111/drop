#pragma once

#include "core/types.hpp"
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace drop {

class ZipInspector {
public:
    using InspectCallback = std::function<void(const std::vector<ZipEntryInfo>& entries, const std::wstring& error)>;
    using ExtractCallback = std::function<void(bool ok, const std::wstring& savedPath, const std::wstring& error)>;

    ZipInspector() = default;
    ~ZipInspector();

    void InspectAsync(const std::wstring& url, uint64_t knownLength, InspectCallback cb);
    void ExtractEntryAsync(const std::wstring& url, const ZipEntryInfo& entry, const std::wstring& destDir, ExtractCallback cb);

    // Starts a lightweight localhost HTTP Range proxy for a Store (method 0) ZIP entry so LibVLC can stream & seek directly
    std::wstring StartLocalStreamProxy(const std::wstring& url, const ZipEntryInfo& entry);
    void StopStreamProxy();

private:
    static bool FetchByteRange(const std::wstring& url, uint64_t start, uint64_t end, std::vector<uint8_t>& outBytes);
    static bool ResolveEntryDataOffset(const std::wstring& url, const ZipEntryInfo& entry, uint64_t& outDataStart);

    std::thread inspectThread_;
    std::thread extractThread_;

    std::atomic<bool> stopProxy_{ false };
    uintptr_t listenSocket_ = static_cast<uintptr_t>(-1);
    std::thread proxyThread_;
    std::mutex proxyMutex_;
};

} // namespace drop
