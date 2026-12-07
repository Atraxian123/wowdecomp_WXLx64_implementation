#include "Engine/Source/WXL/Crash.h"

#ifdef _WIN32

#include "Engine/Source/WXL/Log.h"

#include <windows.h>
#include <dbghelp.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace wxl
{
    namespace
    {
        std::mutex g_symMutex;
        bool       g_symReady = false;

        const char* BaseName(const char* path)
        {
            const char* slash = std::strrchr(path, '\\');
            return slash ? slash + 1 : path;
        }

        /// Nearest preceding named export of the module (an approximation: only exported functions have a name without a PDB).
        /// Plain pointer arithmetic under SEH: the headers of a loaded module are readable, but a corrupt image must not crash the handler.
        bool NearestExport(HMODULE module, uintptr_t rva, char* name, size_t nameSize, uintptr_t* offset)
        {
#ifdef _MSC_VER
            __try
            {
                const BYTE* base = reinterpret_cast<const BYTE*>(module);
                const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
                if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
                const IMAGE_NT_HEADERS* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
                if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
                const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
                if (!dir.VirtualAddress) return false;
                const IMAGE_EXPORT_DIRECTORY* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
                const DWORD* funcs = reinterpret_cast<const DWORD*>(base + exp->AddressOfFunctions);
                const DWORD* names = reinterpret_cast<const DWORD*>(base + exp->AddressOfNames);
                const WORD*  ords  = reinterpret_cast<const WORD*>(base + exp->AddressOfNameOrdinals);
                DWORD best = 0;
                const char* bestName = nullptr;
                for (DWORD i = 0; i < exp->NumberOfNames; ++i)
                {
                    const DWORD f = funcs[ords[i]];
                    if (f >= dir.VirtualAddress && f < dir.VirtualAddress + dir.Size) continue; // forwarder string, not code
                    if (f <= rva && (!bestName || f >= best)) { best = f; bestName = reinterpret_cast<const char*>(base + names[i]); }
                }
                if (!bestName) return false;
                std::snprintf(name, nameSize, "%s", bestName);
                *offset = rva - best;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
#else
            (void)module; (void)rva; (void)name; (void)nameSize; (void)offset;
            return false;
#endif
        }

        /// Full path of the module that contains the address, its base and whether it lives under the Windows directory.
        bool ModuleOf(void* address, char* path, size_t pathSize, uintptr_t* base, bool* isSystem)
        {
            HMODULE module = nullptr;
            if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    static_cast<LPCSTR>(address), &module) || !module)
                return false;
            GetModuleFileNameA(module, path, static_cast<DWORD>(pathSize));
            *base = reinterpret_cast<uintptr_t>(module);
            static char s_windir[MAX_PATH] = {};
            static size_t s_windirLen = 0;
            if (!s_windirLen)
            {
                GetWindowsDirectoryA(s_windir, sizeof(s_windir));
                s_windirLen = std::strlen(s_windir);
            }
            *isSystem = s_windirLen && _strnicmp(path, s_windir, s_windirLen) == 0;
            return true;
        }

        /// "module+0xRVA" always, plus "function+0xOFF (file:line)" when DbgHelp finds the PDB,
        /// else "~export+0xOFF" (nearest exported name of a DLL; the ~ marks it as approximate).
        void Describe(void* address, char* out, size_t outSize)
        {
            char moduleName[MAX_PATH] = "?";
            HMODULE module = nullptr;
            uintptr_t rva = 0;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   static_cast<LPCSTR>(address), &module) && module)
            {
                GetModuleFileNameA(module, moduleName, sizeof(moduleName));
                rva = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module);
            }

            int n = std::snprintf(out, outSize, "%s+0x%llX", BaseName(moduleName), static_cast<unsigned long long>(rva));

            std::lock_guard<std::mutex> lock(g_symMutex);
            if (!g_symReady)
            {
                SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
                g_symReady = SymInitialize(GetCurrentProcess(), nullptr, TRUE) != FALSE;
            }
            if (!g_symReady || n <= 0 || static_cast<size_t>(n) >= outSize) return;

            alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 256] = {};
            SYMBOL_INFO* sym = reinterpret_cast<SYMBOL_INFO*>(symBuf);
            sym->SizeOfStruct = sizeof(SYMBOL_INFO);
            sym->MaxNameLen   = 255;
            DWORD64 displacement = 0;
            const bool haveSymbol = SymFromAddr(GetCurrentProcess(), reinterpret_cast<DWORD64>(address), &displacement, sym) != FALSE;
            if (!haveSymbol && module)
            {
                char exportName[256];
                uintptr_t exportOffset = 0;
                if (NearestExport(module, rva, exportName, sizeof(exportName), &exportOffset))
                    std::snprintf(out + n, outSize - n, "  ~%s+0x%llX", exportName, static_cast<unsigned long long>(exportOffset));
                return;
            }
            if (haveSymbol)
            {
                n += std::snprintf(out + n, outSize - n, "  %s+0x%llX", sym->Name, static_cast<unsigned long long>(displacement));
                IMAGEHLP_LINE64 line = {};
                line.SizeOfStruct = sizeof(line);
                DWORD lineDisp = 0;
                if (n > 0 && static_cast<size_t>(n) < outSize &&
                    SymGetLineFromAddr64(GetCurrentProcess(), reinterpret_cast<DWORD64>(address), &lineDisp, &line))
                    std::snprintf(out + n, outSize - n, "  (%s:%lu)", BaseName(line.FileName), line.LineNumber);
            }
        }

        /// Copies up to `size` bytes from `address`; returns how many were readable (SEH, never faults the handler).
        size_t ReadCode(const void* address, unsigned char* out, size_t size)
        {
#ifdef _MSC_VER
            size_t got = 0;
            __try
            {
                for (; got < size; ++got) out[got] = static_cast<const unsigned char*>(address)[got];
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return got;
#else
            (void)address; (void)out; (void)size;
            return 0;
#endif
        }

        const char* CodeName(DWORD code)
        {
            switch (code)
            {
                case EXCEPTION_ACCESS_VIOLATION:      return "ACCESS_VIOLATION";
                case EXCEPTION_STACK_OVERFLOW:        return "STACK_OVERFLOW";
                case EXCEPTION_ILLEGAL_INSTRUCTION:   return "ILLEGAL_INSTRUCTION";
                case EXCEPTION_INT_DIVIDE_BY_ZERO:    return "INT_DIVIDE_BY_ZERO";
                case EXCEPTION_IN_PAGE_ERROR:         return "IN_PAGE_ERROR";
                case 0xC0000374:                      return "HEAP_CORRUPTION";
                case 0xC0000409:                      return "STACK_BUFFER_OVERRUN/FAST_FAIL";
                case 0xC0000096:                      return "PRIVILEGED_INSTRUCTION";
                default:                              return "EXCEPTION";
            }
        }

        bool IsInteresting(DWORD code)
        {
            switch (code)
            {
                case EXCEPTION_ACCESS_VIOLATION:
                case EXCEPTION_STACK_OVERFLOW:
                case EXCEPTION_ILLEGAL_INSTRUCTION:
                case EXCEPTION_INT_DIVIDE_BY_ZERO:
                case EXCEPTION_IN_PAGE_ERROR:
                case 0xC0000374:
                case 0xC0000409:
                case 0xC0000096:
                    return true;
                default:
                    return false;
            }
        }

        void (*g_contextCallback)() = nullptr;

        LONG CALLBACK Handler(PEXCEPTION_POINTERS info)
        {
            const EXCEPTION_RECORD* rec = info->ExceptionRecord;
            if (!IsInteresting(rec->ExceptionCode)) return EXCEPTION_CONTINUE_SEARCH;

            // Stack overflow leaves almost no stack: log the bare minimum, then let it propagate.
            const bool stackOverflow = rec->ExceptionCode == EXCEPTION_STACK_OVERFLOW;

            static std::mutex s_mutex;
            static std::unordered_map<void*, unsigned> s_seen;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                unsigned& n = s_seen[rec->ExceptionAddress];
                if (++n > 4) return EXCEPTION_CONTINUE_SEARCH; // same spot again and again: already on record
            }

            if (stackOverflow)
            {
                wxl::LogCat("CRASH", "STACK_OVERFLOW at %p", rec->ExceptionAddress);
                return EXCEPTION_CONTINUE_SEARCH;
            }

            char where[512];
            Describe(rec->ExceptionAddress, where, sizeof(where));
            wxl::LogCat("CRASH", "%s (0x%08lX) at %s  [first-chance: a __try guard may handle this]",
                        CodeName(rec->ExceptionCode), rec->ExceptionCode, where);

            char faultPath[MAX_PATH] = "?";
            uintptr_t faultBase = 0;
            bool faultInSystem = false;
            if (ModuleOf(rec->ExceptionAddress, faultPath, sizeof(faultPath), &faultBase, &faultInSystem))
                wxl::LogCat("CRASH", "  faulting module: %s (base 0x%llX%s)", faultPath, static_cast<unsigned long long>(faultBase),
                            faultInSystem ? ", Windows system DLL" : "");
            else
                wxl::LogCat("CRASH", "  faulting module: none (address 0x%llX is not inside any loaded module: freed or JIT code, or a wild jump)",
                            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(rec->ExceptionAddress)));

            if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2)
            {
                const ULONG_PTR kind = rec->ExceptionInformation[0];
                wxl::LogCat("CRASH", "  %s address 0x%llX",
                            kind == 0 ? "read of" : kind == 1 ? "write to" : kind == 8 ? "execute of" : "access to",
                            static_cast<unsigned long long>(rec->ExceptionInformation[1]));
            }

            // Raw record: an access violation raised by the CPU has info[0] of 0 (read), 1 (write) or 8 (execute);
            // anything else means the exception was raised in software (RaiseException) or the record is not a plain fault.
            wxl::LogCat("CRASH", "  record: %lu parameter(s)", rec->NumberParameters);
            for (DWORD i = 0; i < rec->NumberParameters && i < 4; ++i)
                wxl::LogCat("CRASH", "    info[%lu] = 0x%llX", i, static_cast<unsigned long long>(rec->ExceptionInformation[i]));

#ifdef _WIN64
            if (const CONTEXT* c = info->ContextRecord)
            {
                wxl::LogCat("CRASH", "  RIP=%016llX RSP=%016llX RBP=%016llX", c->Rip, c->Rsp, c->Rbp);
                wxl::LogCat("CRASH", "  RAX=%016llX RCX=%016llX RDX=%016llX RBX=%016llX", c->Rax, c->Rcx, c->Rdx, c->Rbx);
                wxl::LogCat("CRASH", "  RSI=%016llX RDI=%016llX R8 =%016llX R9 =%016llX", c->Rsi, c->Rdi, c->R8, c->R9);
                wxl::LogCat("CRASH", "  R10=%016llX R11=%016llX R12=%016llX R13=%016llX", c->R10, c->R11, c->R12, c->R13);
                wxl::LogCat("CRASH", "  R14=%016llX R15=%016llX EFLAGS=%08lX", c->R14, c->R15, c->EFlags);

                unsigned char code[16] = {};
                const size_t got = ReadCode(reinterpret_cast<const void*>(c->Rip), code, sizeof(code));
                char hex[64] = {};
                for (size_t i = 0; i < got; ++i) std::snprintf(hex + i * 3, sizeof(hex) - i * 3, "%02X ", code[i]);
                wxl::LogCat("CRASH", "  code at RIP: %s", got ? hex : "(unreadable)");
            }
#endif

            if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
            {
                if (void (*callback)() = g_contextCallback) callback();
            }

            void* frames[32] = {};
            const USHORT count = CaptureStackBackTrace(1, 32, frames, nullptr);
            bool culpritLogged = !faultInSystem;   // fault already inside the client or one of its own DLLs
            for (USHORT i = 0; i < count; ++i)
            {
                char line[512];
                Describe(frames[i], line, sizeof(line));
                wxl::LogCat("CRASH", "  #%u %s", static_cast<unsigned>(i), line);

                // A fault inside ntdll / kernelbase / a driver is usually the symptom: name the first caller outside the Windows directory.
                if (!culpritLogged)
                {
                    char path[MAX_PATH];
                    uintptr_t base = 0;
                    bool isSystem = true;
                    if (ModuleOf(frames[i], path, sizeof(path), &base, &isSystem) && !isSystem)
                    {
                        wxl::LogCat("CRASH", "  likely origin: frame #%u in %s  %s", static_cast<unsigned>(i), path, line);
                        culpritLogged = true;
                    }
                }
            }
            return EXCEPTION_CONTINUE_SEARCH;
        }
    }

    void SetCrashContextCallback(void (*callback)())
    {
        g_contextCallback = callback;
    }

    void InstallCrashLogger()
    {
        static bool s_done = false;
        if (s_done) return;
        s_done = true;
        AddVectoredExceptionHandler(1, &Handler);
        wxl::LogCat("CRASH", "crash logger installed");
    }
}

#else

namespace wxl
{
    void InstallCrashLogger() {}
    void SetCrashContextCallback(void (*)()) {}
}

#endif
