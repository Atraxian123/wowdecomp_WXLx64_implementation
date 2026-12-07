// WXL: opt-in sampling profiler of the main thread. See Profiler.h.

#include "Engine/Source/WXL/Profiler.h"

#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"

#if defined(_WIN64) && defined(_MSC_VER)

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace wxl::profiler
{
    namespace
    {
        constexpr uint32_t kTableSize = 1u << 14; // distinct functions seen in one report window
        constexpr uint32_t kMaxDepth = 48;

        struct Entry
        {
            uint64_t function; // start address of the function, 0 = free slot
            uint32_t self;     // samples whose innermost frame was this function
            uint32_t incl;     // samples with this function anywhere on the stack
        };

        struct Settings
        {
            uint32_t intervalMs = 2;
            uint32_t reportSeconds = 10;
            uint32_t topCount = 25;
            uint32_t depth = 32;
        };

        Entry g_table[kTableSize];
        uint32_t g_entries = 0;
        uint32_t g_samples = 0;
        uint32_t g_noStack = 0;
        uint32_t g_overflow = 0;
        HANDLE g_target = nullptr;
        Settings g_cfg;

        Entry* Slot(uint64_t function)
        {
            uint32_t i = (static_cast<uint32_t>(function ^ (function >> 17)) * 2654435761u) >> (32 - 14);

            for (uint32_t probe = 0; probe < kTableSize; probe++, i = (i + 1) & (kTableSize - 1)) {
                Entry& e = g_table[i];

                if (e.function == function) {
                    return &e;
                }

                if (!e.function) {
                    if (g_entries >= kTableSize / 4 * 3) {
                        return nullptr;
                    }

                    e.function = function;
                    g_entries++;
                    return &e;
                }
            }

            return nullptr;
        }

        void Record(const uint64_t* frames, uint32_t count)
        {
            g_samples++;

            if (!count) {
                g_noStack++;
                return;
            }

            for (uint32_t k = 0; k < count; k++) {
                bool seen = false;

                for (uint32_t j = 0; j < k && !seen; j++) {
                    seen = frames[j] == frames[k]; // recursion: count a function once per sample
                }

                if (seen) {
                    continue;
                }

                Entry* e = Slot(frames[k]);

                if (!e) {
                    g_overflow++;
                    continue;
                }

                e->incl++;

                if (k == 0) {
                    e->self++;
                }
            }
        }

        void ResetWindow()
        {
            std::memset(g_table, 0, sizeof(g_table));
            g_entries = 0;
            g_samples = 0;
            g_noStack = 0;
            g_overflow = 0;
        }

        // Walks the stack of a suspended thread: the function start of every frame, innermost first. Plain pointer reads, no allocation
        // and no logging (the suspended thread may hold the heap or log lock).
        uint32_t Walk(CONTEXT ctx, uint64_t* frames)
        {
            UNWIND_HISTORY_TABLE history;
            std::memset(&history, 0, sizeof(history));
            uint32_t n = 0;

            while (n < g_cfg.depth && n < kMaxDepth) {
                const DWORD64 pc = ctx.Rip;

                if (!pc || !ctx.Rsp) {
                    break;
                }

                DWORD64 base = 0;
                PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(n ? pc - 1 : pc, &base, &history);

                if (!entry) {
                    // no unwind data: a leaf function, its return address is on top of the stack
                    frames[n++] = pc;
                    ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
                    ctx.Rsp += 8;
                    continue;
                }

                frames[n++] = base + entry->BeginAddress;
                PVOID handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, pc, entry, &ctx, &handlerData, &establisher, nullptr);
            }

            return n;
        }

        uint32_t SampleOnce(uint64_t* frames)
        {
            if (SuspendThread(g_target) == static_cast<DWORD>(-1)) {
                return 0;
            }

            uint32_t n = 0;
            CONTEXT ctx;
            std::memset(&ctx, 0, sizeof(ctx));
            ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;

            if (GetThreadContext(g_target, &ctx)) {
                __try {
                    n = Walk(ctx, frames);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    n = 0;
                }
            }

            ResumeThread(g_target);
            return n;
        }

        struct Row
        {
            uint64_t function;
            uint64_t rva;
            uint32_t self;
            uint32_t incl;
            char module[40];
        };

        void Resolve(Row& row)
        {
            HMODULE module = nullptr;

            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(row.function), &module) && module) {
                char path[MAX_PATH] = {};
                GetModuleFileNameA(module, path, MAX_PATH);
                const char* slash = std::strrchr(path, '\\');
                std::snprintf(row.module, sizeof(row.module), "%s", slash ? slash + 1 : path);
                row.rva = row.function - reinterpret_cast<uint64_t>(module);
            } else {
                std::snprintf(row.module, sizeof(row.module), "(no module)");
                row.rva = row.function;
            }
        }

        void Report()
        {
            std::vector<Row> rows;
            rows.reserve(g_entries);

            for (uint32_t i = 0; i < kTableSize; i++) {
                if (g_table[i].function) {
                    Row row = {};
                    row.function = g_table[i].function;
                    row.self = g_table[i].self;
                    row.incl = g_table[i].incl;
                    Resolve(row);
                    rows.push_back(row);
                }
            }

            const double total = g_samples ? static_cast<double>(g_samples) : 1.0;
            wxl::LogCat("PROFILER", "---- %u samples in %u s (every %u ms), %u without a stack, %u functions, %u dropped (table full) ----",
                        g_samples, g_cfg.reportSeconds, g_cfg.intervalMs, g_noStack, g_entries, g_overflow);

            // own time by module: client, d3d9 / driver, ntdll waits...
            struct ModuleTotal
            {
                char name[40];
                uint32_t self;
            };

            std::vector<ModuleTotal> modules;

            for (const Row& row : rows) {
                if (!row.self) {
                    continue;
                }

                bool found = false;

                for (ModuleTotal& m : modules) {
                    if (std::strcmp(m.name, row.module) == 0) {
                        m.self += row.self;
                        found = true;
                        break;
                    }
                }

                if (!found) {
                    ModuleTotal m = {};
                    std::snprintf(m.name, sizeof(m.name), "%s", row.module);
                    m.self = row.self;
                    modules.push_back(m);
                }
            }

            std::sort(modules.begin(), modules.end(), [](const ModuleTotal& a, const ModuleTotal& b) { return a.self > b.self; });

            for (size_t i = 0; i < modules.size() && i < 8; i++) {
                wxl::LogCat("PROFILER", "module  self %5.1f%%  %s", 100.0 * modules[i].self / total, modules[i].name);
            }

            std::vector<uint32_t> order(rows.size());

            for (uint32_t i = 0; i < order.size(); i++) {
                order[i] = i;
            }

            const size_t top = std::min<size_t>(g_cfg.topCount, rows.size());

            std::partial_sort(order.begin(), order.begin() + top, order.end(), [&](uint32_t a, uint32_t b) { return rows[a].self > rows[b].self; });

            for (size_t i = 0; i < top; i++) {
                const Row& r = rows[order[i]];
                wxl::LogCat("PROFILER", "self %2u  %5.1f%%  incl %5.1f%%  %s+0x%llX", static_cast<unsigned>(i + 1), 100.0 * r.self / total, 100.0 * r.incl / total, r.module, static_cast<unsigned long long>(r.rva));
            }

            std::partial_sort(order.begin(), order.begin() + top, order.end(), [&](uint32_t a, uint32_t b) { return rows[a].incl > rows[b].incl; });

            for (size_t i = 0; i < top; i++) {
                const Row& r = rows[order[i]];
                wxl::LogCat("PROFILER", "incl %2u  %5.1f%%  self %5.1f%%  %s+0x%llX", static_cast<unsigned>(i + 1), 100.0 * r.incl / total, 100.0 * r.self / total, r.module, static_cast<unsigned long long>(r.rva));
            }
        }

        DWORD WINAPI SamplerMain(LPVOID)
        {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); // keeps the sampling regular; each sample only holds the main thread for microseconds
            HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            uint64_t frames[kMaxDepth];
            ULONGLONG nextReport = GetTickCount64() + static_cast<ULONGLONG>(g_cfg.reportSeconds) * 1000;

            for (;;) {
                if (timer) {
                    LARGE_INTEGER due;
                    due.QuadPart = -static_cast<LONGLONG>(g_cfg.intervalMs) * 10000;
                    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject(timer, INFINITE);
                } else {
                    Sleep(g_cfg.intervalMs);
                }

                Record(frames, SampleOnce(frames));

                if (GetTickCount64() >= nextReport) {
                    Report();
                    ResetWindow();
                    nextReport = GetTickCount64() + static_cast<ULONGLONG>(g_cfg.reportSeconds) * 1000;
                }
            }

            return 0;
        }

        uint32_t Clamped(const char* key, int fallback, int lo, int hi)
        {
            const int v = wxl::ini::GetInt("Profiler", key, fallback);
            return static_cast<uint32_t>(v < lo ? lo : (v > hi ? hi : v));
        }
    }

    void Start()
    {
        if (!wxl::ini::GetBool("Profiler", "Enabled", false)) {
            return;
        }

        g_cfg.intervalMs = Clamped("IntervalMs", 2, 1, 50);
        g_cfg.reportSeconds = Clamped("ReportSeconds", 10, 2, 600);
        g_cfg.topCount = Clamped("TopCount", 25, 5, 100);
        g_cfg.depth = Clamped("StackDepth", 32, 4, static_cast<int>(kMaxDepth));

        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_target, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) {
            wxl::LogCat("PROFILER", "cannot open the main thread (error %lu), profiler off", GetLastError());
            return;
        }

        HANDLE thread = CreateThread(nullptr, 0, SamplerMain, nullptr, 0, nullptr);

        if (!thread) {
            wxl::LogCat("PROFILER", "cannot start the sampler thread (error %lu), profiler off", GetLastError());
            CloseHandle(g_target);
            g_target = nullptr;
            return;
        }

        CloseHandle(thread);
        wxl::LogCat("PROFILER", "sampling the main thread every %u ms, a report every %u s (top %u, stack depth %u)", g_cfg.intervalMs, g_cfg.reportSeconds, g_cfg.topCount, g_cfg.depth);
    }
}

#else

namespace wxl::profiler
{
    void Start() {}
}

#endif
