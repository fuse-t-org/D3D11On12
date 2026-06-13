#include <windows.h>

#include <pix3.h>

static constexpr UINT ScorpiPixStorageQwords = 1024;
static thread_local UINT64 g_scorpiPixStorage[ScorpiPixStorageQwords] = {};
static thread_local PIXEventsThreadInfo g_scorpiPixThreadInfo = {
    nullptr,
    g_scorpiPixStorage + ScorpiPixStorageQwords -
        PIXEventsReservedRecordSpaceQwords,
    g_scorpiPixStorage,
};

extern "C" PIXEventsThreadInfo *WINAPI
PIXGetThreadInfo() noexcept
{
    if (g_scorpiPixThreadInfo.destination == nullptr ||
        g_scorpiPixThreadInfo.destination >=
            g_scorpiPixThreadInfo.biasedLimit) {
        g_scorpiPixThreadInfo.destination = g_scorpiPixStorage;
    }
    return &g_scorpiPixThreadInfo;
}

extern "C" UINT64 WINAPI
PIXEventsReplaceBlock(PIXEventsThreadInfo *threadInfo, bool) noexcept
{
    if (threadInfo != nullptr) {
        threadInfo->destination = g_scorpiPixStorage;
        threadInfo->biasedLimit =
            g_scorpiPixStorage + ScorpiPixStorageQwords -
                PIXEventsReservedRecordSpaceQwords;
    }
    return PIXGetTimestampCounter();
}

extern "C" void WINAPI
PIXNotifyWakeFromFenceSignal(HANDLE)
{
}
