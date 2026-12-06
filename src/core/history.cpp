#include "core/history.hpp"
#include "core/utf.hpp"
#include "net/downloader.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace drop {

namespace {
constexpr size_t kMaxHistoryEntries = 40;

std::wstring GetHistoryFilePath() {
    return (std::filesystem::path(Downloader::GetAppDataDirectory()) / L"history.tsv").wstring();
}

std::string CleanField(const std::wstring& w) {
    std::string s = WideToUtf8(w);
    for (char& ch : s) {
        if (ch == '\t' || ch == '\r' || ch == '\n') ch = ' ';
    }
    return s;
}

void SaveAll(const std::vector<HistoryEntry>& items) {
    std::ofstream ofs(GetHistoryFilePath(), std::ios::binary | std::ios::trunc);
    if (!ofs) return;
    for (const auto& e : items) {
        ofs << CleanField(e.title) << '\t'
            << CleanField(e.source) << '\t'
            << CleanField(e.kind) << '\t'
            << CleanField(e.subLang) << '\t'
            << e.lastPosMs << '\t'
            << e.durationMs << '\t'
            << e.fileSize << '\n';
    }
}
} // namespace

std::vector<HistoryEntry> HistoryStore::Load() {
    std::vector<HistoryEntry> out;
    std::ifstream ifs(GetHistoryFilePath(), std::ios::binary);
    if (!ifs) return out;

    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        std::vector<std::string> cols;
        std::stringstream ss(line);
        std::string part;
        while (std::getline(ss, part, '\t')) {
            cols.push_back(part);
        }
        if (cols.size() < 7) continue;

        HistoryEntry e{};
        e.title = Utf8ToWide(cols[0]);
        e.source = Utf8ToWide(cols[1]);
        e.kind = Utf8ToWide(cols[2]);
        e.subLang = Utf8ToWide(cols[3]);
        try {
            e.lastPosMs = std::stoll(cols[4]);
            e.durationMs = std::stoll(cols[5]);
            e.fileSize = std::stoull(cols[6]);
        } catch (...) {
            continue;
        }
        if (!e.source.empty()) {
            out.push_back(std::move(e));
        }
    }
    return out;
}

void HistoryStore::Upsert(const HistoryEntry& entry) {
    if (entry.source.empty()) return;
    auto items = Load();
    items.erase(std::remove_if(items.begin(), items.end(), [&](const HistoryEntry& x) {
        return _wcsicmp(x.source.c_str(), entry.source.c_str()) == 0;
    }), items.end());
    items.insert(items.begin(), entry);
    if (items.size() > kMaxHistoryEntries) {
        items.resize(kMaxHistoryEntries);
    }
    SaveAll(items);
}

int64_t HistoryStore::GetResumePositionMs(const std::wstring& source) {
    if (source.empty()) return 0;
    auto items = Load();
    for (const auto& e : items) {
        if (_wcsicmp(e.source.c_str(), source.c_str()) == 0) {
            // Skip tiny offsets or finished tail
            if (e.lastPosMs > 4000 && (e.durationMs <= 0 || e.lastPosMs + 8000 < e.durationMs)) {
                return e.lastPosMs;
            }
            return 0;
        }
    }
    return 0;
}

void HistoryStore::Clear() {
    DeleteFileW(GetHistoryFilePath().c_str());
}

} // namespace drop
