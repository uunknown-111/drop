#pragma once

#include "core/types.hpp"
#include <vector>

namespace drop {

class HistoryStore {
public:
    static std::vector<HistoryEntry> Load();
    static void Upsert(const HistoryEntry& entry);
    static int64_t GetResumePositionMs(const std::wstring& source);
    static void Clear();
};

} // namespace drop
