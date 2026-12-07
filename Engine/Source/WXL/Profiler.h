#ifndef WXL_PROFILER_H
#define WXL_PROFILER_H

// WXL: opt-in sampling profiler of the main (render) thread, for finding what a slow frame is made of.
//
//   [Profiler]
//   Enabled=0          ; 1 = sample the main thread and log a report
//   IntervalMs=2       ; 1..50, time between two samples (2 = about 500 samples per second)
//   ReportSeconds=10   ; 2..600, how often a report is written to WXL.log (category PROFILER)
//   TopCount=25        ; 5..100, rows per list
//   StackDepth=32      ; 4..48, frames walked per sample (the "incl" column needs the callers)
//
// Each report has the share of samples by module (is the time in the client, in d3d9 / the GPU driver, or waiting in ntdll?),
// then the hottest functions by own time ("self") and by time including their callees ("incl"), as module+offset of the function
// start. The client has no symbols: resolve an offset against the exe with its .pdata (or a PDB if one exists).
// x64 MSVC only; elsewhere Start() does nothing.

namespace wxl::profiler
{
    /// Reads [Profiler] from WXLSetup.ini and, when enabled, starts sampling the calling thread. Call it once from the main thread.
    void Start();
}

#endif
