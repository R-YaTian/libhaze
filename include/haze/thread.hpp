#pragma once

#include <switch.h>
#include <vapours/results.hpp>

namespace sphaira::utils {

using Result = ams::Result;

// Lower numerical values are higher priority on Horizon OS (main UI is 0x2C, workers are 0x3B).
constexpr int MtpCtrlThreadPriority = 0x2A;
constexpr int MtpIoThreadPriority   = 0x2B;
constexpr int MtpMainThreadPriority = 0x2D;
constexpr int DefaultThreadPriority = 0x3B;

inline Result CreateThread(Thread *t, ThreadFunc entry, void *arg, size_t stack_sz = 1024*128, int prio = DefaultThreadPriority) {
    u64 core_mask = 0;
    R_TRY(svcGetInfo(&core_mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0));
    R_TRY(threadCreate(t, entry, arg, nullptr, stack_sz, prio, -2));
    if (const Result rc = svcSetThreadCoreMask(t->handle, -1, core_mask); R_FAILED(rc)) {
        threadClose(t);
        R_RETURN(rc);
    }
    R_SUCCEED();
}

inline Result CreateThreadDedicated(Thread *t, ThreadFunc entry, void *arg, int cpuid, int prio, size_t stack_sz = 1024*128) {
    R_TRY(threadCreate(t, entry, arg, nullptr, stack_sz, prio, cpuid));
    R_SUCCEED();
}

} // namespace sphaira::utils
