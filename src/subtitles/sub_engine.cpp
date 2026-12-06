#include "subtitles/sub_engine.hpp"
#include "core/inflate.hpp"
#include "core/utf.hpp"
#include "net/downloader.hpp"

#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace drop {

namespace {
struct HttpResp {
    DWORD status = 0;
    std::string body;
};

HttpResp WinHttpRequest(const std::wstring& host, INTERNET_PORT port, bool isHttps,
                        const std::wstring& method, const std::wstring& pathAndQuery,
                        const std::wstring& extraHeaders, const std::string& bodyUtf8) {
    HttpResp res{};
    HINTERNET hSession = WinHttpOpen(L"Drop/2.0 (Windows NT 10.0; Win64; x64)",
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return res;
    WinHttpSetTimeouts(hSession, 8000, 10000, 15000, 20000);

    HINTERNET hConn = WinHttpConnect(hSession, host.c_str(), port, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        return res;
    }

    DWORD flags = isHttps ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, method.c_str(), pathAndQuery.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        return res;
    }

    const wchar_t* hdrPtr = extraHeaders.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : extraHeaders.c_str();
    DWORD hdrLen = extraHeaders.empty() ? 0 : static_cast<DWORD>(extraHeaders.size());
    LPVOID bodyPtr = bodyUtf8.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(bodyUtf8.data());
    DWORD bodyLen = static_cast<DWORD>(bodyUtf8.size());

    if (WinHttpSendRequest(hReq, hdrPtr, hdrLen, bodyPtr, bodyLen, bodyLen, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD statusSize = sizeof(res.status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &res.status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
            std::string chunk(avail, '\0');
            DWORD read = 0;
            if (!WinHttpReadData(hReq, chunk.data(), avail, &read) || read == 0) break;
            chunk.resize(read);
            res.body.append(chunk);
        }
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return res;
}

std::string UrlEncodeUtf8(const std::string& s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0x0F]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::string StripMarkupTags(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    bool inAngle = false;
    bool inBrace = false;
    for (char c : in) {
        if (c == '<') { inAngle = true; continue; }
        if (c == '>' && inAngle) { inAngle = false; continue; }
        if (c == '{') { inBrace = true; continue; }
        if (c == '}' && inBrace) { inBrace = false; continue; }
        if (!inAngle && !inBrace) out.push_back(c);
    }
    return out;
}

bool ParseTimestampMs(const std::string& ts, int64_t& outMs) {
    // Accepts "HH:MM:SS,mmm", "HH:MM:SS.mmm", or "MM:SS.mmm"
    std::string clean;
    for (char c : ts) {
        if (c == ',') clean.push_back('.');
        else if (!std::isspace(static_cast<unsigned char>(c))) clean.push_back(c);
    }
    int h = 0, m = 0, s = 0, ms = 0;
    if (sscanf_s(clean.c_str(), "%d:%d:%d.%d", &h, &m, &s, &ms) == 4 ||
        sscanf_s(clean.c_str(), "%d:%d:%d", &h, &m, &s) == 3) {
        outMs = ((static_cast<int64_t>(h) * 3600 + m * 60 + s) * 1000) + ms;
        return true;
    }
    if (sscanf_s(clean.c_str(), "%d:%d.%d", &m, &s, &ms) == 3) {
        outMs = ((static_cast<int64_t>(m) * 60 + s) * 1000) + ms;
        return true;
    }
    return false;
}

bool ContainsBengaliScript(const std::wstring& w) {
    for (wchar_t c : w) {
        if (c >= 0x0980 && c <= 0x09FF) return true;
    }
    return false;
}

std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 32) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

// Extract the "text" field from Gemini or "content" from Groq OpenAI-compatible JSON response
std::string ExtractJsonTextField(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    ++pos;

    std::string out;
    for (size_t i = pos; i < json.size(); ++i) {
        char c = json[i];
        if (c == '\\' && i + 1 < json.size()) {
            char n = json[++i];
            if (n == 'n') out.push_back('\n');
            else if (n == 'r') out.push_back('\r');
            else if (n == 't') out.push_back('\t');
            else if (n == '"' || n == '\\' || n == '/') out.push_back(n);
            else if (n == 'u' && i + 4 < json.size()) {
                unsigned int cp = 0;
                if (sscanf_s(json.c_str() + i + 1, "%4x", &cp) == 1) {
                    // Handle surrogate pairs for UTF-8
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 10 < json.size() && json[i + 5] == '\\' && json[i + 6] == 'u') {
                        unsigned int cp2 = 0;
                        if (sscanf_s(json.c_str() + i + 7, "%4x", &cp2) == 1) {
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (cp2 - 0xDC00));
                            i += 6;
                        }
                    }
                    if (cp < 0x80) out.push_back(static_cast<char>(cp));
                    else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else if (cp < 0x10000) {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    i += 4;
                }
            }
        } else if (c == '"') {
            break;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool TranslateBatchViaAi(const PlayerSettings& settings, const std::vector<std::wstring>& lines, std::vector<std::wstring>& outBangla) {
    if (settings.aiApiKey.empty() || lines.empty()) return false;

    std::string prompt = "Translate each numbered movie/tutorial subtitle line into natural, clear conversational Bengali (বাংলা). "
                         "Keep the exact same line number format [0], [1], ... one per line. Output only numbered translations, no commentary.\n\n";
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string text = WideToUtf8(lines[i]);
        for (char& c : text) {
            if (c == '\n' || c == '\r') c = ' ';
        }
        prompt += "[" + std::to_string(i) + "] " + text + "\n";
    }

    HttpResp resp{};
    std::string extracted;
    if (settings.aiProvider == AiProvider::Gemini) {
        std::wstring keyW = settings.aiApiKey;
        std::wstring path = L"/v1beta/models/gemini-2.5-flash:generateContent?key=" + keyW;
        std::string payload = "{\"contents\":[{\"parts\":[{\"text\":\"" + JsonEscape(prompt) + "\"}]}]}";
        resp = WinHttpRequest(L"generativelanguage.googleapis.com", INTERNET_DEFAULT_HTTPS_PORT, true,
                              L"POST", path, L"Content-Type: application/json\r\n", payload);
        if (resp.status == 200) {
            extracted = ExtractJsonTextField(resp.body, "text");
        }
    } else {
        std::string payload = "{\"model\":\"llama-3.3-70b-versatile\",\"messages\":[{\"role\":\"user\",\"content\":\"" +
                              JsonEscape(prompt) + "\"}],\"temperature\":0.2}";
        std::wstring hdr = L"Content-Type: application/json\r\nAuthorization: Bearer " + settings.aiApiKey + L"\r\n";
        resp = WinHttpRequest(L"api.groq.com", INTERNET_DEFAULT_HTTPS_PORT, true,
                              L"POST", L"/openai/v1/chat/completions", hdr, payload);
        if (resp.status == 200) {
            extracted = ExtractJsonTextField(resp.body, "content");
        }
    }

    if (extracted.empty()) return false;

    outBangla.assign(lines.size(), L"");
    std::stringstream ss(extracted);
    std::string row;
    size_t parsedCount = 0;
    while (std::getline(ss, row)) {
        if (!row.empty() && row.back() == '\r') row.pop_back();
        if (row.size() >= 4 && row[0] == '[') {
            auto rb = row.find(']');
            if (rb != std::string::npos && rb > 1) {
                try {
                    size_t idx = std::stoul(row.substr(1, rb - 1));
                    if (idx < outBangla.size()) {
                        size_t sPos = rb + 1;
                        while (sPos < row.size() && row[sPos] == ' ') ++sPos;
                        outBangla[idx] = Utf8ToWide(row.substr(sPos));
                        if (!outBangla[idx].empty()) ++parsedCount;
                    }
                } catch (...) {}
            }
        }
    }
    return parsedCount >= (lines.size() / 2 + 1);
}

bool TranslateBatchViaFreeGtx(const std::vector<std::wstring>& lines, std::vector<std::wstring>& outBangla) {
    if (lines.empty()) return false;
    outBangla.assign(lines.size(), L"");

    // Multi-q POST against dict-chrome-ex returns an exact 1:1 JSON array ["bn0","bn1",...]
    std::string formBody;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string text = WideToUtf8(lines[i]);
        for (char& c : text) {
            if (c == '\n' || c == '\r') c = ' ';
        }
        if (text.empty()) text = " ";
        if (i > 0) formBody += "&";
        formBody += "q=" + UrlEncodeUtf8(text);
    }

    HttpResp resp = WinHttpRequest(
        L"clients5.google.com", INTERNET_DEFAULT_HTTPS_PORT, true, L"POST",
        L"/translate_a/t?client=dict-chrome-ex&sl=en&tl=bn",
        L"Content-Type: application/x-www-form-urlencoded\r\nUser-Agent: Mozilla/5.0\r\n",
        formBody
    );

    if (resp.status == 200 && !resp.body.empty()) {
        std::vector<std::string> decoded;
        size_t i = 0;
        const size_t n = resp.body.size();
        auto skipWs = [&]() { while (i < n && (resp.body[i] == ' ' || resp.body[i] == '\t' || resp.body[i] == '\r' || resp.body[i] == '\n')) ++i; };
        auto parseJsonStr = [&]() -> std::string {
            std::string s;
            if (i >= n || resp.body[i] != '"') return s;
            ++i;
            while (i < n) {
                char c = resp.body[i++];
                if (c == '\\' && i < n) {
                    char esc = resp.body[i++];
                    if (esc == 'n') s.push_back('\n');
                    else if (esc == 'r') s.push_back('\r');
                    else if (esc == 't') s.push_back('\t');
                    else if (esc == '"' || esc == '\\' || esc == '/') s.push_back(esc);
                    else if (esc == 'u' && i + 3 < n) {
                        unsigned int cp = 0;
                        if (sscanf_s(resp.body.c_str() + i, "%4x", &cp) == 1) {
                            i += 4;
                            if (cp >= 0xD800 && cp <= 0xDBFF && i + 5 < n && resp.body[i] == '\\' && resp.body[i + 1] == 'u') {
                                unsigned int cp2 = 0;
                                if (sscanf_s(resp.body.c_str() + i + 2, "%4x", &cp2) == 1) {
                                    cp = 0x10000 + (((cp - 0xD800) << 10) | (cp2 - 0xDC00));
                                    i += 6;
                                }
                            }
                            if (cp < 0x80) s.push_back(static_cast<char>(cp));
                            else if (cp < 0x800) {
                                s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                                s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                            } else if (cp < 0x10000) {
                                s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                                s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                                s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                            } else {
                                s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                                s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                                s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                                s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                            }
                        }
                    }
                } else if (c == '"') {
                    break;
                } else {
                    s.push_back(c);
                }
            }
            return s;
        };

        skipWs();
        if (i < n && resp.body[i] == '[') {
            ++i;
            while (i < n && decoded.size() < lines.size()) {
                skipWs();
                if (i >= n || resp.body[i] == ']') break;
                if (resp.body[i] == '"') {
                    decoded.push_back(parseJsonStr());
                } else if (resp.body[i] == '[') {
                    ++i;
                    skipWs();
                    if (i < n && resp.body[i] == '"') decoded.push_back(parseJsonStr());
                    while (i < n && resp.body[i] != ']') ++i;
                    if (i < n && resp.body[i] == ']') ++i;
                } else {
                    ++i;
                }
                skipWs();
                if (i < n && resp.body[i] == ',') ++i;
            }
        }
        if (!decoded.empty()) {
            for (size_t k = 0; k < decoded.size() && k < lines.size(); ++k) {
                outBangla[k] = Utf8ToWide(decoded[k]);
            }
            return true;
        }
    }

    // Fallback: MyMemory per short batch lines when Google endpoint throttles
    size_t okCount = 0;
    for (size_t k = 0; k < lines.size(); ++k) {
        std::string src = WideToUtf8(lines[k]);
        std::wstring mmPath = L"/get?q=" + Utf8ToWide(UrlEncodeUtf8(src)) + L"&langpair=en|bn";
        HttpResp mm = WinHttpRequest(L"api.mymemory.translated.net", INTERNET_DEFAULT_HTTPS_PORT, true, L"GET", mmPath, L"", "");
        if (mm.status == 200) {
            std::string tr = ExtractJsonTextField(mm.body, "translatedText");
            if (!tr.empty()) {
                outBangla[k] = Utf8ToWide(tr);
                ++okCount;
            }
        }
    }
    return okCount > 0;
}
} // namespace

SubtitleEngine::~SubtitleEngine() {
    CancelTranslation();
    if (searchThread_.joinable()) searchThread_.join();
}

void SubtitleEngine::CancelTranslation() {
    cancelTranslate_.store(true);
    if (translateThread_.joinable()) {
        translateThread_.join();
    }
    cancelTranslate_.store(false);
}

void SubtitleEngine::Clear() {
    CancelTranslation();
    std::lock_guard<std::mutex> lock(mutex_);
    cues_.clear();
    activeFilePath_.clear();
    hasBangla_ = false;
    translatedCount_ = 0;
}

bool SubtitleEngine::ParseSrtOrVtt(const std::string& raw, std::vector<SubtitleCue>& outCues) {
    outCues.clear();
    if (raw.empty()) return false;

    std::string content = raw;
    if (content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB && static_cast<unsigned char>(content[2]) == 0xBF) {
        content.erase(0, 3);
    }

    std::stringstream ss(content);
    std::string line;
    SubtitleCue current{};
    bool inCue = false;
    std::string textAccum;

    auto flushCue = [&]() {
        if (inCue && !textAccum.empty()) {
            std::string clean = StripMarkupTags(textAccum);
            while (!clean.empty() && (clean.back() == '\n' || clean.back() == '\r')) clean.pop_back();
            if (!clean.empty()) {
                std::wstring w = Utf8ToWide(clean);
                if (ContainsBengaliScript(w)) {
                    current.banglaText = w;
                    current.originalText = w;
                } else {
                    current.originalText = w;
                }
                outCues.push_back(std::move(current));
            }
        }
        current = SubtitleCue{};
        textAccum.clear();
        inCue = false;
    };

    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) {
            flushCue();
            continue;
        }
        auto arrow = line.find("-->");
        if (arrow != std::string::npos) {
            flushCue();
            int64_t tStart = 0, tEnd = 0;
            std::string sA = line.substr(0, arrow);
            std::string sB = line.substr(arrow + 3);
            // Cut VTT trailing settings after space
            auto sp = sB.find_first_not_of(' ');
            if (sp != std::string::npos) sB = sB.substr(sp);
            auto sp2 = sB.find(' ');
            if (sp2 != std::string::npos) sB = sB.substr(0, sp2);
            if (ParseTimestampMs(sA, tStart) && ParseTimestampMs(sB, tEnd)) {
                current.startMs = tStart;
                current.endMs = std::max(tStart + 500, tEnd);
                inCue = true;
            }
        } else if (inCue) {
            if (!textAccum.empty()) textAccum.push_back('\n');
            textAccum += line;
        }
    }
    flushCue();

    std::sort(outCues.begin(), outCues.end(), [](const SubtitleCue& a, const SubtitleCue& b) {
        return a.startMs < b.startMs;
    });
    return !outCues.empty();
}

bool SubtitleEngine::SaveBanglaSrt(const std::wstring& path, const std::vector<SubtitleCue>& cues) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    // Write UTF-8 BOM so VLC on Windows always renders Bengali glyphs cleanly
    const char bom[3] = { '\xEF', '\xBB', '\xBF' };
    ofs.write(bom, 3);

    auto fmtTs = [](int64_t ms) -> std::string {
        if (ms < 0) ms = 0;
        int64_t h = ms / 3600000;
        int64_t m = (ms % 3600000) / 60000;
        int64_t s = (ms % 60000) / 1000;
        int64_t r = ms % 1000;
        char buf[32];
        snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld,%03lld", h, m, s, r);
        return buf;
    };

    for (size_t i = 0; i < cues.size(); ++i) {
        const std::wstring& txt = !cues[i].banglaText.empty() ? cues[i].banglaText : cues[i].originalText;
        ofs << (i + 1) << "\r\n"
            << fmtTs(cues[i].startMs) << " --> " << fmtTs(cues[i].endMs) << "\r\n"
            << WideToUtf8(txt) << "\r\n\r\n";
    }
    return true;
}

bool SubtitleEngine::ExportSrt(const std::wstring& destPath, bool useBangla) const {
    std::vector<SubtitleCue> snap;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        snap = cues_;
    }
    if (snap.empty()) return false;
    if (!useBangla) {
        for (auto& c : snap) c.banglaText.clear();
    }
    return SaveBanglaSrt(destPath, snap);
}

std::wstring SubtitleEngine::LastTranslatedFilePath() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastTranslatedPath_;
}

std::wstring SubtitleEngine::GetSubtitleCachePath(const std::wstring& videoSourceId) {
    std::filesystem::path dir = std::filesystem::path(Downloader::GetAppDataDirectory()) / L"subs";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    uint64_t h = 14695981039346656037ULL;
    for (wchar_t c : videoSourceId) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    wchar_t name[64]{};
    swprintf_s(name, L"sub_%016llx.bn.srt", h);
    return (dir / name).wstring();
}

bool SubtitleEngine::LoadFromFile(const std::wstring& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());

    std::vector<SubtitleCue> parsed;
    if (!ParseSrtOrVtt(raw, parsed)) return false;

    size_t bnCount = 0;
    for (const auto& c : parsed) {
        if (!c.banglaText.empty()) ++bnCount;
    }

    CancelTranslation();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cues_ = std::move(parsed);
        activeFilePath_ = path;
        hasBangla_ = (bnCount > 0);
        translatedCount_ = bnCount;
    }
    return true;
}

bool SubtitleEngine::TryAutoLoadAdjacent(const std::wstring& videoPath) {
    std::filesystem::path vp(videoPath);
    if (!std::filesystem::exists(vp)) return false;
    std::filesystem::path dir = vp.parent_path();
    std::wstring stem = vp.stem().wstring();

    std::vector<std::filesystem::path> candidates = {
        dir / (stem + L".bn.srt"),
        dir / (stem + L".srt"),
        dir / (stem + L".en.srt"),
        dir / (stem + L".vtt"),
        std::filesystem::path(GetSubtitleCachePath(videoPath))
    };

    for (const auto& cand : candidates) {
        if (std::filesystem::exists(cand) && LoadFromFile(cand.wstring())) {
            // If we loaded English .srt and a cached .bn.srt also exists, overlay the Bangla lines
            if (!HasBangla()) {
                std::wstring cachePath = GetSubtitleCachePath(videoPath);
                if (std::filesystem::exists(cachePath)) {
                    std::ifstream ifs(cachePath, std::ios::binary);
                    std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                    std::vector<SubtitleCue> cached;
                    if (ParseSrtOrVtt(raw, cached)) {
                        std::lock_guard<std::mutex> lock(mutex_);
                        size_t n = std::min(cues_.size(), cached.size());
                        for (size_t i = 0; i < n; ++i) {
                            if (!cached[i].banglaText.empty()) {
                                cues_[i].banglaText = cached[i].banglaText;
                                ++translatedCount_;
                            }
                        }
                        hasBangla_ = (translatedCount_ > 0);
                    }
                }
            }
            return true;
        }
    }
    return false;
}

bool SubtitleEngine::HasCues() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !cues_.empty();
}

bool SubtitleEngine::HasBangla() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return hasBangla_;
}

size_t SubtitleEngine::CueCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cues_.size();
}

size_t SubtitleEngine::TranslatedCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return translatedCount_;
}

std::wstring SubtitleEngine::ActiveFilePath() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return activeFilePath_;
}

bool SubtitleEngine::GetCueAt(int64_t timeMs, int64_t delayMs, SubtitleCue& outCue) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cues_.empty()) return false;
    int64_t t = timeMs - delayMs;
    auto it = std::upper_bound(cues_.begin(), cues_.end(), t, [](int64_t val, const SubtitleCue& c) {
        return val < c.startMs;
    });
    if (it == cues_.begin()) return false;
    --it;
    if (t >= it->startMs && t <= it->endMs) {
        outCue = *it;
        return true;
    }
    return false;
}

void SubtitleEngine::TranslateToBanglaAsync(
    const PlayerSettings& settings,
    const std::wstring& videoSourceId,
    bool forceRetranslate,
    BatchCallback cb) {
    CancelTranslation();

    std::vector<SubtitleCue> snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot = cues_;
    }
    if (snapshot.empty()) return;

    std::wstring cachePath = GetSubtitleCachePath(videoSourceId.empty() ? activeFilePath_ : videoSourceId);

    translateThread_ = std::thread([this, settings, cachePath, forceRetranslate, snapshot = std::move(snapshot), cb = std::move(cb)]() mutable {
        const size_t total = snapshot.size();
        const size_t batchSize = (settings.preferAiTranslate && !settings.aiApiKey.empty()) ? 24 : 32;
        size_t done = 0;

        for (size_t offset = 0; offset < total; offset += batchSize) {
            if (cancelTranslate_.load()) return;

            size_t end = std::min(total, offset + batchSize);
            bool needWork = forceRetranslate;
            std::vector<std::wstring> inputs;
            inputs.reserve(end - offset);
            for (size_t i = offset; i < end; ++i) {
                inputs.push_back(snapshot[i].originalText);
                if (snapshot[i].banglaText.empty()) needWork = true;
            }

            if (needWork) {
                std::vector<std::wstring> outputs;
                bool ok = false;
                if (settings.preferAiTranslate && !settings.aiApiKey.empty()) {
                    ok = TranslateBatchViaAi(settings, inputs, outputs);
                }
                if (!ok) {
                    ok = TranslateBatchViaFreeGtx(inputs, outputs);
                    Sleep(60);
                }
                if (ok) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    for (size_t k = 0; k < outputs.size() && (offset + k) < cues_.size(); ++k) {
                        if (!outputs[k].empty()) {
                            cues_[offset + k].banglaText = outputs[k];
                        }
                    }
                    hasBangla_ = true;
                }
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                done = 0;
                for (const auto& c : cues_) {
                    if (!c.banglaText.empty()) ++done;
                }
                translatedCount_ = done;
            }

            if (cb) {
                std::wstring msg = L"Translating Subtitles (" + std::to_wstring(done) + L"/" + std::to_wstring(total) + L")";
                cb(done, total, end == total, msg);
            }
        }

        // Persist translated cache so re-opening the video loads বাংলা instantly
        std::vector<SubtitleCue> finalCues;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            finalCues = cues_;
            lastTranslatedPath_ = cachePath;
        }
        SaveBanglaSrt(cachePath, finalCues);
        if (cb) {
            cb(done, total, true, L"বাংলা .srt ready");
        }
    });
}

namespace {
std::string CleanSearchQuery(const std::wstring& rawTitle) {
    std::string utf8 = WideToUtf8(rawTitle);
    for (char& c : utf8) {
        if (c == '.' || c == '_' || c == '+') c = ' ';
    }
    auto stopPos = utf8.find('[');
    if (stopPos != std::string::npos) utf8.resize(stopPos);

    static const char* kStopWords[] = {
        "1080p", "720p", "2160p", "480p", "4k", "dual", "hindi", "bluray",
        "brrip", "webrip", "web-dl", "webdl", "x264", "x265", "hevc", "hi10p",
        "ddp", "aac", "ac3", "10bit", "repack", "proper", "extended"
    };

    std::stringstream ss(utf8);
    std::string tok;
    std::vector<std::string> words;
    while (ss >> tok) {
        std::string low;
        for (char c : tok) {
            if (c != '(' && c != ')') low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
        bool isStop = false;
        for (const char* sw : kStopWords) {
            if (low == sw) { isStop = true; break; }
        }
        if (isStop) break;
        if (tok.size() == 6 && tok.front() == '(' && tok.back() == ')' &&
            std::isdigit(static_cast<unsigned char>(tok[1]))) {
            words.push_back(low);
            break;
        }
        words.push_back(tok);
        if (words.size() >= 8) break;
    }

    std::string out;
    for (size_t i = 0; i < words.size(); ++i) {
        if (i > 0) out += ' ';
        out += words[i];
    }
    return out.empty() ? WideToUtf8(rawTitle) : out;
}
} // namespace

std::wstring SubtitleEngine::CleanTitleForQuery(const std::wstring& rawTitle) {
    return Utf8ToWide(CleanSearchQuery(rawTitle));
}

void SubtitleEngine::SearchOnlineAsync(const std::wstring& query, OnlineCallback cb) {
    if (searchThread_.joinable()) searchThread_.join();
    searchThread_ = std::thread([query, cb = std::move(cb)]() {
        std::vector<OnlineSubResult> results;
        std::wstring err;

        auto runQuery = [&](const std::string& qText, const wchar_t* langId) {
            std::string q = UrlEncodeUtf8(qText);
            std::wstring path = L"/search/query-" + Utf8ToWide(q) + L"/sublanguageid-" + langId;
            HttpResp resp = WinHttpRequest(L"rest.opensubtitles.org", INTERNET_DEFAULT_HTTPS_PORT, true,
                                           L"GET", path, L"User-Agent: TemporaryUserAgent\r\n", "");
            if (resp.status != 200 || resp.body.empty()) return;

            size_t objPos = 0;
            while (results.size() < 12) {
                auto objStart = resp.body.find("{\"MatchedBy\":", objPos);
                if (objStart == std::string::npos) break;
                auto nextObj = resp.body.find("{\"MatchedBy\":", objStart + 10);
                std::string obj = resp.body.substr(objStart, nextObj == std::string::npos ? (resp.body.size() - objStart) : (nextObj - objStart));

                auto readKey = [&](const char* key) -> std::wstring {
                    std::string needle = std::string("\"") + key + "\":\"";
                    auto p = obj.find(needle);
                    if (p == std::string::npos) return {};
                    size_t vStart = p + needle.size();
                    size_t vEnd = obj.find('"', vStart);
                    if (vEnd == std::string::npos) return {};
                    std::string val = obj.substr(vStart, vEnd - vStart);
                    std::string clean;
                    clean.reserve(val.size());
                    for (size_t i = 0; i < val.size(); ++i) {
                        if (val[i] == '\\' && i + 1 < val.size() && val[i + 1] == '/') {
                            clean.push_back('/');
                            ++i;
                        } else {
                            clean.push_back(val[i]);
                        }
                    }
                    return Utf8ToWide(clean);
                };

                std::wstring fmt = ToLowerAscii(readKey("SubFormat"));
                if (fmt == L"srt" || fmt == L"vtt") {
                    OnlineSubResult item{};
                    item.title = readKey("SubFileName");
                    item.downloadUrl = readKey("SubDownloadLink");
                    item.language = readKey("LanguageName");
                    if (item.language.empty()) item.language = L"English";
                    if (!item.title.empty() && !item.downloadUrl.empty()) {
                        results.push_back(std::move(item));
                    }
                }
                if (nextObj == std::string::npos) break;
                objPos = nextObj;
            }
        };

        std::string cleaned = CleanSearchQuery(query);
        runQuery(cleaned, L"ben");
        runQuery(cleaned, L"eng");
        if (results.empty()) {
            // Retry with shorter 4-word title if full cleaned title missed
            std::stringstream ss(cleaned);
            std::string w, shorter;
            int cnt = 0;
            while (ss >> w && cnt < 4) {
                if (cnt > 0) shorter += ' ';
                shorter += w;
                ++cnt;
            }
            if (!shorter.empty() && shorter != cleaned) {
                runQuery(shorter, L"ben");
                runQuery(shorter, L"eng");
            }
        }

        if (results.empty()) {
            err = L"No online .srt found (check title or drop local .srt)";
        }
        if (cb) cb(results, err);
    });
}

bool SubtitleEngine::DownloadAndLoadOnlineSub(const std::wstring& url, const std::wstring& saveHint) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) return false;

    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);

    HttpResp resp = WinHttpRequest(host, uc.nPort, uc.nScheme == INTERNET_SCHEME_HTTPS,
                                   L"GET", path, L"User-Agent: TemporaryUserAgent\r\n", "");
    if (resp.status != 200 || resp.body.empty()) return false;

    std::string srtBody;
    if (!GunzipToString(resp.body, srtBody) || srtBody.empty()) {
        return false;
    }

    std::filesystem::path outPath = std::filesystem::path(Downloader::GetAppDataDirectory()) / L"subs" /
                                    (Downloader::SanitizeFileName(saveHint) + L".srt");
    std::error_code ec;
    std::filesystem::create_directories(outPath.parent_path(), ec);
    {
        std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
        ofs.write(srtBody.data(), static_cast<std::streamsize>(srtBody.size()));
    }
    return LoadFromFile(outPath.wstring());
}

} // namespace drop
