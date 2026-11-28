#include <cstdint>
#include "WoW/Source/WowServices/PatchFiles.h"
#include "Engine/Source/Base/Sort.h"
#include "Engine/Source/Storm/H/storm.h"
#include "WoW/Source/Client.h"
#include <cctype>
#include <cstring>

namespace {

// WXL: patch archives are named patch-<token>.MPQ (or patch-<locale>-<token>.MPQ) where <token> is 1 to 3 digits
// or 1 to 3 letters. Load order, lowest to highest priority: numbers ascending by value, then letters in
// alphabetical order (a, aa, aaa, aab, ..., ab, ..., b, ..., zzz).

bool IsPatchToken(const char* text, size_t length) {
    if (length < 1 || length > 3) {
        return false;
    }

    bool digits = true;
    bool letters = true;

    for (size_t i = 0; i < length; i++) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        digits = digits && std::isdigit(c) != 0;
        letters = letters && std::isalpha(c) != 0;
    }

    return digits || letters;
}

bool StartsWithI(const char* text, const char* prefix) {
    for (; *prefix; prefix++, text++) {
        if (std::tolower(static_cast<unsigned char>(*text)) != std::tolower(static_cast<unsigned char>(*prefix))) {
            return false;
        }
    }

    return true;
}

// Splits "<dir>\\patch-<...>-<token>.MPQ" into the directory length and the token.
void SplitPatchPath(const char* path, size_t& dirLength, const char*& token, size_t& tokenLength) {
    const char* slash = std::strrchr(path, '\\');
    const char* slash2 = std::strrchr(path, '/');

    if (slash2 > slash) {
        slash = slash2;
    }

    const char* file = slash ? slash + 1 : path;
    dirLength = static_cast<size_t>(file - path);

    const char* dot = std::strrchr(file, '.');
    const char* end = dot ? dot : file + std::strlen(file);
    const char* dash = end;

    while (dash > file && dash[-1] != '-') {
        dash--;
    }

    token = dash;
    tokenLength = static_cast<size_t>(end - dash);
}

int CompareTokens(const char* a, size_t aLength, const char* b, size_t bLength) {
    const bool aDigits = IsPatchToken(a, aLength) && std::isdigit(static_cast<unsigned char>(a[0]));
    const bool bDigits = IsPatchToken(b, bLength) && std::isdigit(static_cast<unsigned char>(b[0]));

    if (aDigits != bDigits) {
        return aDigits ? -1 : 1;     // numbers before letters
    }

    if (aDigits) {
        while (aLength > 1 && *a == '0') {
            a++;
            aLength--;
        }

        while (bLength > 1 && *b == '0') {
            b++;
            bLength--;
        }

        if (aLength != bLength) {
            return aLength < bLength ? -1 : 1;     // fewer digits = smaller number
        }
    }

    const size_t common = aLength < bLength ? aLength : bLength;

    for (size_t i = 0; i < common; i++) {
        const int ca = std::tolower(static_cast<unsigned char>(a[i]));
        const int cb = std::tolower(static_cast<unsigned char>(b[i]));

        if (ca != cb) {
            return ca < cb ? -1 : 1;
        }
    }

    if (aLength != bLength) {
        return aLength < bLength ? -1 : 1;     // a before aa
    }

    return 0;
}

} // namespace

// VERIFY: 204ba559 auto
// OFFSET: 0x00401200
static int32_t CompareStrings(const void* a, const void* b, void* context) {
    const char* pa = *static_cast<char* const*>(a);
    const char* pb = *static_cast<char* const*>(b);

    // WXL: archives in the same directory are ordered by their patch token (numeric, then alphabetical);
    // anything else keeps the plain case-insensitive path order. The list is sorted descending.
    size_t dirA, dirB, lenA, lenB;
    const char* tokA;
    const char* tokB;
    SplitPatchPath(pa, dirA, tokA, lenA);
    SplitPatchPath(pb, dirB, tokB, lenB);

    if (dirA == dirB && !SStrCmpI(pa, pb, static_cast<uint32_t>(dirA))) {
        const int result = CompareTokens(tokA, lenA, tokB, lenB);

        if (result) {
            return -result;
        }
    }

    return -SStrCmpI(pa, pb, STORM_MAX_STR);
}

// VERIFY: b136b0d2 manual
// OFFSET: 0x00405A10
int32_t PatchFiles::EnumPatchArchives(OS_FILE_DATA& data, void* param) {
    PatchFiles* files = static_cast<PatchFiles*>(param);

    // WXL: wildcard matches must be exactly <prefix><1-3 digits or 1-3 letters>.MPQ (the pattern's ? also matches '-', '_', ...)
    if (files->m_tokenPrefix[0]) {
        const size_t prefixLength = std::strlen(files->m_tokenPrefix);
        const char* name = data.fileName;
        const char* dot = std::strrchr(name, '.');

        if (!StartsWithI(name, files->m_tokenPrefix) || !dot || dot < name + prefixLength
            || !IsPatchToken(name + prefixLength, static_cast<size_t>(dot - (name + prefixLength)))) {
            return 0;
        }
    }

    char path[260];
    SStrPrintf(path, sizeof(path), "%s%s", files->m_directory, data.fileName);

    char** slot = files->m_files.New();
    *slot = SStrDupA(path, __FILE__, __LINE__);

    return 0;
}

// VERIFY: 4fd60074 manual
// OFFSET: 0x00405AB0
PatchFiles::PatchFiles(const char* locale, bool flag) {
    PATCHARCHIVESPEC specs[16] = {
        { 0, 0, false, "Data\\", "patch-?.MPQ" },
        { 0, 0, false, "Data\\%s\\", "patch-%s-?.MPQ" },
        { 0, 0, false, "Data\\", "patch-??.MPQ" },
        { 0, 0, false, "Data\\%s\\", "patch-%s-??.MPQ" },
        { 0, 0, false, "Data\\", "patch-???.MPQ" },
        { 0, 0, false, "Data\\%s\\", "patch-%s-???.MPQ" },
        { 1, 0, false, "Data\\", "patch.MPQ" },
        { 1, 0, false, "Data\\%s\\", "patch-%s.MPQ" },
        { 1, 1, false, "Data\\", "patch-4.MPQ" },
        { 1, 1, false, "Data\\%s\\", "patch-%s-4.MPQ" },
        { 1, 1, false, "Data\\", "patch-3.MPQ" },
        { 1, 1, false, "Data\\%s\\", "patch-%s-3.MPQ" },
        { 1, 1, false, "..\\Data\\", "patch-2.MPQ" },
        { 1, 1, false, "..\\Data\\%s\\", "patch-%s-2.MPQ" },
        { 1, 1, false, "..\\Data\\", "patch.MPQ" },
        { 1, 1, false, "..\\Data\\%s\\", "patch-%s.MPQ" },
    };

    char directory[256];
    char pattern[256];
    char installed[256];

    this->m_directory = directory;
    const char* installPath = GetInstallLocationString();
    int32_t wanted = flag;

    for (int32_t pass = 0; pass <= 1; pass++) {
        for (uint32_t i = 0; i < sizeof(specs) / sizeof(specs[0]); i++) {
            PATCHARCHIVESPEC& spec = specs[i];

            if (spec.m_pass != pass || spec.m_flag != wanted) {
                continue;
            }

            SStrPrintf(directory, sizeof(directory), spec.m_directory, locale);
            SStrPrintf(pattern, sizeof(pattern), spec.m_pattern, locale);

            if (spec.m_useInstallPath && *installPath) {
                SStrPrintf(installed, sizeof(installed), "%s%s", installPath, directory);
                SStrCopy(directory, installed, sizeof(directory));
            }

            // WXL: a pattern with a wildcard only accepts names whose variable part is a patch token
            this->m_tokenPrefix[0] = '\0';
            const char* wildcard = std::strchr(pattern, '?');

            if (wildcard && static_cast<size_t>(wildcard - pattern) < sizeof(this->m_tokenPrefix)) {
                std::memcpy(this->m_tokenPrefix, pattern, static_cast<size_t>(wildcard - pattern));
                this->m_tokenPrefix[wildcard - pattern] = '\0';
            }

            OsFileList(this->m_directory, pattern, PatchFiles::EnumPatchArchives, this, 0);
            this->m_tokenPrefix[0] = '\0';
        }

        if (pass == 0) {
            quicksort(this->m_files.Ptr(), this->m_files.Count(), sizeof(char*), CompareStrings, nullptr);
        }
    }
}

// VERIFY: ff9d1c1e manual
// OFFSET: 0x00405D70
PatchFiles::~PatchFiles() {
    for (uint32_t i = 0; i < this->m_files.Count(); i++) {
        if (this->m_files[i]) {
            SMemFree(this->m_files[i], __FILE__, __LINE__, 0);
        }
    }
}
