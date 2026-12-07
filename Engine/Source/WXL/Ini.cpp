// WXLSetup.ini. See Ini.h.
//
// The file is read ONCE at start-up into an in-memory snapshot (Load). Every Get* call, from every thread and every
// module, answers from that snapshot; nothing else opens the file. The snapshot is replaced only by the central poll
// (Generation(), at most once per [Ini] PollMs, one thread at a time), by Reload() and by Save().
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)

#include "Engine/Source/WXL/Ini.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace wxl::ini
{
    namespace
    {
        constexpr uint64_t kUnset = ~0ull;
        constexpr int      kDefaultPollMs = 500;    // [Ini] PollMs when the key is missing (the old fixed "twice a second")
        constexpr uint64_t kPathRecheckMs = 2000;   // how often the WXL\ copy is looked for again (only while polling)

        // ---- a parsed copy of the file -----------------------------------------------------------------------------
        struct Section_
        {
            std::string name;
            std::vector<std::pair<std::string, std::string>> keys;
        };
        using Parsed = std::vector<Section_>;

        // What the file said when it was last read. Immutable once published: readers keep a shared_ptr to the one they
        // started with, so a reload never changes a value under a caller's feet.
        struct Snapshot
        {
            Parsed                                        sections;
            std::unordered_map<std::string, std::string> index;   // lower(section) + '\n' + lower(key) -> value, last one wins
            uint64_t                                      stamp = 0;   // the file's last-write time when it was read (0: no file)
        };

        std::mutex                g_lock;               // guards the overrides and the path cache
        std::vector<Entry>        g_overrides;
        std::string               g_path;
        uint64_t                  g_pathTick = 0;

        std::mutex                      g_snapLock;     // guards g_snap (a pointer copy, never held while reading the file)
        std::shared_ptr<const Snapshot> g_snap;
        std::mutex                      g_loadLock;     // one reader of the file at a time
        std::atomic<bool>               g_loaded{false};

        std::atomic<uint32_t>     g_generation{1};
        std::atomic<uint64_t>     g_lastCheck{0};
        std::atomic<int>          g_pollMs{kDefaultPollMs};

        uint64_t NowMs()
        {
#ifdef _WIN32
            return static_cast<uint64_t>(GetTickCount64());
#else
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
        }

        bool EqualNoCase(const std::string& a, const char* b)
        {
            const size_t n = std::strlen(b);
            if (a.size() != n) return false;
            for (size_t i = 0; i < n; ++i)
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
            return true;
        }

        std::string Trim(const std::string& s)
        {
            size_t b = 0, e = s.size();
            while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
            while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
            return s.substr(b, e - b);
        }

        std::string IndexKey(const std::string& section, const std::string& key)
        {
            std::string k;
            k.reserve(section.size() + key.size() + 1);
            for (char c : section) k.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            k.push_back('\n');
            for (char c : key) k.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            return k;
        }

        // ---- where the file is ----------------------------------------------------------------------------------
        std::string ComputePath()
        {
            const char* env = std::getenv("WXL_INI");
            if (env && *env) return env;
#ifdef _WIN32
            char exePath[MAX_PATH] = {};
            const DWORD n = GetModuleFileNameA(nullptr, exePath, static_cast<DWORD>(sizeof(exePath)));
            if (n == 0 || n >= sizeof(exePath)) return {};
            char* slash = std::strrchr(exePath, '\\');
            if (!slash) return "WXLSetup.ini";
            const std::string dir(exePath, static_cast<size_t>(slash - exePath) + 1);   // keeps the trailing '\'
            const std::string inWxl = dir + "WXL\\WXLSetup.ini";
            // the ini lives in <root>\WXL; a copy left beside the executable (the old place) is still read
            if (GetFileAttributesA(inWxl.c_str()) != INVALID_FILE_ATTRIBUTES) return inWxl;
            return dir + "WXLSetup.ini";
#else
            return "WXLSetup.ini";
#endif
        }

        // The path in use. Computed once (at Load); only the poll looks for it again (RecheckPath).
        std::string CurrentPath()
        {
            std::lock_guard<std::mutex> g(g_lock);
            if (g_path.empty())
            {
                g_path = ComputePath();
                g_pathTick = NowMs();
            }
            return g_path;
        }

        // Called by the poll: has the WXL\ copy appeared (or WXL_INI changed) since the path was worked out?
        bool RecheckPath(uint64_t now)
        {
            std::lock_guard<std::mutex> g(g_lock);
            if (!g_path.empty() && now - g_pathTick < kPathRecheckMs) return false;
            const std::string fresh = ComputePath();
            g_pathTick = now;
            if (fresh == g_path) return false;
            g_path = fresh;
            return true;
        }

        uint64_t FileStamp(const std::string& path)
        {
            if (path.empty()) return 0;
#ifdef _WIN32
            WIN32_FILE_ATTRIBUTE_DATA data = {};
            if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data)) return 0;
            return (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
#else
            struct stat st;
            if (::stat(path.c_str(), &st) != 0) return 0;
            return static_cast<uint64_t>(st.st_mtim.tv_sec) * 1000000000ull + static_cast<uint64_t>(st.st_mtim.tv_nsec);
#endif
        }

        Parsed ParseText(const std::string& text)
        {
            Parsed out;
            std::istringstream in(text);
            std::string line;
            bool first = true;
            while (std::getline(in, line))
            {
                if (first)
                {
                    first = false;
                    if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF && static_cast<unsigned char>(line[1]) == 0xBB &&
                        static_cast<unsigned char>(line[2]) == 0xBF)
                        line.erase(0, 3);
                }
                const std::string t = Trim(line);
                if (t.empty() || t[0] == ';') continue;
                if (t[0] == '[')
                {
                    const size_t close = t.find(']');
                    if (close == std::string::npos) continue;
                    out.push_back({Trim(t.substr(1, close - 1)), {}});
                    continue;
                }
                const size_t eq = t.find('=');
                if (eq == std::string::npos || out.empty()) continue;
                std::string value = Trim(t.substr(eq + 1));
                // GetPrivateProfileString drops one pair of matching quotes around a value
                if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') && value.back() == value.front())
                    value = value.substr(1, value.size() - 2);
                out.back().keys.push_back({Trim(t.substr(0, eq)), value});
            }
            return out;
        }

        // ok (when given) tells a file that could not be opened (an editor holding it) from an empty one.
        std::string ReadFileText(const std::string& path, bool* ok = nullptr)
        {
            std::ifstream f(path, std::ios::binary);
            if (!f)
            {
                if (ok) *ok = false;
                return {};
            }
            std::ostringstream s;
            s << f.rdbuf();
            if (ok) *ok = true;
            return s.str();
        }

        std::shared_ptr<Snapshot> MakeSnapshot(Parsed sections, uint64_t stamp)
        {
            auto snap = std::make_shared<Snapshot>();
            snap->stamp = stamp;
            for (const Section_& s : sections)
                for (const auto& kv : s.keys)
                    snap->index[IndexKey(s.name, kv.first)] = kv.second;   // the last one wins, as GetPrivateProfileString does
            snap->sections = std::move(sections);
            return snap;
        }

        // Reads the file into a snapshot. False when it is missing, cannot be opened, or changed while it was read (a
        // half-written save): the caller keeps what it has and the next poll tries again.
        bool ReadSnapshot(const std::string& path, std::shared_ptr<Snapshot>& out)
        {
            const uint64_t before = FileStamp(path);
            if (before == 0) return false;
            bool ok = false;
            const std::string text = ReadFileText(path, &ok);
            if (!ok || FileStamp(path) != before) return false;
            out = MakeSnapshot(ParseText(text), before);
            return true;
        }

        std::shared_ptr<const Snapshot> Take()
        {
            std::lock_guard<std::mutex> g(g_snapLock);
            return g_snap;
        }

        bool OverrideLookup(const char* section, const char* key, std::string& out)
        {
            std::lock_guard<std::mutex> g(g_lock);
            for (const Entry& e : g_overrides)
                if (EqualNoCase(e.section, section) && EqualNoCase(e.key, key)) { out = e.value; return true; }
            return false;
        }

        bool SnapshotLookup(const char* section, const char* key, std::string& out)
        {
            const std::shared_ptr<const Snapshot> snap = Take();
            if (!snap) return false;
            const auto it = snap->index.find(IndexKey(section, key));
            if (it == snap->index.end()) return false;
            out = it->second;
            return true;
        }

        // GetPrivateProfileInt's reading of a value: leading digits; anything else, and a negative number, is 0.
        int ParseInt(const std::string& s)
        {
            const std::string t = Trim(s);
            if (t.empty()) return 0;
            char* end = nullptr;
            const long v = std::strtol(t.c_str(), &end, 10);
            if (end == t.c_str() || v < 0) return 0;
            return v > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<int>(v);
        }

        // [Ini] PollMs, from the overrides and the snapshot. Called whenever either changes.
        void RefreshPoll()
        {
            std::string v;
            int ms = kDefaultPollMs;
            if ((OverrideLookup("Ini", "PollMs", v) || SnapshotLookup("Ini", "PollMs", v)) && !Trim(v).empty()) ms = ParseInt(v);
            g_pollMs.store(ms, std::memory_order_relaxed);
        }

        void Commit(std::shared_ptr<const Snapshot> snap)
        {
            {
                std::lock_guard<std::mutex> g(g_snapLock);
                g_snap = std::move(snap);
            }
            RefreshPoll();
        }

        // The one start-up read. Every public entry point comes through here first, so the file has been read before
        // the first value is asked for, whichever module asks first.
        void EnsureLoaded()
        {
            if (g_loaded.load(std::memory_order_acquire)) return;
            std::lock_guard<std::mutex> g(g_loadLock);
            if (g_loaded.load(std::memory_order_relaxed)) return;
            std::shared_ptr<Snapshot> snap;
            if (!ReadSnapshot(CurrentPath(), snap)) snap = MakeSnapshot({}, 0);   // no file: every key gives its default
            Commit(std::move(snap));
            g_lastCheck.store(NowMs(), std::memory_order_relaxed);
            g_loaded.store(true, std::memory_order_release);
        }

        // Reads the file again if it (or its place) changed, or always when force. g_loadLock must be held.
        // True when a new snapshot was published.
        bool RefreshLocked(bool force)
        {
            const uint64_t now = NowMs();
            const bool moved = RecheckPath(now);
            const std::string path = CurrentPath();
            const std::shared_ptr<const Snapshot> cur = Take();
            const uint64_t stamp = FileStamp(path);
            if (!force && !moved && cur && stamp == cur->stamp) return false;
            std::shared_ptr<Snapshot> snap;
            if (!ReadSnapshot(path, snap)) return false;   // missing or mid-write: keep the last read
            Commit(std::move(snap));
            g_generation.fetch_add(1);
            return true;
        }

        // The result of Save() when the file cannot be read straight back: the snapshot with what was just written.
        std::shared_ptr<Snapshot> WithEntries(const std::shared_ptr<const Snapshot>& base, const std::vector<Entry>& entries)
        {
            Parsed sections = base ? base->sections : Parsed{};
            for (const Entry& e : entries)
            {
                Section_* target = nullptr;
                for (Section_& s : sections)
                    if (EqualNoCase(s.name, e.section.c_str())) target = &s;
                if (!target)
                {
                    sections.push_back({e.section, {}});
                    target = &sections.back();
                }
                bool found = false;
                for (auto& kv : target->keys)
                    if (EqualNoCase(kv.first, e.key.c_str())) { kv.second = e.value; found = true; }
                if (!found) target->keys.push_back({e.key, e.value});
            }
            // the old stamp stays, so the next poll still reads the real file
            return MakeSnapshot(std::move(sections), base ? base->stamp : 0);
        }

        // The value as text: the session override first, then the snapshot.
        bool Lookup(const char* section, const char* key, std::string& out)
        {
            if (!section || !key) return false;
            EnsureLoaded();
            return OverrideLookup(section, key, out) || SnapshotLookup(section, key, out);
        }
    }

    void Load()
    {
        EnsureLoaded();
    }

    bool Reload()
    {
        EnsureLoaded();
        std::lock_guard<std::mutex> g(g_loadLock);
        return RefreshLocked(true);
    }

    int PollMs()
    {
        EnsureLoaded();
        return g_pollMs.load(std::memory_order_relaxed);
    }

    const char* Path()
    {
        EnsureLoaded();
        static thread_local std::string tl;
        tl = CurrentPath();
        return tl.c_str();
    }

    int GetInt(const char* section, const char* key, int defaultValue)
    {
        std::string v;
        return Lookup(section, key, v) ? ParseInt(v) : defaultValue;
    }

    bool GetBool(const char* section, const char* key, bool defaultValue)
    {
        return GetInt(section, key, defaultValue ? 1 : 0) != 0;
    }

    float GetFloat(const char* section, const char* key, float defaultValue)
    {
        std::string v;
        if (!Lookup(section, key, v)) return defaultValue;
        v = Trim(v);
        std::replace(v.begin(), v.end(), ',', '.');
        if (v.empty()) return defaultValue;
        char* end = nullptr;
        const double d = std::strtod(v.c_str(), &end);
        return end == v.c_str() ? defaultValue : static_cast<float>(d);
    }

    bool GetString(const char* section, const char* key, char* out, size_t cap)
    {
        if (!out || cap == 0) return false;
        out[0] = '\0';
        std::string v;
        if (!Lookup(section, key, v)) return false;
        std::strncpy(out, v.c_str(), cap - 1);
        out[cap - 1] = '\0';
        return true;
    }

    std::string GetText(const char* section, const char* key, const char* defaultValue)
    {
        std::string v;
        return Lookup(section, key, v) ? v : std::string(defaultValue ? defaultValue : "");
    }

    uint32_t Generation()
    {
        EnsureLoaded();
        // The central poll. PollMs == 0: never, the snapshot from start-up (or the last Reload / Save) stands. Otherwise
        // the first caller to find the interval over (any thread) does the work; the others just return the number.
        const int poll = g_pollMs.load(std::memory_order_relaxed);
        if (poll > 0)
        {
            const uint64_t now = NowMs();
            uint64_t last = g_lastCheck.load(std::memory_order_relaxed);
            if (now - last >= static_cast<uint64_t>(poll) && g_lastCheck.compare_exchange_strong(last, now))
            {
                std::unique_lock<std::mutex> g(g_loadLock, std::try_to_lock);
                if (g.owns_lock()) RefreshLocked(false);
            }
        }
        return g_generation.load();
    }

    uint64_t Stamp()
    {
        const uint32_t gen = Generation();
        const std::shared_ptr<const Snapshot> snap = Take();
        return (snap ? snap->stamp : 0) + gen;
    }

    bool Set(const char* section, const char* key, const char* value)
    {
        if (!section || !*section || !key || !*key) return false;
        EnsureLoaded();
        {
            std::lock_guard<std::mutex> g(g_lock);
            bool found = false;
            for (Entry& e : g_overrides)
                if (EqualNoCase(e.section, section) && EqualNoCase(e.key, key))
                {
                    e.value = value ? value : "";
                    found = true;
                    break;
                }
            if (!found) g_overrides.push_back({section, key, value ? value : ""});
            g_generation.fetch_add(1);
        }
        RefreshPoll();
        return true;
    }

    bool Unset(const char* section, const char* key)
    {
        if (!section || !key) return false;
        EnsureLoaded();
        {
            std::lock_guard<std::mutex> g(g_lock);
            bool removed = false;
            for (auto it = g_overrides.begin(); it != g_overrides.end(); ++it)
                if (EqualNoCase(it->section, section) && EqualNoCase(it->key, key))
                {
                    g_overrides.erase(it);
                    g_generation.fetch_add(1);
                    removed = true;
                    break;
                }
            if (!removed) return false;
        }
        RefreshPoll();
        return true;
    }

    void ClearOverrides()
    {
        EnsureLoaded();
        {
            std::lock_guard<std::mutex> g(g_lock);
            if (g_overrides.empty()) return;
            g_overrides.clear();
            g_generation.fetch_add(1);
        }
        RefreshPoll();
    }

    std::vector<Entry> Overrides()
    {
        std::lock_guard<std::mutex> g(g_lock);
        return g_overrides;
    }

    namespace
    {
        // Rewrites `path` with one key set. Keeps every other line (comments included) exactly as it was; the key goes
        // on its own line in its section, or in a new section at the end. Used where there is no Win32 profile API.
        bool RewriteKey(const std::string& path, const Entry& e)
        {
            std::string text = ReadFileText(path);
            std::vector<std::string> lines;
            {
                std::istringstream in(text);
                std::string line;
                while (std::getline(in, line)) lines.push_back(line);
            }
            const bool crlf = text.find("\r\n") != std::string::npos;
            size_t sectionLine = std::string::npos, insertAt = std::string::npos;
            bool inSection = false, replaced = false;
            for (size_t i = 0; i < lines.size() && !replaced; ++i)
            {
                const std::string t = Trim(lines[i]);
                if (!t.empty() && t[0] == '[')
                {
                    if (inSection) { insertAt = i; inSection = false; }
                    const size_t close = t.find(']');
                    if (close != std::string::npos && EqualNoCase(Trim(t.substr(1, close - 1)), e.section.c_str()))
                    {
                        inSection = true;
                        sectionLine = i;
                    }
                    continue;
                }
                if (!inSection || t.empty() || t[0] == ';') continue;
                const size_t eq = t.find('=');
                if (eq != std::string::npos && EqualNoCase(Trim(t.substr(0, eq)), e.key.c_str()))
                {
                    lines[i] = e.key + "=" + e.value;
                    replaced = true;
                }
            }
            if (!replaced)
            {
                const std::string kv = e.key + "=" + e.value;
                if (sectionLine == std::string::npos)
                {
                    if (!lines.empty() && !Trim(lines.back()).empty()) lines.push_back("");
                    lines.push_back("[" + e.section + "]");
                    lines.push_back(kv);
                }
                else
                {
                    if (insertAt == std::string::npos) insertAt = lines.size();
                    while (insertAt > sectionLine + 1 && Trim(lines[insertAt - 1]).empty()) --insertAt;   // above trailing blanks
                    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insertAt), kv);
                }
            }
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (!out) return false;
            for (const std::string& l : lines) out << l << (crlf ? "\r\n" : "\n");
            return static_cast<bool>(out);
        }
    }

    bool Save()
    {
        EnsureLoaded();
        const std::vector<Entry> pending = Overrides();
        if (pending.empty()) return true;
        const std::string path = CurrentPath();
        if (path.empty()) return false;
        for (const Entry& e : pending)
        {
#ifdef _WIN32
            if (!WritePrivateProfileStringA(e.section.c_str(), e.key.c_str(), e.value.c_str(), path.c_str())) return false;
#else
            if (!RewriteKey(path, e)) return false;
#endif
        }
        {
            // What was written becomes the snapshot before the overrides go, so no read sees the old value in between
            // (and with PollMs=0 the saved file is what the snapshot holds from now on).
            std::lock_guard<std::mutex> load(g_loadLock);
            if (!RefreshLocked(true)) Commit(WithEntries(Take(), pending));
        }
        {
            std::lock_guard<std::mutex> g(g_lock);
            // drop what was written, unless it was changed again meanwhile
            for (const Entry& e : pending)
                for (auto it = g_overrides.begin(); it != g_overrides.end(); ++it)
                    if (EqualNoCase(it->section, e.section.c_str()) && EqualNoCase(it->key, e.key.c_str()) && it->value == e.value)
                    {
                        g_overrides.erase(it);
                        break;
                    }
            g_generation.fetch_add(1);
        }
        RefreshPoll();
        return true;
    }

    std::vector<std::string> Sections()
    {
        std::vector<std::string> out;
        EnsureLoaded();
        const std::shared_ptr<const Snapshot> snap = Take();
        for (const Section_& s : snap->sections)
            if (std::find_if(out.begin(), out.end(), [&](const std::string& n) { return EqualNoCase(n, s.name.c_str()); }) == out.end())
                out.push_back(s.name);
        for (const Entry& e : Overrides())
            if (std::find_if(out.begin(), out.end(), [&](const std::string& n) { return EqualNoCase(n, e.section.c_str()); }) == out.end())
                out.push_back(e.section);
        return out;
    }

    std::vector<std::pair<std::string, std::string>> Section(const char* section)
    {
        std::vector<std::pair<std::string, std::string>> out;
        if (!section) return out;
        EnsureLoaded();
        const std::shared_ptr<const Snapshot> snap = Take();
        for (const Section_& s : snap->sections)
        {
            if (!EqualNoCase(s.name, section)) continue;
            for (const auto& kv : s.keys)
            {
                auto it = std::find_if(out.begin(), out.end(), [&](const auto& p) { return EqualNoCase(p.first, kv.first.c_str()); });
                if (it == out.end()) out.push_back(kv);
                else it->second = kv.second;   // the last one wins, as GetPrivateProfileString does
            }
        }
        for (const Entry& e : Overrides())
        {
            if (!EqualNoCase(e.section, section)) continue;
            auto it = std::find_if(out.begin(), out.end(), [&](const auto& p) { return EqualNoCase(p.first, e.key.c_str()); });
            if (it == out.end()) out.push_back({e.key, e.value});
            else it->second = e.value;
        }
        return out;
    }
}
