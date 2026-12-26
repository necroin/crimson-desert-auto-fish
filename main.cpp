#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <atomic>
#include "MinHook.h"

constexpr uintptr_t RVA_HOOK_SET = 0x14C68D0;      // getContextType_FISHING_HOOK_SET
constexpr uintptr_t RVA_CATCH_ING = 0x14C69E0;     // getContextType_FISHING_CATCH_ING
constexpr uintptr_t RVA_GET_START = 0x14C6C80;     // getContextType_FISHING_GET_START
constexpr uintptr_t RVA_CONTROL_WAIT = 0x14C6640;  // getContextType_FISHING_LURE_CONTROL_WAIT
constexpr uintptr_t RVA_CANCEL = 0x14C70E0;        // getContextType_FISHING_CANCEL
constexpr uintptr_t RVA_CHECK_SUCCESS = 0x14C1C50; // ScriptCondition_CheckSuccessCatchByFishing
constexpr uintptr_t RVA_REEL_TICK_1 = 0x14C48A0;   // Расчёт подмотки
constexpr uintptr_t RVA_PULL_CHECK = 0x14C3600;    // Проверка дистанции до берега
constexpr uintptr_t RVA_GET_RESULT = 0x14C7A90;    // FUN_1414c7a90 -> Возвращает 1 при успехе, 2..5 при провале!

constexpr uintptr_t RVA_SEND_EVENT = 0x958CBE0;    // thunk_FUN_14958cbe0
constexpr uintptr_t RVA_INIT_EVENT = 0x1A17720;    // FUN_141a17720
constexpr uintptr_t RVA_CATCH_EVT_ID = 0x6ED980C;  // DAT_146ed980c
constexpr uintptr_t RVA_CATCH_EVT_VAL = 0x6ED9810; // DAT_146ed9810

constexpr uintptr_t RVA_ACTION_REEL_PRESS = 0x7011574;
constexpr uintptr_t RVA_ACTION_REEL_ROLL = 0x70114C8;

constexpr ULONGLONG CATCH_DELAY_MS = 350;

static HMODULE g_hModule = nullptr;
static uintptr_t g_base = 0;
static std::atomic<bool> g_isCatching{false};
static std::atomic<bool> g_eventSent{false};
static std::atomic<ULONGLONG> g_catchStartTime{0};
static std::atomic<bool> g_inputHooked{false};

static void WriteLog(const char *fmt, ...)
{
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(g_hModule, path, MAX_PATH))
        return;
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash)
        return;
    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"InstantFishingFixed.log");

    FILE *f = nullptr;
    if (_wfopen_s(&f, path, L"a") == 0 && f)
    {
        va_list args;
        va_start(args, fmt);
        vfprintf(f, fmt, args);
        fprintf(f, "\n");
        va_end(args);
        fclose(f);
    }
}

static void ResetFishingState(const char *reason)
{
    if (g_isCatching.exchange(false))
    {
        g_catchStartTime.store(0);
        g_eventSent.store(false);
        WriteLog("[State] Reset by %s", reason);
    }
}

using FnContextUpdate = void *(__fastcall *)(void *p1, void *p2);
using FnCheckSuccess = uint64_t(__fastcall *)(int64_t p1, uint64_t *p2);
using FnReelTick1 = void(__fastcall *)(int64_t *p1, int64_t p2, int64_t p3, int64_t p4);
using FnPullCheck = void(__fastcall *)(int64_t p1, int64_t p2, int64_t p3, uint64_t p4);
using FnIsInputActive = uint8_t(__fastcall *)(void *inputMgr, uint32_t actionId);
using FnGetResult = uint8_t(__fastcall *)(void *p1, void *p2, void *p3, void *p4);
using FnInitEvent = void(__fastcall *)(void *buf, void *desc);
using FnSendEvent = void(__fastcall *)(int64_t target, void *senderPtr, void *buf, int64_t zero);

static FnContextUpdate oHookSet = nullptr;
static FnContextUpdate oCatchIng = nullptr;
static FnContextUpdate oGetStart = nullptr;
static FnContextUpdate oControlWait = nullptr;
static FnContextUpdate oCancel = nullptr;
static FnCheckSuccess oCheckSuccess = nullptr;
static FnReelTick1 oReelTick1 = nullptr;
static FnPullCheck oPullCheck = nullptr;
static FnIsInputActive oIsInputActive = nullptr;
static FnGetResult oGetResult = nullptr;

// Главный перехватчик результата рыбалки (FUN_1414c7a90): подменяем статус на 1 (Успех)
uint8_t __fastcall hkGetResult(void *p1, void *p2, void *p3, void *p4)
{
    uint8_t orig = oGetResult(p1, p2, p3, p4);
    if (g_isCatching.load())
    {
        WriteLog("[Result] GetResult called (orig=%u) -> forcing 1 (SUCCESS)!", orig);
        return 1;
    }
    return orig;
}

uint8_t __fastcall hkIsInputActive(void *inputMgr, uint32_t actionId)
{
    if (g_isCatching.load() && g_base != 0)
    {
        uint32_t pressId = *reinterpret_cast<uint32_t *>(g_base + RVA_ACTION_REEL_PRESS);
        uint32_t rollId = *reinterpret_cast<uint32_t *>(g_base + RVA_ACTION_REEL_ROLL);
        if ((pressId != 0 && actionId == pressId) || (rollId != 0 && actionId == rollId))
        {
            return 1;
        }
    }
    return oIsInputActive(inputMgr, actionId);
}

void *__fastcall hkHookSet(void *p1, void *p2)
{
    ResetFishingState("HOOK_SET");
    return oHookSet(p1, p2);
}

void *__fastcall hkControlWait(void *p1, void *p2)
{
    ResetFishingState("CONTROL_WAIT");
    return oControlWait(p1, p2);
}

void *__fastcall hkGetStart(void *p1, void *p2)
{
    WriteLog("[Catch] Fish landed -> FISHING_GET_START triggered!");
    ResetFishingState("GET_START");
    return oGetStart(p1, p2);
}

void *__fastcall hkCancel(void *p1, void *p2)
{
    ResetFishingState("CANCEL");
    return oCancel(p1, p2);
}

void *__fastcall hkCatchIng(void *p1, void *p2)
{
    if (p2 != nullptr)
    {
        uint8_t stateFlag = *reinterpret_cast<uint8_t *>(reinterpret_cast<uintptr_t>(p2) + 0x21);
        if (stateFlag != 2 && !g_isCatching.load())
        {
            g_catchStartTime.store(GetTickCount64());
            g_eventSent.store(false);
            g_isCatching.store(true);
            WriteLog("[Catch] Started catching phase (flag=%u), timer armed for %llu ms", stateFlag, CATCH_DELAY_MS);
        }
    }
    return oCatchIng(p1, p2);
}

void __fastcall hkReelTick1(int64_t *p1, int64_t p2, int64_t p3, int64_t p4)
{
    if (!g_inputHooked.load() && p3 != 0)
    {
        int64_t p3_18 = *reinterpret_cast<int64_t *>(p3 + 0x18);
        if (p3_18 != 0)
        {
            int64_t lVar8 = *reinterpret_cast<int64_t *>(p3_18 + 0x20);
            if (lVar8 != 0 && *reinterpret_cast<int32_t *>(lVar8 + 0x28) != 0)
            {
                int64_t lVar8_20 = *reinterpret_cast<int64_t *>(lVar8 + 0x20);
                if (lVar8_20 != 0)
                {
                    void *plVar4 = *reinterpret_cast<void **>(lVar8_20 + 0x10);
                    if (plVar4 != nullptr)
                    {
                        void **vtable = *reinterpret_cast<void ***>(plVar4);
                        void *targetInputFn = vtable[0x40 / 8];
                        if (targetInputFn != nullptr && !g_inputHooked.exchange(true))
                        {
                            if (MH_CreateHook(targetInputFn, reinterpret_cast<void *>(&hkIsInputActive), reinterpret_cast<void **>(&oIsInputActive)) == MH_OK &&
                                MH_EnableHook(targetInputFn) == MH_OK)
                            {
                                WriteLog("[Hook] Dynamic Input Hook installed at 0x%llX", reinterpret_cast<uintptr_t>(targetInputFn));
                            }
                        }
                    }
                }
            }
        }
    }

    oReelTick1(p1, p2, p3, p4);

    if (g_isCatching.load() && p3 != 0 && p4 != 0)
    {
        int64_t fishCtx = *reinterpret_cast<int64_t *>(p3 + 0x28);
        float dt = *reinterpret_cast<float *>(p3 + 0x24);
        *reinterpret_cast<uint8_t *>(p4 + 0x82) = 1;
        *reinterpret_cast<float *>(p4 + 0x84) = (dt > 0.0f) ? (150.0f * dt) : 4.0f;
        if (fishCtx != 0)
        {
            *reinterpret_cast<float *>(fishCtx + 0xD0) = 150.0f;
            *reinterpret_cast<float *>(fishCtx + 0xD4) = 0.5f;
        }
    }
}

void __fastcall hkPullCheck(int64_t p1, int64_t p2, int64_t p3, uint64_t p4)
{
    oPullCheck(p1, p2, p3, p4);

    if (g_isCatching.load() && !g_eventSent.load() && p2 != 0 && p3 != 0)
    {
        ULONGLONG elapsed = GetTickCount64() - g_catchStartTime.load();
        if (elapsed >= CATCH_DELAY_MS)
        {
            int64_t p2Comp = *reinterpret_cast<int64_t *>(p2 + 0x68);
            if (p2Comp != 0)
            {
                int64_t eventTarget = *reinterpret_cast<int64_t *>(p2Comp + 0x58);
                if (eventTarget != 0)
                {
                    g_eventSent.store(true);

                    alignas(16) uint8_t eventBuf[256]{};
                    struct EventDesc
                    {
                        uint32_t low;
                        uint32_t evtId;
                        float evtVal;
                        uint32_t pad;
                    } desc{};

                    desc.low = 0xFFFF;
                    desc.evtId = *reinterpret_cast<uint32_t *>(g_base + RVA_CATCH_EVT_ID);
                    desc.evtVal = *reinterpret_cast<float *>(g_base + RVA_CATCH_EVT_VAL);

                    auto fnInit = reinterpret_cast<FnInitEvent>(g_base + RVA_INIT_EVENT);
                    auto fnSend = reinterpret_cast<FnSendEvent>(g_base + RVA_SEND_EVENT);

                    int64_t sender = p3;
                    fnInit(eventBuf, &desc);
                    fnSend(eventTarget, &sender, eventBuf, 0);

                    WriteLog("[Catch] Sent Catch Event (id=0x%X) after %llu ms!", desc.evtId, elapsed);
                }
            }
        }
    }
}

uint64_t __fastcall hkCheckSuccess(int64_t p1, uint64_t *p2)
{
    uint64_t origResult = oCheckSuccess(p1, p2);
    if (origResult != 0)
    {
        ResetFishingState("NATURAL_CATCH");
        return origResult;
    }

    if (g_isCatching.load())
    {
        ULONGLONG elapsed = GetTickCount64() - g_catchStartTime.load();
        if (elapsed >= CATCH_DELAY_MS)
        {
            WriteLog("[Catch] CheckSuccess forced -> 1 after %llu ms!", elapsed);
            ResetFishingState("INSTANT_CATCH");
            return 1;
        }
    }
    return 0;
}

DWORD WINAPI InitThread(LPVOID)
{
    HMODULE hGame = GetModuleHandleW(L"CrimsonDesert.exe");
    if (!hGame)
        return 0;

    g_base = reinterpret_cast<uintptr_t>(hGame);
    WriteLog("=== InstantFishingFixed initialized. Base=0x%llX ===", g_base);

    if (MH_Initialize() != MH_OK)
    {
        WriteLog("ERROR: MH_Initialize failed");
        return 0;
    }

    struct HookEntry
    {
        const char *name;
        uintptr_t rva;
        void *detour;
        void **original;
    } hooks[] = {
        {"HOOK_SET", RVA_HOOK_SET, reinterpret_cast<void *>(&hkHookSet), reinterpret_cast<void **>(&oHookSet)},
        {"CATCH_ING", RVA_CATCH_ING, reinterpret_cast<void *>(&hkCatchIng), reinterpret_cast<void **>(&oCatchIng)},
        {"GET_START", RVA_GET_START, reinterpret_cast<void *>(&hkGetStart), reinterpret_cast<void **>(&oGetStart)},
        {"CONTROL_WAIT", RVA_CONTROL_WAIT, reinterpret_cast<void *>(&hkControlWait), reinterpret_cast<void **>(&oControlWait)},
        {"CANCEL", RVA_CANCEL, reinterpret_cast<void *>(&hkCancel), reinterpret_cast<void **>(&oCancel)},
        {"CHECK_SUCCESS", RVA_CHECK_SUCCESS, reinterpret_cast<void *>(&hkCheckSuccess), reinterpret_cast<void **>(&oCheckSuccess)},
        {"REEL_TICK_1", RVA_REEL_TICK_1, reinterpret_cast<void *>(&hkReelTick1), reinterpret_cast<void **>(&oReelTick1)},
        {"PULL_CHECK", RVA_PULL_CHECK, reinterpret_cast<void *>(&hkPullCheck), reinterpret_cast<void **>(&oPullCheck)},
        {"GET_RESULT", RVA_GET_RESULT, reinterpret_cast<void *>(&hkGetResult), reinterpret_cast<void **>(&oGetResult)},
    };
    for (const auto &h : hooks)
    {
        void *target = reinterpret_cast<void *>(g_base + h.rva);
        if (MH_CreateHook(target, h.detour, h.original) != MH_OK || MH_EnableHook(target) != MH_OK)
        {
            WriteLog("ERROR: Failed to hook %s at 0x%llX", h.name, reinterpret_cast<uintptr_t>(target));
            MH_DisableHook(MH_ALL_HOOKS);
            MH_Uninitialize();
            return 0;
        }
    }
    WriteLog("SUCCESS: All 9 hooks installed and enabled!");
    return 0;
}
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE hThread = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
        if (hThread)
            CloseHandle(hThread);
    }
    return TRUE;
}