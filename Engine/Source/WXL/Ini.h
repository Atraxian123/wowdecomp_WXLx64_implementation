// WXLSetup.ini: the one place that finds it, reads it, notices that it changed, and lets the console override a value
// for the session. Everything in WXLCore, WXLEquip and (through the module API) every module reads its settings here.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
//
// Where the file is: <client folder>\WXL\WXLSetup.ini, or the copy beside the executable (the old place) when the WXL
// one does not exist. The environment variable WXL_INI, when set, names a file to use instead (for testing).
//
// Reading: the file is read ONCE, at start-up (Load, which every other call also does first if nobody has), into a
// snapshot in memory. Every Get* call, from any thread and any module, answers from that snapshot: no module opens the
// file itself. A missing file, section or key gives the caller's default, never an error. A value overridden for the
// session (Set) wins over the snapshot.
//
// Polling: [Ini] PollMs=<milliseconds> says how often the file is looked at for a save by something else.
//     PollMs=0      never: the snapshot from start-up stands (until Reload() or Save()), the file is not even stat'ed
//     PollMs=1000   at most once a second          (default 500; missing or empty gives the default)
// The poll is central and lazy: whichever thread calls Generation() / Stamp() first after the interval does the one
// stat (and, if the file changed, the one re-read) and every module sees the result. It can itself be changed live
// (`wxl set Ini PollMs 0`). A file that is missing or half-written at a poll keeps the last good snapshot.
//
// Changing it live: Generation() goes up when the snapshot is replaced because the file was saved by anything, and when
// Set / Unset / ClearOverrides / Save / Reload change what a read returns. A module that caches settings keeps the number it read them at and re-reads when
// it differs:
//
//     static uint32_t seen = ~0u;  static Config cfg;
//     if (wxl::ini::Generation() != seen) { seen = wxl::ini::Generation(); cfg = ReadConfig(); }
//
// Generation() is cheap (an atomic load and, at most once per PollMs, one file-time query), so calling it every frame
// is fine. Stamp() is the same signal as a 64-bit number for callers that compare it (the module API's iniStamp).
//
// This file never logs: Log.cpp reads its own switches through it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace wxl::ini
{
    /// Reads the file into the snapshot. Called once at start-up (WXL::InitModules); calling it again does nothing.
    void Load();
    /// Reads the file again now, whatever PollMs says (for PollMs=0, or to apply a save at once). True when the file
    /// could be read; Generation() goes up.
    bool Reload();
    /// [Ini] PollMs as it stands now (0: the file is never polled).
    int  PollMs();

    /// The file in use ("" when it cannot be located). Valid until the next call.
    const char* Path();

    int         GetInt(const char* section, const char* key, int defaultValue);
    bool        GetBool(const char* section, const char* key, bool defaultValue);
    /// A decimal number written 1.25 or 1,25.
    float       GetFloat(const char* section, const char* key, float defaultValue);
    /// True when the key exists (even with an empty value). *out is "" otherwise.
    bool        GetString(const char* section, const char* key, char* out, size_t cap);
    std::string GetText(const char* section, const char* key, const char* defaultValue = "");

    uint32_t    Generation();
    uint64_t    Stamp();   // the snapshot's file time with Generation() added: changes on a save and on an override

    // ---- overrides: live toggles that do not touch the file ----------------------------------------------------
    struct Entry
    {
        std::string section, key, value;
    };

    /// Makes reads of section/key return value until Unset / ClearOverrides / Save. False for an empty section or key.
    bool               Set(const char* section, const char* key, const char* value);
    bool               Unset(const char* section, const char* key);
    void               ClearOverrides();
    std::vector<Entry> Overrides();
    /// Writes every override into the file and drops them. False if the file could not be written (nothing is lost:
    /// the overrides stay).
    bool               Save();

    // ---- listing, for the console ----------------------------------------------------------------------------
    std::vector<std::string>                       Sections();
    /// The keys of a section as the file has them, overrides applied, in file order (keys that exist only as an
    /// override are appended).
    std::vector<std::pair<std::string, std::string>> Section(const char* section);
}
