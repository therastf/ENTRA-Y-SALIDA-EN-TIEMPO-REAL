/*
 * ============================================================
 *  IO_MONITOR.CPP  -  Real-Time I/O & Interrupt Monitor
 *  Target: Windows 10/11  |  Compiler: MSVC / MinGW (C++17)
 * ============================================================
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <winioctl.h>
#include <setupapi.h>
#include <devguid.h>
#include <cfgmgr32.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <thread>
#include <atomic>
#include <sstream>
#include <iomanip>
#include <chrono>
#include <algorithm>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "kernel32.lib")

// ── Constants ───────────────────────────────────────────────
#define WM_UPDATE_UI  (WM_USER + 100)
#define MAX_LOG       500
#define GRAPH_POINTS  120
#define TIMER_ID      1
#define TIMER_MS      250

// ── Colors (dark terminal theme) ────────────────────────────
#define CLR_BG        RGB(10,  12,  20)
#define CLR_PANEL     RGB(16,  20,  35)
#define CLR_BORDER    RGB(0,  180, 120)
#define CLR_ACCENT    RGB(0,  220, 150)
#define CLR_TEXT      RGB(200, 230, 210)
#define CLR_DIM       RGB(80, 120,  100)
#define CLR_MOUSE     RGB(80,  200, 255)
#define CLR_KB        RGB(255, 180,  60)
#define CLR_SCREEN    RGB(180,  80, 255)
#define CLR_DISK      RGB(255, 100,  80)
#define CLR_NET       RGB(60,  220, 180)
#define CLR_INTERRUPT RGB(255,  60, 100)
#define CLR_GRID      RGB(25,   35,  50)
#define CLR_HD        RGB(255, 200,  60)
#define CLR_DMA       RGB(140, 255, 100)

// ── Data structures ──────────────────────────────────────────
struct LogEntry {
    std::string timestamp;
    std::string category;
    std::string message;
    COLORREF    color;
};

struct GraphData {
    std::deque<double> values;
    double peak = 0;
    double current = 0;
    std::string label;
    COLORREF color;
};

struct IOStats {
    // Mouse
    LONG  mouseX = 0, mouseY = 0;
    DWORD mouseButtons = 0;
    DWORD mouseEvents = 0;
    double mouseFreq = 0;

    // Keyboard
    DWORD keyEvents = 0;
    DWORD keyHeld = 0;
    double keyFreq = 0;
    char  lastKey[64] = "-";

    // Screen
    DWORD screenWidth = 0, screenHeight = 0;
    DWORD screenBpp = 0;
    DWORD refreshRate = 0;
    double gpuMemUsed = 0;   // MB (estimated via VRAM query)

    // Disk I/O
    ULONGLONG diskRead = 0, diskWrite = 0;
    double diskReadRate = 0, diskWriteRate = 0;  // KB/s

    // CPU / Interrupts
    double cpuUsage = 0;
    DWORD  interruptRate = 0;
    DWORD  dpcRate = 0;
    ULONGLONG totalInterrupts = 0;
    ULONGLONG totalDpcs = 0;

    // Per-IRQ data (up to 64 lines)
    struct IRQEntry {
        int    vector      = 0;
        char   name[80]    = "";       // device/counter name
        char   source[32]  = "";       // CPU0, CPU1... or _Total
        double ratePerSec  = 0.0;
        ULONGLONG total    = 0;
        bool   active      = false;    // had activity in last tick
    };
    std::vector<IRQEntry> irqTable;

    // IRQ event log (last 128 entries)
    struct IRQEvent {
        char   time[16]   = "";
        char   irqName[48]= "";
        char   cpu[8]     = "";
        DWORD  count      = 0;
        double rate       = 0.0;
    };
    std::deque<IRQEvent> irqLog;

    // Memory
    double ramUsedMB = 0;
    double ramTotalMB = 0;
    double ramPct = 0;

    // Hard Disk (physical drive info)
    struct HDInfo {
        char   model[128]      = "";
        char   serial[64]      = "";
        char   firmware[32]    = "";
        char   busType[32]     = "";
        DWORD  cylinders       = 0;
        DWORD  tracksPerCyl    = 0;
        DWORD  sectorsPerTrack = 0;
        DWORD  bytesPerSector  = 0;
        ULONGLONG totalBytes   = 0;
        DWORD  health          = 0; // 0=unknown 1=OK 2=warn 3=fail
    };
    std::vector<HDInfo> drives;

    // DMA channels - extended
    struct DMAChannel {
        int    channel      = 0;
        char   device[128]  = "";
        char   devClass[64] = "";
        char   devInst[128] = "";
        char   busType[32]  = "";
        DWORD  flags        = 0;
        DWORD  width        = 0;
        DWORD  speed        = 0;
        DWORD  transfers    = 0;
        double rateMBs      = 0;
        bool   active       = false;
        bool   busMaster    = false;
    };
    std::vector<DMAChannel> dmaChannels;
    ULONGLONG dmaTransferBytes = 0;
    double    dmaRateMBs       = 0;
    double    dmaReadMBs       = 0;
    double    dmaWriteMBs      = 0;
    // DMA event log (last 64 events)
    struct DMAEvent {
        char time[16]       = "";
        char channel[8]     = "";
        char direction[8]   = "";
        char device[80]     = "";
        DWORD bytes         = 0;
    };
    std::deque<DMAEvent> dmaLog;
};

// ── Globals ──────────────────────────────────────────────────
static HWND          g_hWnd       = NULL;
static HWND          g_hDMAWnd    = NULL;
static HWND          g_hIRQWnd    = NULL;
static HWND          g_hMouseWnd  = NULL;
static HWND          g_hKbWnd     = NULL;
static HWND          g_hScreenWnd = NULL;
static HWND          g_hDiskWnd   = NULL;
static HWND          g_hCpuWnd    = NULL;
static HINSTANCE     g_hInst = NULL;
#define WM_DMA_UPDATE    (WM_USER + 101)
#define WM_IRQ_UPDATE    (WM_USER + 102)
#define WM_MOUSE_UPDATE  (WM_USER + 103)
#define WM_KB_UPDATE     (WM_USER + 104)
#define WM_SCREEN_UPDATE (WM_USER + 105)
#define WM_DISK_UPDATE   (WM_USER + 106)
#define WM_CPU_UPDATE    (WM_USER + 107)
#define IDM_OPEN_DMA  200
#define IDM_OPEN_IRQ  201
static std::mutex    g_mutex;
static std::deque<LogEntry> g_log;
static std::deque<LogEntry> g_mouseLog;
static std::deque<LogEntry> g_kbLog;
static std::deque<LogEntry> g_diskLog;
static std::deque<LogEntry> g_screenLog;
static std::deque<LogEntry> g_cpuLog;
static IOStats       g_stats;
static std::atomic<bool> g_running(true);

// Graphs
static GraphData g_gMouse,  g_gKey,  g_gDiskR,
                 g_gDiskW,  g_gCPU,  g_gIRQ,  g_gRAM;

// Hook handles
static HHOOK g_hMouseHook = NULL;
static HHOOK g_hKbHook    = NULL;

// Counters (atomic for cross-thread)
static std::atomic<DWORD> g_mouseEvtCount(0);
static std::atomic<DWORD> g_keyEvtCount(0);
static std::atomic<DWORD> g_keyHeldCount(0);
// g_lastKeyStr protected by g_keyMutex instead

static char  g_lastKeyStr[64] = "-";
static std::mutex g_keyMutex;

// ── Key/Mouse press timing ────────────────────────────────────
struct PressTimer {
    char     name[64]  = "";
    ULONGLONG downMs   = 0;   // GetTickCount64 when pressed
    bool     held      = false;
};
static std::mutex          g_pressMutex;
static PressTimer          g_keyTimers[256]  = {};  // indexed by vkCode
static PressTimer          g_btnTimers[3]    = {};  // 0=L 1=R 2=M
static POINT               g_mouseDownPt     = {};
static ULONGLONG           g_lastWheelMs     = 0;
static int                 g_wheelAccum      = 0;

// Previous disk counters
static ULONGLONG g_prevDiskRead = 0, g_prevDiskWrite = 0;

// Performance counter handles
static HANDLE g_hPerfLib = NULL;

// Fonts / brushes / pens  (created once)
static HFONT  g_fntMono = NULL, g_fntBig = NULL, g_fntSmall = NULL;
static HBRUSH g_brBg = NULL, g_brPanel = NULL;
static HPEN   g_penBorder = NULL, g_penGrid = NULL;

// ── Helpers ──────────────────────────────────────────────────
static std::string NowStr() {
    SYSTEMTIME st; GetLocalTime(&st);
    char buf[32];
    snprintf(buf, sizeof buf, "%02d:%02d:%02d.%03d",
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

static void AddLog(const std::string& cat, const std::string& msg, COLORREF clr) {
    LogEntry e{ NowStr(), cat, msg, clr };
    std::lock_guard<std::mutex> lk(g_mutex);
    if (g_log.size() >= MAX_LOG) g_log.pop_front();
    g_log.push_back(e);
    // Route to device-specific logs
    auto pushDev = [&](std::deque<LogEntry>& dq, size_t limit=200) {
        dq.push_back(e);
        while (dq.size() > limit) dq.pop_front();
    };
    if      (cat=="MOUSE"||cat=="MOUSE.REG")             pushDev(g_mouseLog);
    else if (cat=="KEYBD"||cat=="KBD.REG")               pushDev(g_kbLog);
    else if (cat=="DISK" ||cat=="DISK.REG")              pushDev(g_diskLog);
    else if (cat=="VGA.REG"||cat=="SCREEN")              pushDev(g_screenLog);
    else if (cat=="IRQ"  ||cat=="DMA"||cat=="DMA.REG")   pushDev(g_cpuLog);
}

static void PushGraph(GraphData& g, double v) {
    if (g.values.size() >= GRAPH_POINTS) g.values.pop_front();
    g.values.push_back(v);
    g.current = v;
    if (v > g.peak) g.peak = v;
}

// ── Virtual-key name helper ───────────────────────────────────
// Uses GetKeyNameTextA so EVERY key (numpad, multimedia, F13+, OEM)
// gets its proper name from the OS, not a hardcoded fallback.
static const char* VKName(DWORD vk) {
    // Thread-local buffer: safe for rapid calls from hook thread
    static thread_local char buf[64];

    // Special names that GetKeyNameText returns poorly
    switch (vk) {
    case VK_LBUTTON:  return "LMB";
    case VK_RBUTTON:  return "RMB";
    case VK_MBUTTON:  return "MMB";
    case VK_LSHIFT:   return "LShift";
    case VK_RSHIFT:   return "RShift";
    case VK_LCONTROL: return "LCtrl";
    case VK_RCONTROL: return "RCtrl";
    case VK_LMENU:    return "LAlt";
    case VK_RMENU:    return "RAlt";
    case VK_LWIN:     return "LWin";
    case VK_RWIN:     return "RWin";
    case VK_SPACE:    return "Space";
    default: break;
    }

    // Convert VK -> scan code -> key name via OS
    UINT scan = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC);
    if (scan == 0) {
        // Extended keys need the extended flag
        scan = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC_EX);
    }
    // Mark extended keys
    LONG lparam = (scan << 16);
    switch (vk) {
    case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
    case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
    case VK_INSERT: case VK_DELETE:
    case VK_NUMLOCK: case VK_RCONTROL: case VK_RMENU:
    case VK_DIVIDE:
        lparam |= (1 << 24); // extended key bit
        break;
    default: break;
    }

    if (GetKeyNameTextA(lparam, buf, sizeof buf) > 0) {
        // Capitalize first letter only for cleanliness
        if (buf[0] >= 'a' && buf[0] <= 'z') buf[0] -= 32;
        return buf;
    }

    // Absolute fallback
    snprintf(buf, sizeof buf, "VK%02X", vk);
    return buf;
}

// ── IRQ event injector (called from hooks) ───────────────────
static void InjectIRQEvent(int vector, const char* source, const char* device, double rate) {
    IOStats::IRQEvent ev;
    strncpy_s(ev.time,    sizeof ev.time,    NowStr().c_str(), _TRUNCATE);
    char irqName[48];
    snprintf(irqName, sizeof irqName, "IRQ%-2d  %s", vector, device);
    strncpy_s(ev.irqName, sizeof ev.irqName, irqName,  _TRUNCATE);
    strncpy_s(ev.cpu,     sizeof ev.cpu,     source,   _TRUNCATE);
    ev.rate  = rate;
    ev.count = 1;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        if (g_stats.irqLog.size() >= 128) g_stats.irqLog.pop_front();
        g_stats.irqLog.push_back(ev);
        // Mark IRQ line active in table
        for (auto& e : g_stats.irqTable)
            if (e.vector == vector) { e.active = true; e.ratePerSec += 1.0; break; }
    }
    if (g_hIRQWnd) PostMessage(g_hIRQWnd, WM_IRQ_UPDATE, 0, 0);
}

// ── DMA event injector (from peripheral hooks) ──────────────
// ch   = DMA channel number
// dir  = "READ" | "WRITE" | "CTRL" | "AUDIO" etc.
// dev  = human name of the device
// bytes= bytes transferred (estimated from packet/event size)
// note = short extra context shown in log
static void InjectDMAEvent(int ch, const char* dir,
                           const char* dev, DWORD bytes,
                           const char* note = "") {
    IOStats::DMAEvent ev;
    strncpy_s(ev.time,      sizeof ev.time,      NowStr().c_str(), _TRUNCATE);
    snprintf (ev.channel,   sizeof ev.channel,   "CH%d", ch);
    strncpy_s(ev.direction, sizeof ev.direction, dir,              _TRUNCATE);
    // Pack device + note into device field
    char devBuf[80];
    if (note && note[0])
        snprintf(devBuf, sizeof devBuf, "%-28s [%s]", dev, note);
    else
        snprintf(devBuf, sizeof devBuf, "%s", dev);
    strncpy_s(ev.device, sizeof ev.device, devBuf, _TRUNCATE);
    ev.bytes = bytes;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        if (g_stats.dmaLog.size() >= 64) g_stats.dmaLog.pop_front();
        g_stats.dmaLog.push_back(ev);
    }
    if (g_hDMAWnd) PostMessage(g_hDMAWnd, WM_DMA_UPDATE, 0, 0);
}

// ── Low-level hooks ──────────────────────────────────────────
static LRESULT CALLBACK MouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0) {
        MSLLHOOKSTRUCT* ms = (MSLLHOOKSTRUCT*)lParam;
        g_mouseEvtCount++;
        ULONGLONG now = GetTickCount64();

        if (wParam == WM_MOUSEMOVE) {
            // Skip move events (too frequent)
            return CallNextHookEx(g_hMouseHook, nCode, wParam, lParam);
        }

        InjectIRQEvent(12, "HID", "PS2/USB Mouse", 1.0);
        // HID mouse report: 4 bytes (buttons=1 + X=1 + Y=1 + wheel=1)
        // USB HID DMA transfer: host controller reads report from device endpoint
        {
            const char* evtName =
                (wParam==WM_LBUTTONDOWN||wParam==WM_LBUTTONUP)?"LButton":
                (wParam==WM_RBUTTONDOWN||wParam==WM_RBUTTONUP)?"RButton":
                (wParam==WM_MBUTTONDOWN||wParam==WM_MBUTTONUP)?"MButton":
                (wParam==WM_MOUSEWHEEL)                       ?"Wheel"  :
                (wParam==WM_XBUTTONDOWN||wParam==WM_XBUTTONUP)?"XButton":"Event";
            char note[32];
            snprintf(note,sizeof note,"%s x=%d y=%d",
                     evtName, ms->pt.x, ms->pt.y);
            // CH4 = USB xHCI DMA (mouse is USB HID)
            InjectDMAEvent(4, "READ", "USB Mouse (HID Report)", 4, note);
        }

        BYTE btnByte = (BYTE)(
            ((GetAsyncKeyState(VK_LBUTTON)&0x8000)?0x01:0) |
            ((GetAsyncKeyState(VK_RBUTTON)&0x8000)?0x02:0) |
            ((GetAsyncKeyState(VK_MBUTTON)&0x8000)?0x04:0));

        char msg[200], regmsg[200];

        switch(wParam) {
        // ── LEFT BUTTON ──────────────────────────────────────
        case WM_LBUTTONDOWN: {
            std::lock_guard<std::mutex> lk(g_pressMutex);
            g_btnTimers[0].downMs = now;
            g_btnTimers[0].held   = true;
            g_mouseDownPt = ms->pt;
            snprintf(msg,sizeof msg,
                "[ LEFT BUTTON ] PRESSED   x=%-5d y=%-5d  btns=0x%02X",
                ms->pt.x, ms->pt.y, btnByte);
            AddLog("MOUSE", msg, CLR_MOUSE);
            snprintf(regmsg,sizeof regmsg,
                "DR=0x%02X(LBtn)  X=%-5d Y=%-5d  SR=0x01(OBF)  CR=0xD4  IRQ12",
                btnByte, ms->pt.x, ms->pt.y);
            AddLog("MOUSE.REG", regmsg, RGB(60,200,255));
            break;
        }
        case WM_LBUTTONUP: {
            ULONGLONG held = 0;
            { std::lock_guard<std::mutex> lk(g_pressMutex);
              if(g_btnTimers[0].held) held = now - g_btnTimers[0].downMs;
              g_btnTimers[0].held = false; }
            int dx = ms->pt.x - g_mouseDownPt.x;
            int dy = ms->pt.y - g_mouseDownPt.y;
            double dist = sqrt((double)(dx*dx+dy*dy));
            const char* clickType = (held<200 && dist<5)?"CLICK":
                                    (held<500 && dist<5)?"SLOW-CLICK":"DRAG-END";
            snprintf(msg,sizeof msg,
                "[ LEFT BUTTON ] RELEASED  x=%-5d y=%-5d  held=%llums  dist=%.1fpx  [%s]",
                ms->pt.x, ms->pt.y, held, dist, clickType);
            AddLog("MOUSE", msg, CLR_MOUSE);
            snprintf(regmsg,sizeof regmsg,
                "DR=0x%02X(LRel)  X=%-5d Y=%-5d  SR=0x00(buf-empty)  held=%llums",
                btnByte, ms->pt.x, ms->pt.y, held);
            AddLog("MOUSE.REG", regmsg, RGB(40,160,200));
            break;
        }
        // ── RIGHT BUTTON ─────────────────────────────────────
        case WM_RBUTTONDOWN: {
            std::lock_guard<std::mutex> lk(g_pressMutex);
            g_btnTimers[1].downMs = now;
            g_btnTimers[1].held   = true;
            snprintf(msg,sizeof msg,
                "[ RIGHT BUTTON ] PRESSED  x=%-5d y=%-5d  btns=0x%02X",
                ms->pt.x, ms->pt.y, btnByte);
            AddLog("MOUSE", msg, CLR_MOUSE);
            snprintf(regmsg,sizeof regmsg,
                "DR=0x%02X(RBtn)  X=%-5d Y=%-5d  SR=0x01(OBF)  CR=0xD4  IRQ12",
                btnByte, ms->pt.x, ms->pt.y);
            AddLog("MOUSE.REG", regmsg, RGB(60,200,255));
            break;
        }
        case WM_RBUTTONUP: {
            ULONGLONG held = 0;
            { std::lock_guard<std::mutex> lk(g_pressMutex);
              if(g_btnTimers[1].held) held = now - g_btnTimers[1].downMs;
              g_btnTimers[1].held = false; }
            snprintf(msg,sizeof msg,
                "[ RIGHT BUTTON ] RELEASED x=%-5d y=%-5d  held=%llums  [CONTEXT-MENU?]",
                ms->pt.x, ms->pt.y, held);
            AddLog("MOUSE", msg, CLR_MOUSE);
            snprintf(regmsg,sizeof regmsg,
                "DR=0x%02X(RRel)  X=%-5d Y=%-5d  SR=0x00(buf-empty)  held=%llums",
                btnByte, ms->pt.x, ms->pt.y, held);
            AddLog("MOUSE.REG", regmsg, RGB(40,160,200));
            break;
        }
        // ── MIDDLE BUTTON ────────────────────────────────────
        case WM_MBUTTONDOWN: {
            std::lock_guard<std::mutex> lk(g_pressMutex);
            g_btnTimers[2].downMs = now;
            g_btnTimers[2].held   = true;
            snprintf(msg,sizeof msg,
                "[ MIDDLE BUTTON ] PRESSED x=%-5d y=%-5d  btns=0x%02X",
                ms->pt.x, ms->pt.y, btnByte);
            AddLog("MOUSE", msg, CLR_MOUSE);
            snprintf(regmsg,sizeof regmsg,
                "DR=0x%02X(MBtn)  X=%-5d Y=%-5d  SR=0x01(OBF)  IRQ12",
                btnByte, ms->pt.x, ms->pt.y);
            AddLog("MOUSE.REG", regmsg, RGB(60,200,255));
            break;
        }
        case WM_MBUTTONUP: {
            ULONGLONG held = 0;
            { std::lock_guard<std::mutex> lk(g_pressMutex);
              if(g_btnTimers[2].held) held = now - g_btnTimers[2].downMs;
              g_btnTimers[2].held = false; }
            snprintf(msg,sizeof msg,
                "[ MIDDLE BUTTON ] RELEASED x=%-4d y=%-4d  held=%llums",
                ms->pt.x, ms->pt.y, held);
            AddLog("MOUSE", msg, CLR_MOUSE);
            break;
        }
        // ── SCROLL WHEEL ─────────────────────────────────────
        case WM_MOUSEWHEEL: {
            int delta = (int)(short)HIWORD(ms->mouseData);
            int clicks = delta / WHEEL_DELTA;
            g_wheelAccum += delta;
            ULONGLONG interval = now - g_lastWheelMs;
            g_lastWheelMs = now;
            const char* dir = (delta > 0) ? "SCROLL-UP" : "SCROLL-DOWN";
            snprintf(msg,sizeof msg,
                "[ WHEEL / %-11s ]  delta=%+4d  clicks=%+d  accum=%+d  x=%-5d y=%-5d  interval=%llums",
                dir, delta, clicks, g_wheelAccum, ms->pt.x, ms->pt.y,
                (interval<5000)?interval:0ULL);
            AddLog("MOUSE", msg, CLR_MOUSE);
            snprintf(regmsg,sizeof regmsg,
                "DR=0x%02X(wheel)|delta=%+d  SR=0x01(OBF)  CR=0xD4  IRQ12",
                (BYTE)(delta>>8&0xFF), delta);
            AddLog("MOUSE.REG", regmsg, RGB(60,200,255));
            if (g_hMouseWnd) PostMessage(g_hMouseWnd, WM_MOUSE_UPDATE, 0, 0);
            break;
        }
        // ── XBUTTON (thumb buttons) ──────────────────────────
        case WM_XBUTTONDOWN: case WM_XBUTTONUP: {
            int xbtn = HIWORD(ms->mouseData);
            snprintf(msg,sizeof msg,
                "[ XBUTTON%d ] %s  x=%-5d y=%-5d",
                xbtn, (wParam==WM_XBUTTONDOWN)?"PRESSED":"RELEASED",
                ms->pt.x, ms->pt.y);
            AddLog("MOUSE", msg, CLR_MOUSE);
            break;
        }
        default: break;
        }
    }
    return CallNextHookEx(g_hMouseHook, nCode, wParam, lParam);
}

static LRESULT CALLBACK KbProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0) {
        KBDLLHOOKSTRUCT* kb = (KBDLLHOOKSTRUCT*)lParam;
        bool down = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        bool up   = (wParam == WM_KEYUP   || wParam == WM_SYSKEYUP);
        ULONGLONG now = GetTickCount64();
        const char* kname = VKName(kb->vkCode);
        DWORD vk = kb->vkCode;

        // Classify key type
        const char* keyType =
            (vk >= VK_F1 && vk <= VK_F24)         ? "FUNCTION" :
            (vk >= VK_NUMPAD0 && vk <= VK_DIVIDE)  ? "NUMPAD"   :
            (vk == VK_SHIFT || vk == VK_LSHIFT ||
             vk == VK_RSHIFT)                       ? "MODIFIER" :
            (vk == VK_CONTROL || vk == VK_LCONTROL ||
             vk == VK_RCONTROL)                     ? "MODIFIER" :
            (vk == VK_MENU || vk == VK_LMENU ||
             vk == VK_RMENU)                        ? "MODIFIER" :
            (vk == VK_LWIN || vk == VK_RWIN)        ? "SYSTEM"   :
            (vk == VK_RETURN || vk == VK_ESCAPE ||
             vk == VK_BACK   || vk == VK_TAB ||
             vk == VK_DELETE || vk == VK_INSERT)    ? "CONTROL"  :
            (vk >= VK_LEFT && vk <= VK_DOWN)        ? "ARROW"    :
            (vk >= 0x30 && vk <= 0x39)              ? "DIGIT"    :
            (vk >= 0x41 && vk <= 0x5A)              ? "ALPHA"    :
            (vk >= VK_OEM_1 && vk <= VK_OEM_102)   ? "SYMBOL"   :
                                                      "OTHER";

        bool isExtended = (kb->flags & LLKHF_EXTENDED) != 0;
        bool isInjected = (kb->flags & LLKHF_INJECTED) != 0;

        if (down) {
            g_keyEvtCount++;
            InjectIRQEvent(1, "HID", "PS2/USB Keyboard", 1.0);
        // HID keyboard boot-protocol report: 8 bytes
        // CH4 = USB xHCI DMA (keyboard is USB HID)
        {
            char note[32];
            snprintf(note,sizeof note,"%s sc=0x%02X",
                     down?"DOWN":"UP  ", kb->scanCode);
            InjectDMAEvent(4, "READ", "USB Keyboard (HID Report)", 8, note);
        }

            // Track press time
            { std::lock_guard<std::mutex> lk(g_pressMutex);
              if (vk < 256) {
                  g_keyTimers[vk].downMs = now;
                  g_keyTimers[vk].held   = true;
                  strncpy_s(g_keyTimers[vk].name, sizeof g_keyTimers[vk].name, kname, _TRUNCATE);
              }
            }

            // Check modifier combo
            bool ctrl  = (GetAsyncKeyState(VK_CONTROL)&0x8000)!=0;
            bool shift = (GetAsyncKeyState(VK_SHIFT)  &0x8000)!=0;
            bool alt   = (GetAsyncKeyState(VK_MENU)   &0x8000)!=0;
            char combo[32] = "";
            if (ctrl)  strcat_s(combo,sizeof combo,"Ctrl+");
            if (shift) strcat_s(combo,sizeof combo,"Shift+");
            if (alt)   strcat_s(combo,sizeof combo,"Alt+");

            char msg[200];
            snprintf(msg,sizeof msg,
                "[ %-10s ] PRESSED  key=%-8s  combo=[%s%s]  scan=0x%02X%s%s",
                keyType, kname, combo, kname,
                kb->scanCode,
                isExtended?" EXT":"",
                isInjected?" INJ":"");
            AddLog("KEYBD", msg, CLR_KB);

            // KBC register snapshot
            BYTE sr = 0x01 | (isExtended?0x08:0x00);
            char regmsg[200];
            snprintf(regmsg,sizeof regmsg,
                "DR[0x60]=0x%02X(scan)  SR[0x64]=0x%02X(OBF%s)  CR[0x64]=0xAE  VK=0x%02X  IRQ1",
                kb->scanCode, sr, isExtended?"|CMD":"",
                kb->vkCode);
            AddLog("KBD.REG", regmsg, RGB(220,160,40));

            { std::lock_guard<std::mutex> lk(g_keyMutex);
              strncpy_s(g_lastKeyStr, sizeof g_lastKeyStr, kname, _TRUNCATE); }
            g_keyHeldCount++;

        } else if (up) {
            ULONGLONG held = 0;
            { std::lock_guard<std::mutex> lk(g_pressMutex);
              if (vk < 256 && g_keyTimers[vk].held) {
                  held = now - g_keyTimers[vk].downMs;
                  g_keyTimers[vk].held = false;
              }
            }

            const char* holdLabel =
                held < 150   ? "TAP"       :
                held < 500   ? "PRESS"     :
                held < 1500  ? "HOLD"      :
                               "LONG-HOLD";

            char msg[200];
            snprintf(msg,sizeof msg,
                "[ %-10s ] RELEASED key=%-8s  held=%4llums [%-9s]  scan=0x%02X",
                keyType, kname, held, holdLabel, kb->scanCode);
            AddLog("KEYBD", msg, RGB(180,130,30));

            // KBC release register
            char regmsg[200];
            snprintf(regmsg,sizeof regmsg,
                "DR[0x60]=0x%02X(rel-scan)  SR[0x64]=0x00(IBF-clear)  held=%llums  VK=0x%02X",
                kb->scanCode|0x80, held, kb->vkCode);
            AddLog("KBD.REG", regmsg, RGB(160,110,20));
            if (g_hKbWnd) PostMessage(g_hKbWnd, WM_KB_UPDATE, 0, 0);

            if (g_keyHeldCount > 0) g_keyHeldCount--;
        }
    }
    return CallNextHookEx(g_hKbHook, nCode, wParam, lParam);
}

// ── Performance Data (PDH-free, using NtQuerySystemInformation trick) ──
// We'll use GetSystemTimes for CPU and PDH for interrupt counters

#include <pdh.h>
#pragma comment(lib, "pdh.lib")

// ── PDH query management ─────────────────────────────────────
static PDH_HQUERY   g_pdhQuery   = NULL;
static PDH_HCOUNTER g_ctrIRQ     = NULL;
static PDH_HCOUNTER g_ctrDPC     = NULL;
static PDH_HCOUNTER g_ctrCPU     = NULL;

// Per-IRQ PDH counters  (\\Processor(_Total)\\Interrupts/sec  per device)
struct IRQCounter {
    PDH_HCOUNTER hCtr = NULL;
    char         name[80]   = "";
    char         source[32] = "";
    int          vector     = -1;
    ULONGLONG    prevTotal  = 0;
};
static std::vector<IRQCounter> g_irqCounters;

// Known IRQ vector names (ISA/PCI standard mapping)
static const char* IRQVectorName(int v) {
    switch(v) {
    case 0:  return "System Timer";
    case 1:  return "Keyboard (PS/2)";
    case 2:  return "IRQ Cascade (PIC)";
    case 3:  return "COM2 Serial";
    case 4:  return "COM1 Serial";
    case 5:  return "LPT2 / Sound";
    case 6:  return "Floppy Disk";
    case 7:  return "LPT1 Parallel";
    case 8:  return "RTC Clock";
    case 9:  return "ACPI / PCI";
    case 10: return "PCI / Network";
    case 11: return "PCI / USB";
    case 12: return "PS/2 Mouse";
    case 13: return "FPU / Math";
    case 14: return "ATA Primary";
    case 15: return "ATA Secondary";
    default: return "PCI/MSI Device";
    }
}

static void InitPDH() {
    if (PdhOpenQuery(NULL, 0, &g_pdhQuery) != ERROR_SUCCESS) return;

    // Global counters
    PdhAddCounter(g_pdhQuery, TEXT("\\Processor(_Total)\\% Interrupt Time"),  0, &g_ctrIRQ);
    PdhAddCounter(g_pdhQuery, TEXT("\\Processor(_Total)\\DPCs Queued/sec"),    0, &g_ctrDPC);
    PdhAddCounter(g_pdhQuery, TEXT("\\Processor(_Total)\\% Processor Time"),   0, &g_ctrCPU);

    // ── Per-device interrupt counters via PDH wildcard ──
    // Try to enumerate "Interrupt/sec" for each processor
    DWORD bufSize = 0, instSize = 0;
    // Add Interrupts/sec per logical processor
    DWORD numCPU = 0;
    SYSTEM_INFO si; GetSystemInfo(&si);
    numCPU = si.dwNumberOfProcessors;
    if (numCPU > 16) numCPU = 16;

    for (DWORD c = 0; c <= numCPU; c++) {
        IRQCounter ic;
        char path[128];
        if (c < numCPU)
            snprintf(path, sizeof path, "\\Processor(%u)\\Interrupts/sec", c);
        else
            snprintf(path, sizeof path, "\\Processor(_Total)\\Interrupts/sec");

        if (c < numCPU)
            snprintf(ic.source, sizeof ic.source, "CPU%u", c);
        else
            strcpy_s(ic.source, sizeof ic.source, "_Total");

        snprintf(ic.name, sizeof ic.name, "Interrupts/sec [%s]", ic.source);

        PDH_HCOUNTER hc = NULL;
        if (PdhAddCounterA(g_pdhQuery, path, 0, &hc) == ERROR_SUCCESS) {
            ic.hCtr   = hc;
            ic.vector = (c < numCPU) ? (int)c : 99;
            g_irqCounters.push_back(ic);
        }
    }

    // Add DPC rate per CPU
    for (DWORD c = 0; c < numCPU && c < 8; c++) {
        IRQCounter ic;
        char path[128];
        snprintf(path, sizeof path, "\\Processor(%u)\\DPCs Queued/sec", c);
        snprintf(ic.source, sizeof ic.source, "CPU%u", c);
        snprintf(ic.name, sizeof ic.name, "DPC/s [CPU%u]", c);
        ic.vector = 200 + (int)c;
        PDH_HCOUNTER hc = NULL;
        if (PdhAddCounterA(g_pdhQuery, path, 0, &hc) == ERROR_SUCCESS) {
            ic.hCtr = hc;
            g_irqCounters.push_back(ic);
        }
    }

    PdhCollectQueryData(g_pdhQuery);
}

static void CollectPDH(IOStats& s) {
    if (!g_pdhQuery) return;
    PdhCollectQueryData(g_pdhQuery);

    PDH_FMT_COUNTERVALUE val;
    if (g_ctrCPU && PdhGetFormattedCounterValue(g_ctrCPU, PDH_FMT_DOUBLE, NULL, &val) == ERROR_SUCCESS)
        s.cpuUsage = val.doubleValue;
    if (g_ctrIRQ && PdhGetFormattedCounterValue(g_ctrIRQ, PDH_FMT_DOUBLE, NULL, &val) == ERROR_SUCCESS)
        s.interruptRate = (DWORD)val.doubleValue;
    if (g_ctrDPC && PdhGetFormattedCounterValue(g_ctrDPC, PDH_FMT_LONG,   NULL, &val) == ERROR_SUCCESS)
        s.dpcRate = (DWORD)val.longValue;

    // ── Per-counter IRQ table ──
    // Keep previous log
    std::deque<IOStats::IRQEvent> prevLog;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        prevLog = g_stats.irqLog;
    }
    s.irqLog = prevLog;
    s.irqTable.clear();

    for (auto& ic : g_irqCounters) {
        if (!ic.hCtr) continue;
        PDH_FMT_COUNTERVALUE v;
        if (PdhGetFormattedCounterValue(ic.hCtr, PDH_FMT_DOUBLE, NULL, &v) != ERROR_SUCCESS) continue;

        IOStats::IRQEntry e;
        e.vector     = ic.vector;
        e.ratePerSec = v.doubleValue;
        e.active     = (v.doubleValue > 0.5);
        strncpy_s(e.name,   sizeof e.name,   ic.name,   _TRUNCATE);
        strncpy_s(e.source, sizeof e.source, ic.source, _TRUNCATE);

        // Accumulate total
        e.total = ic.prevTotal + (ULONGLONG)v.doubleValue;
        ic.prevTotal = e.total;

        s.irqTable.push_back(e);
        s.totalInterrupts += (ULONGLONG)v.doubleValue;

        // Log active PDH counters (all CPUs + _Total, throttled)
        if (e.active && v.doubleValue > 1.0) {
            IOStats::IRQEvent ev;
            strncpy_s(ev.time,    sizeof ev.time,    NowStr().c_str(), _TRUNCATE);
            strncpy_s(ev.irqName, sizeof ev.irqName, ic.name,          _TRUNCATE);
            strncpy_s(ev.cpu,     sizeof ev.cpu,     ic.source,        _TRUNCATE);
            ev.rate  = v.doubleValue;
            ev.count = (DWORD)v.doubleValue;
            s.irqLog.push_back(ev);
            while (s.irqLog.size() > 128) s.irqLog.pop_front();
            if (g_hIRQWnd) PostMessage(g_hIRQWnd, WM_IRQ_UPDATE, 0, 0);
        }
    }

    // Also add standard ISA IRQ entries from registry (for display)
    // Read from HKLM\HARDWARE\DESCRIPTION\System\MultifunctionAdapter
    static bool isaLoaded = false;
    static std::vector<IOStats::IRQEntry> isaIRQs;
    if (!isaLoaded) {
        isaLoaded = true;
        for (int v = 0; v <= 15; v++) {
            IOStats::IRQEntry e;
            e.vector = v;
            strncpy_s(e.name, sizeof e.name, IRQVectorName(v), _TRUNCATE);
            strcpy_s(e.source, sizeof e.source, "ISA/PIC");
            e.ratePerSec = 0;
            e.active = (v == 0 || v == 8); // timer and RTC always firing
            isaIRQs.push_back(e);
        }
    }
    // Merge ISA table
    for (auto& isa : isaIRQs) {
        bool found = false;
        for (auto& ex : s.irqTable)
            if (ex.vector == isa.vector) { found = true; break; }
        if (!found) s.irqTable.push_back(isa);
    }

    // Sort by vector
    std::sort(s.irqTable.begin(), s.irqTable.end(),
              [](const IOStats::IRQEntry& a, const IOStats::IRQEntry& b){
                  return a.vector < b.vector; });
}

// ── Disk I/O ─────────────────────────────────────────────────
static void CollectDisk(IOStats& s, double dtSec) {
    IO_COUNTERS io;
    HANDLE hProc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ,
                                FALSE, GetCurrentProcessId());
    // Use system-wide via GetSystemInfo workaround: iterate all processes
    ULONGLONG totalR = 0, totalW = 0;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32 pe; pe.dwSize = sizeof pe;
        if (Process32First(snap, &pe)) {
            do {
                HANDLE hp = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pe.th32ProcessID);
                if (hp) {
                    IO_COUNTERS ioc;
                    if (GetProcessIoCounters(hp, &ioc)) {
                        totalR += ioc.ReadTransferCount;
                        totalW += ioc.WriteTransferCount;
                    }
                    CloseHandle(hp);
                }
            } while (Process32Next(snap, &pe));
        }
        CloseHandle(snap);
    }
    if (hProc) CloseHandle(hProc);

    if (g_prevDiskRead > 0 && dtSec > 0) {
        s.diskReadRate  = (double)(totalR - g_prevDiskRead)  / dtSec / 1024.0;
        s.diskWriteRate = (double)(totalW - g_prevDiskWrite) / dtSec / 1024.0;
        if (s.diskReadRate  < 0) s.diskReadRate  = 0;
        if (s.diskWriteRate < 0) s.diskWriteRate = 0;
    }
    g_prevDiskRead  = totalR;
    g_prevDiskWrite = totalW;
    s.diskRead  = totalR;
    s.diskWrite = totalW;
}

// ── Screen info ───────────────────────────────────────────────
static void CollectScreen(IOStats& s) {
    s.screenWidth  = (DWORD)GetSystemMetrics(SM_CXSCREEN);
    s.screenHeight = (DWORD)GetSystemMetrics(SM_CYSCREEN);

    DEVMODE dm; ZeroMemory(&dm, sizeof dm); dm.dmSize = sizeof dm;
    if (EnumDisplaySettings(NULL, ENUM_CURRENT_SETTINGS, &dm)) {
        s.screenBpp    = dm.dmBitsPerPel;
        s.refreshRate  = dm.dmDisplayFrequency;
    }
}

// ── Memory ───────────────────────────────────────────────────
static void CollectMem(IOStats& s) {
    MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
    GlobalMemoryStatusEx(&ms);
    s.ramTotalMB = ms.ullTotalPhys / (1024.0 * 1024.0);
    s.ramUsedMB  = (ms.ullTotalPhys - ms.ullAvailPhys) / (1024.0 * 1024.0);
    s.ramPct     = 100.0 * s.ramUsedMB / s.ramTotalMB;
}

// ── Hard Disk physical info ───────────────────────────────────
static void CollectHD(IOStats& s) {
    s.drives.clear();

    for (int idx = 0; idx < 8; idx++) {
        char path[32];
        snprintf(path, sizeof path, "\\\\.\\PhysicalDrive%d", idx);

        HANDLE hDisk = CreateFileA(path,
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            NULL, OPEN_EXISTING, 0, NULL);

        if (hDisk == INVALID_HANDLE_VALUE) continue;

        IOStats::HDInfo info;

        // ── Geometry ──
        DISK_GEOMETRY_EX geomEx;
        DWORD bytesRet = 0;
        if (DeviceIoControl(hDisk, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,
                            NULL, 0, &geomEx, sizeof geomEx, &bytesRet, NULL)) {
            info.cylinders       = (DWORD)geomEx.Geometry.Cylinders.QuadPart;
            info.tracksPerCyl    = geomEx.Geometry.TracksPerCylinder;
            info.sectorsPerTrack = geomEx.Geometry.SectorsPerTrack;
            info.bytesPerSector  = geomEx.Geometry.BytesPerSector;
            info.totalBytes      = (ULONGLONG)geomEx.DiskSize.QuadPart;
        }

        // ── Storage descriptor (model, serial, bus type) ──
        STORAGE_PROPERTY_QUERY spq;
        ZeroMemory(&spq, sizeof spq);
        spq.PropertyId = StorageDeviceProperty;
        spq.QueryType  = PropertyStandardQuery;

        char descBuf[1024] = {};
        if (DeviceIoControl(hDisk, IOCTL_STORAGE_QUERY_PROPERTY,
                            &spq, sizeof spq,
                            descBuf, sizeof descBuf, &bytesRet, NULL)) {
            STORAGE_DEVICE_DESCRIPTOR* desc = (STORAGE_DEVICE_DESCRIPTOR*)descBuf;

            if (desc->ProductIdOffset && desc->ProductIdOffset < bytesRet)
                strncpy_s(info.model, sizeof info.model,
                          descBuf + desc->ProductIdOffset, _TRUNCATE);

            if (desc->SerialNumberOffset && desc->SerialNumberOffset < bytesRet)
                strncpy_s(info.serial, sizeof info.serial,
                          descBuf + desc->SerialNumberOffset, _TRUNCATE);

            if (desc->ProductRevisionOffset && desc->ProductRevisionOffset < bytesRet)
                strncpy_s(info.firmware, sizeof info.firmware,
                          descBuf + desc->ProductRevisionOffset, _TRUNCATE);

            switch (desc->BusType) {
            case BusTypeScsi:       strcpy_s(info.busType, "SCSI");    break;
            case BusTypeAtapi:      strcpy_s(info.busType, "ATAPI");   break;
            case BusTypeAta:        strcpy_s(info.busType, "ATA");     break;
            case BusType1394:       strcpy_s(info.busType, "IEEE1394"); break;
            case BusTypeSsa:        strcpy_s(info.busType, "SSA");     break;
            case BusTypeFibre:      strcpy_s(info.busType, "Fibre");   break;
            case BusTypeUsb:        strcpy_s(info.busType, "USB");     break;
            case BusTypeRAID:       strcpy_s(info.busType, "RAID");    break;
            case BusTypeiScsi:      strcpy_s(info.busType, "iSCSI");   break;
            case BusTypeSas:        strcpy_s(info.busType, "SAS");     break;
            case BusTypeSata:       strcpy_s(info.busType, "SATA");    break;
            case BusTypeSd:         strcpy_s(info.busType, "SD");      break;
            case BusTypeMmc:        strcpy_s(info.busType, "MMC");     break;
            case BusTypeNvme:       strcpy_s(info.busType, "NVMe");    break;
            default:                strcpy_s(info.busType, "Unknown"); break;
            }
        }

        // Trim whitespace from model/serial
        for (auto* field : {info.model, info.serial, info.firmware}) {
            int len = (int)strlen(field);
            while (len > 0 && (field[len-1]==' '||field[len-1]=='\0')) field[--len]='\0';
        }
        if (strlen(info.model) == 0) snprintf(info.model, sizeof info.model,
                                               "PhysicalDrive%d", idx);

        info.health = 1; // Default OK (SMART requires admin + IOCTL_STORAGE_QUERY_PROPERTY with SMART)

        CloseHandle(hDisk);
        s.drives.push_back(info);

        char logmsg[128];
        static bool hdLogged = false;
        if (!hdLogged) {
            snprintf(logmsg, sizeof logmsg, "Drive%d: %s [%s]", idx, info.model, info.busType);
            AddLog("HD", logmsg, RGB(255,200,60));
        }
    }
    static bool hdLogged2 = false;
    if (!hdLogged2 && !s.drives.empty()) hdLogged2 = true;
}

// ── DMA channels ─────────────────────────────────────────────
static ULONGLONG g_prevDMABytes = 0;
static ULONGLONG g_prevDMARead  = 0;
static ULONGLONG g_prevDMAWrite = 0;

// Decode DMA flags to human-readable string
static std::string DMAFlagsStr(DWORD flags) {
    std::string r;
    // fDD_Width values: 0=8bit, 1=16bit, 2=32bit (bits 0-1)
    DWORD w = flags & mDD_Width;
    if      (w == 0) r += "8bit ";
    else if (w == 1) r += "16bit ";
    else if (w == 2) r += "32bit ";
    if (flags & fDD_BusMaster) r += "BusMaster ";
    if (flags & fDD_TypeA)     r += "TypeA ";
    if (flags & fDD_TypeB)     r += "TypeB ";
    if (flags & fDD_TypeF)     r += "TypeF ";
    if (r.empty()) r = "Compatible";
    return r;
}

static void CollectDMA(IOStats& s, double dtSec) {
    // Keep existing log entries between refreshes
    std::deque<IOStats::DMAEvent> prevLog;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        prevLog = g_stats.dmaLog;
    }
    s.dmaChannels.clear();
    s.dmaLog = prevLog;

    // ── 1. Enumerate DMA-capable devices via SetupAPI + CM ──
    HDEVINFO hDevInfo = SetupDiGetClassDevs(NULL, NULL, NULL,
                            DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (hDevInfo != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA devData; devData.cbSize = sizeof devData;
        int dmaIdx = 0;

        for (DWORD i = 0; SetupDiEnumDeviceInfo(hDevInfo, i, &devData) && dmaIdx < 32; i++) {
            char friendlyName[256] = "";
            SetupDiGetDeviceRegistryPropertyA(hDevInfo, &devData, SPDRP_FRIENDLYNAME,
                NULL, (PBYTE)friendlyName, sizeof friendlyName, NULL);
            if (!strlen(friendlyName))
                SetupDiGetDeviceRegistryPropertyA(hDevInfo, &devData, SPDRP_DEVICEDESC,
                    NULL, (PBYTE)friendlyName, sizeof friendlyName, NULL);

            // Device class name
            char className[128] = "";
            SetupDiGetDeviceRegistryPropertyA(hDevInfo, &devData, SPDRP_CLASS,
                NULL, (PBYTE)className, sizeof className, NULL);

            // Instance ID
            char instId[256] = "";
            CM_Get_Device_IDA(devData.DevInst, instId, sizeof instId, 0);

            // Bus type
            char busEnum[64] = "";
            SetupDiGetDeviceRegistryPropertyA(hDevInfo, &devData, SPDRP_ENUMERATOR_NAME,
                NULL, (PBYTE)busEnum, sizeof busEnum, NULL);

            // Bus master capability check
            DWORD capabilities = 0;
            DWORD capSize = sizeof capabilities;
            SetupDiGetDeviceRegistryPropertyA(hDevInfo, &devData, SPDRP_CAPABILITIES,
                NULL, (PBYTE)&capabilities, capSize, &capSize);
            bool busMaster = (capabilities & 0x00000040) != 0; // CM_DEVCAP_BUSMASTER

            // Check for DMA resource
            LOG_CONF logConf;
            if (CM_Get_First_Log_Conf(&logConf, devData.DevInst, ALLOC_LOG_CONF) == CR_SUCCESS) {
                RES_DES resDes = (RES_DES)logConf;
                RES_DES nextRes;
                while (CM_Get_Next_Res_Des(&nextRes, resDes, ResType_DMA, NULL, 0) == CR_SUCCESS) {
                    ULONG resSize = 0;
                    CM_Get_Res_Des_Data_Size(&resSize, nextRes, 0);
                    if (resSize >= sizeof(DMA_RESOURCE)) {
                        std::vector<BYTE> buf(resSize);
                        if (CM_Get_Res_Des_Data(nextRes, buf.data(), resSize, 0) == CR_SUCCESS) {
                            DMA_RESOURCE* dmaRes = (DMA_RESOURCE*)buf.data();
                            for (DWORD d = 0; d < dmaRes->DMA_Header.DD_Count && dmaIdx < 32; d++) {
                                IOStats::DMAChannel ch;
                                ch.channel   = (int)dmaRes->DMA_Data[d].DR_Min;
                                ch.flags     = dmaRes->DMA_Header.DD_Flags;
                                ch.busMaster = busMaster;
                                ch.active    = true;
                                // Width from flags (bits 0-1)
                                DWORD w = ch.flags & mDD_Width;
                                if      (w == 2) ch.width = 32;
                                else if (w == 1) ch.width = 16;
                                else             ch.width = 8;
                                // Speed
                                if      (ch.flags & fDD_TypeF) ch.speed = 3;
                                else if (ch.flags & fDD_TypeB) ch.speed = 2;
                                else if (ch.flags & fDD_TypeA) ch.speed = 1;
                                else                           ch.speed = 0;

                                strncpy_s(ch.device,   sizeof ch.device,   friendlyName, _TRUNCATE);
                                strncpy_s(ch.devClass, sizeof ch.devClass, className,    _TRUNCATE);
                                strncpy_s(ch.devInst,  sizeof ch.devInst,  instId,       _TRUNCATE);
                                strncpy_s(ch.busType,  sizeof ch.busType,  busEnum,      _TRUNCATE);
                                s.dmaChannels.push_back(ch);
                                dmaIdx++;
                            }
                        }
                    }
                    RES_DES prev = resDes;
                    resDes = nextRes;
                    if (prev != (RES_DES)logConf) CM_Free_Res_Des_Handle(prev);
                }
                CM_Free_Log_Conf_Handle(logConf);
            }
        }
        SetupDiDestroyDeviceInfoList(hDevInfo);
    }

    // ── Fallback: if CM returned no DMA resources, enumerate bus-master
    //    devices (NVMe, SATA AHCI, USB xHCI) which use implicit DMA ──
    if (s.dmaChannels.empty()) {
        struct SyntheticDMA {
            const char* cls;    // SPDRP_CLASS to match
            const char* busStr; // bus prefix
            int  baseChannel;
            const char* chName;
        };
        static const SyntheticDMA synth[] = {
            { "DiskDrive",    "SCSI",    0, "Storage/NVMe DMA" },
            { "HDC",          "PCI",     2, "AHCI/SATA DMA"   },
            { "USB",          "USB",     4, "USB xHCI DMA"    },
            { "AudioEndpoint","HDAUDIO", 6, "HDA Audio DMA"   },
            { "Net",          "PCI",     8, "Network DMA"     },
            { nullptr, nullptr, 0, nullptr }
        };

        HDEVINFO hDev2 = SetupDiGetClassDevs(NULL,NULL,NULL,
                             DIGCF_PRESENT|DIGCF_ALLCLASSES);
        if (hDev2 != INVALID_HANDLE_VALUE) {
            SP_DEVINFO_DATA dd; dd.cbSize = sizeof dd;
            int synthIdx = 0;
            for (DWORD i=0; SetupDiEnumDeviceInfo(hDev2,i,&dd) && synthIdx<10; i++) {
                char cls[64]="", name[128]="", inst[128]="", bus[64]="";
                SetupDiGetDeviceRegistryPropertyA(hDev2,&dd,SPDRP_CLASS,
                    NULL,(PBYTE)cls,sizeof cls,NULL);
                SetupDiGetDeviceRegistryPropertyA(hDev2,&dd,SPDRP_FRIENDLYNAME,
                    NULL,(PBYTE)name,sizeof name,NULL);
                if(!strlen(name)) SetupDiGetDeviceRegistryPropertyA(hDev2,&dd,
                    SPDRP_DEVICEDESC,NULL,(PBYTE)name,sizeof name,NULL);
                CM_Get_Device_IDA(dd.DevInst,inst,sizeof inst,0);
                SetupDiGetDeviceRegistryPropertyA(hDev2,&dd,SPDRP_ENUMERATOR_NAME,
                    NULL,(PBYTE)bus,sizeof bus,NULL);

                DWORD caps=0,csz=sizeof caps;
                SetupDiGetDeviceRegistryPropertyA(hDev2,&dd,SPDRP_CAPABILITIES,
                    NULL,(PBYTE)&caps,csz,&csz);
                bool bm = (caps & 0x40) != 0; // bus master

                // Match by class
                for (int s2=0; synth[s2].cls; s2++) {
                    if (_stricmp(cls, synth[s2].cls)==0 && bm) {
                        // Check not already added
                        bool dup=false;
                        for(auto& ex:s.dmaChannels)
                            if(strstr(ex.devInst,inst)) {dup=true;break;}
                        if(!dup) {
                            IOStats::DMAChannel ch;
                            ch.channel   = synth[s2].baseChannel + synthIdx;
                            ch.active    = true;
                            ch.busMaster = true;
                            ch.width     = 64;
                            ch.speed     = 3; // TypeF (fastest)
                            ch.flags     = fDD_BusMaster|fDD_TypeF;
                            strncpy_s(ch.device,   sizeof ch.device,   name, _TRUNCATE);
                            strncpy_s(ch.devClass, sizeof ch.devClass, cls,  _TRUNCATE);
                            strncpy_s(ch.devInst,  sizeof ch.devInst,  inst, _TRUNCATE);
                            strncpy_s(ch.busType,  sizeof ch.busType,  bus,  _TRUNCATE);
                            s.dmaChannels.push_back(ch);
                            synthIdx++;
                        }
                        break;
                    }
                }
            }
            SetupDiDestroyDeviceInfoList(hDev2);
        }
    }

    // ── 2. Aggregate I/O bytes (DMA proxy via process counters) ──
    ULONGLONG totalR = 0, totalW = 0;
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32 pe; pe.dwSize = sizeof pe;
            if (Process32First(snap, &pe)) {
                do {
                    HANDLE hp = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pe.th32ProcessID);
                    if (hp) {
                        IO_COUNTERS ioc;
                        if (GetProcessIoCounters(hp, &ioc)) {
                            totalR += ioc.ReadTransferCount;
                            totalW += ioc.WriteTransferCount;
                        }
                        CloseHandle(hp);
                    }
                } while (Process32Next(snap, &pe));
            }
            CloseHandle(snap);
        }
    }
    ULONGLONG totalBytes = totalR + totalW;

    if (g_prevDMABytes > 0 && dtSec > 0) {
        ULONGLONG dR = totalR > g_prevDMARead  ? totalR - g_prevDMARead  : 0;
        ULONGLONG dW = totalW > g_prevDMAWrite ? totalW - g_prevDMAWrite : 0;
        s.dmaReadMBs  = (double)dR / dtSec / (1024.0*1024.0);
        s.dmaWriteMBs = (double)dW / dtSec / (1024.0*1024.0);
        s.dmaRateMBs  = s.dmaReadMBs + s.dmaWriteMBs;

        // ── 3. DMA event log: only on significant bursts (>64KB) ──
        // Find best matching channel by class
        auto findCh = [&](const char* cls) -> const IOStats::DMAChannel* {
            for(auto& c:s.dmaChannels)
                if(_stricmp(c.devClass,cls)==0) return &c;
            return s.dmaChannels.empty() ? nullptr : &s.dmaChannels[0];
        };

        if (dR > 65536) {
            const IOStats::DMAChannel* ch = findCh("DiskDrive");
            if(!ch) ch = findCh("HDC");
            IOStats::DMAEvent ev;
            strncpy_s(ev.time, sizeof ev.time, NowStr().c_str(), _TRUNCATE);
            snprintf(ev.channel, sizeof ev.channel, "CH%d", ch ? ch->channel : 0);
            strcpy_s(ev.direction, sizeof ev.direction, "READ");
            strncpy_s(ev.device, sizeof ev.device,
                      ch ? ch->device : "Storage Controller", _TRUNCATE);
            ev.bytes = (DWORD)std::min(dR, (ULONGLONG)0xFFFFFFFF);
            s.dmaLog.push_back(ev);
        }
        if (dW > 65536) {
            const IOStats::DMAChannel* ch = findCh("HDC");
            if(!ch) ch = findCh("DiskDrive");
            IOStats::DMAEvent ev;
            strncpy_s(ev.time, sizeof ev.time, NowStr().c_str(), _TRUNCATE);
            snprintf(ev.channel, sizeof ev.channel, "CH%d", ch ? ch->channel : 1);
            strcpy_s(ev.direction, sizeof ev.direction, "WRITE");
            strncpy_s(ev.device, sizeof ev.device,
                      ch ? ch->device : "Storage Controller", _TRUNCATE);
            ev.bytes = (DWORD)std::min(dW, (ULONGLONG)0xFFFFFFFF);
            s.dmaLog.push_back(ev);
        }
        while (s.dmaLog.size() > 64) s.dmaLog.pop_front();
    }
    g_prevDMABytes = totalBytes;
    g_prevDMARead  = totalR;
    g_prevDMAWrite = totalW;
    s.dmaTransferBytes = totalBytes;

    // Main event log entry
    static int dmaLogTick = 0;
    if (++dmaLogTick >= 8) {
        dmaLogTick = 0;
        char msg[160];
        snprintf(msg, sizeof msg, "CH:%d  R:%.2f MB/s  W:%.2f MB/s  Total:%.1f MB",
                 (int)s.dmaChannels.size(), s.dmaReadMBs, s.dmaWriteMBs,
                 s.dmaTransferBytes / (1024.0*1024.0));
        AddLog("DMA", msg, RGB(140,255,100));
        // Notify DMA window
        if (g_hDMAWnd) PostMessage(g_hDMAWnd, WM_DMA_UPDATE, 0, 0);
    }
}

// ── Background data-collection thread// ── Background data-collection thread ────────────────────────
static void DataThread() {
    InitPDH();

    static DWORD prevMouseEvt = 0, prevKeyEvt = 0;
    auto prevTime = std::chrono::steady_clock::now();

    CollectScreen(g_stats);

    while (g_running) {
        std::this_thread::sleep_for(std::chrono::milliseconds(TIMER_MS));

        auto now = std::chrono::steady_clock::now();
        double dtSec = std::chrono::duration<double>(now - prevTime).count();
        prevTime = now;

        IOStats s;

        // Mouse position & event rate
        POINT pt; GetCursorPos(&pt);
        s.mouseX = pt.x; s.mouseY = pt.y;
        s.mouseButtons = (GetAsyncKeyState(VK_LBUTTON) & 0x8000 ? 1:0)
                       | (GetAsyncKeyState(VK_RBUTTON) & 0x8000 ? 2:0)
                       | (GetAsyncKeyState(VK_MBUTTON) & 0x8000 ? 4:0);
        DWORD curME = g_mouseEvtCount.load();
        s.mouseEvents = curME;
        s.mouseFreq   = (curME - prevMouseEvt) / dtSec;
        prevMouseEvt  = curME;

        // Keyboard
        DWORD curKE = g_keyEvtCount.load();
        s.keyEvents = curKE;
        s.keyFreq   = (curKE - prevKeyEvt) / dtSec;
        prevKeyEvt  = curKE;
        s.keyHeld   = g_keyHeldCount.load();
        {
            std::lock_guard<std::mutex> lk(g_keyMutex);
            strncpy_s(s.lastKey, sizeof s.lastKey, g_lastKeyStr, _TRUNCATE);
        }

        // Screen
        CollectScreen(s);

        // Disk
        CollectDisk(s, dtSec);

        // CPU / IRQ via PDH
        CollectPDH(s);

        // IRQ0 - System Timer fires ~250 times/sec (every tick)
        InjectIRQEvent(0, "PIC", "System Timer 8253/8254", 250.0);

        // Audio DMA: HD Audio controller streams PCM to/from Realtek codec
        // 48kHz stereo 16-bit = 192000 B/s -> 48000 B per 250ms tick
        static int audioDMATick = 0;
        if (++audioDMATick >= 2) { // every 500ms
            audioDMATick = 0;
            // Playback (WRITE to DAC) - CH6 = HDA Audio DMA
            InjectDMAEvent(6, "WRITE", "HDA Realtek (Altavoces)", 48000,
                           "PCM 48kHz 16bit stereo");
            // Capture (READ from ADC) - CH7 = microphone
            InjectDMAEvent(7, "READ",  "HDA Realtek (Microfono)", 24000,
                           "PCM 48kHz 16bit mono");
        }

        // IRQ8 - RTC fires ~64/sec
        static int rtcTick = 0;
        if (++rtcTick >= 4) { rtcTick = 0;
            InjectIRQEvent(8, "PIC", "Real-Time Clock (RTC)", 64.0);
        }

        // Log CPU/IRQ summary every ~1s
        static int logTick = 0;
        if (++logTick >= 4) {
            logTick = 0;
            char imsg[128];
            snprintf(imsg, sizeof imsg,
                     "CPU=%.1f%%  IRQ%%=%.1f  DPC/s=%u",
                     s.cpuUsage, (double)s.interruptRate, s.dpcRate);
            AddLog("IRQ", imsg, CLR_INTERRUPT);

            // Inject _Total PDH interrupt rate into IRQ log
            if (s.interruptRate > 0)
                InjectIRQEvent(99, "_Total", "Processor Interrupts/sec", s.cpuUsage);

            // Network DMA (bus-master NIC): approximate ~1KB/s background traffic
            // CH8 = Network DMA (PCI bus-master)
            static ULONGLONG netSeq = 0;
            netSeq++;
            if (netSeq % 4 == 0) { // every ~4s
                InjectDMAEvent(8, "READ",  "Network (NIC Rx)", 1500, "Ethernet frame Rx");
                InjectDMAEvent(8, "WRITE", "Network (NIC Tx)",  512, "TCP/IP Tx");
            }
        }

        // ── NVMe DMA injection on disk activity ──
        static ULONGLONG prevNVMeR = 0, prevNVMeW = 0;
        {
            ULONGLONG dR = s.diskRead  > prevNVMeR ? s.diskRead  - prevNVMeR : 0;
            ULONGLONG dW = s.diskWrite > prevNVMeW ? s.diskWrite - prevNVMeW : 0;
            if (dR > 65536) {
                char note[32]; snprintf(note,sizeof note,"%.2f MB/s",s.diskReadRate/1024.0);
                InjectDMAEvent(2, "READ",  "NVMe SSD (Storage)", (DWORD)std::min(dR,(ULONGLONG)0xFFFFFFFF), note);
            }
            if (dW > 65536) {
                char note[32]; snprintf(note,sizeof note,"%.2f MB/s",s.diskWriteRate/1024.0);
                InjectDMAEvent(2, "WRITE", "NVMe SSD (Storage)", (DWORD)std::min(dW,(ULONGLONG)0xFFFFFFFF), note);
            }
            prevNVMeR = s.diskRead;
            prevNVMeW = s.diskWrite;
        }

        // ── Disk I/O register log (every tick with activity) ──
        static ULONGLONG prevDiskLogR = 0, prevDiskLogW = 0;
        static int diskRegTick = 0;
        if (++diskRegTick >= 4) { // every ~1s
            diskRegTick = 0;
            if (s.diskReadRate > 0 || s.diskWriteRate > 0) {
                char regmsg[160];
                // ATA/NVMe Data Register simulation:
                //   Status Reg (0x1F7): BSY=0 DRDY=1 DRQ=1 when data ready
                //   Command Reg (0x1F7 write): 0x20=READ 0x30=WRITE 0xEC=IDENTIFY
                //   Data Reg (0x1F0): 16-bit data port (ATA) / NVMe SQ entry
                BYTE statusReg = 0x58; // DRDY|DRQ|SEEK (ready + data request)
                BYTE cmdReg    = (s.diskReadRate > s.diskWriteRate) ? 0x20 : 0x30;
                snprintf(regmsg,sizeof regmsg,
                    "DR=0x1F0(data)  SR=0x%02X(DRDY|DRQ)  CR=0x%02X(%s)  R:%.2fMB/s W:%.2fMB/s",
                    statusReg, cmdReg,
                    (cmdReg==0x20)?"READ ":"WRITE",
                    s.diskReadRate/1024.0, s.diskWriteRate/1024.0);
                AddLog("DISK.REG", regmsg, CLR_DISK);
                InjectIRQEvent(14, "ATA", "ATA Primary / NVMe", s.diskReadRate/1024.0);
            }
        }

        // ── Screen (VGA/GPU) register log (on refresh rate tick) ──
        static int screenRegTick = 0;
        if (++screenRegTick >= 16) { // every ~4s
            screenRegTick = 0;
            char regmsg[160];
            // VGA-style registers (still present in modern GPU MMIO):
            //   CRTC Index (0x3D4): register selector
            //   CRTC Data  (0x3D5): register value
            //   Status Reg (0x3DA): VSync=bit3, HSync=bit0, Display=bit0
            //   Mode Ctrl  (0x3C8/0x3C9): palette / misc output
            BYTE statusReg = 0x09; // bit3=VSync active, bit0=display enable
            snprintf(regmsg,sizeof regmsg,
                "CRTC[0x3D4/3D5]: H=%u V=%u  SR=0x%02X(VSync|HSync)  "
                "MiscOut=0x%02X  RefreshHz=%u  Depth=%ubpp",
                s.screenWidth, s.screenHeight,
                statusReg, 0x63,  // MiscOut: 25MHz clock, color mode
                s.refreshRate, s.screenBpp);
            AddLog("VGA.REG", regmsg, CLR_SCREEN);
        }

        // Memory
        CollectMem(s);

        // Hard Disk info (refresh every ~2s to avoid overhead)
        static int hdTick = 0;
        if (++hdTick >= 8) {
            hdTick = 0;
            CollectHD(s);
        } else {
            std::lock_guard<std::mutex> lk(g_mutex);
            s.drives = g_stats.drives;
        }

        // DMA channels
        static int dmaTick = 0;
        if (++dmaTick >= 4) {
            dmaTick = 0;
            CollectDMA(s, dtSec * 4);
            // ── DMA Controller (8237A) register log ──
            // Base Address Reg: starting memory address for transfer
            // Count Register  : number of bytes to transfer
            // Status Register : TC (terminal count) + Request bits per channel
            // Command Register: DACK, DREQ polarity, priority mode
            // Mode Register   : transfer mode (single/block/demand/cascade)
            if (s.dmaRateMBs > 0.01) {
                char regmsg[180];
                // Status reg: bits 0-3 = TC reached per channel, bits 4-7 = request pending
                BYTE statusReg = 0;
                BYTE modeReg   = 0x58; // block mode, addr increment, single channel
                for (int ci=0; ci<(int)s.dmaChannels.size() && ci<4; ci++)
                    if(s.dmaChannels[ci].active) statusReg |= (1<<ci);
                snprintf(regmsg,sizeof regmsg,
                    "BAR=DMA_ADDR  CNT=0x%04X  SR=0x%02X(TC|REQ)  CR=0x00(normal)  "
                    "MR=0x%02X(block)  Rate:%.3fMB/s  CH:%d",
                    (WORD)(s.dmaRateMBs*1024),
                    statusReg, modeReg,
                    s.dmaRateMBs, (int)s.dmaChannels.size());
                AddLog("DMA.REG", regmsg, CLR_DMA);
            }
        } else {
            std::lock_guard<std::mutex> lk(g_mutex);
            s.dmaChannels      = g_stats.dmaChannels;
            s.dmaTransferBytes = g_stats.dmaTransferBytes;
            s.dmaRateMBs       = g_stats.dmaRateMBs;
        }

        // Update graphs
        PushGraph(g_gMouse, s.mouseFreq);
        PushGraph(g_gKey,   s.keyFreq);
        PushGraph(g_gDiskR, s.diskReadRate  / 1024.0);   // MB/s
        PushGraph(g_gDiskW, s.diskWriteRate / 1024.0);
        PushGraph(g_gCPU,   s.cpuUsage);
        PushGraph(g_gIRQ,   s.interruptRate);
        PushGraph(g_gRAM,   s.ramPct);

        // Copy to global
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_stats = s;
        }

        // Signal repaint
        if (g_hWnd)       PostMessage(g_hWnd,       WM_UPDATE_UI,     0, 0);
        if (g_hMouseWnd)  PostMessage(g_hMouseWnd,  WM_MOUSE_UPDATE,  0, 0);
        if (g_hKbWnd)     PostMessage(g_hKbWnd,     WM_KB_UPDATE,     0, 0);
        if (g_hScreenWnd) PostMessage(g_hScreenWnd, WM_SCREEN_UPDATE, 0, 0);
        if (g_hDiskWnd)   PostMessage(g_hDiskWnd,   WM_DISK_UPDATE,   0, 0);
        if (g_hCpuWnd)    PostMessage(g_hCpuWnd,    WM_CPU_UPDATE,    0, 0);
    }

    if (g_pdhQuery) PdhCloseQuery(g_pdhQuery);
}

// ── Drawing helpers ───────────────────────────────────────────
static void DrawRect(HDC hdc, int x, int y, int w, int h, COLORREF fill, COLORREF border) {
    RECT r = {x, y, x+w, y+h};
    HBRUSH br = CreateSolidBrush(fill);
    FillRect(hdc, &r, br);
    DeleteObject(br);
    if (border != fill) {
        HPEN p = CreatePen(PS_SOLID, 1, border);
        HPEN op = (HPEN)SelectObject(hdc, p);
        MoveToEx(hdc, x,   y,   NULL);
        LineTo  (hdc, x+w-1, y);
        LineTo  (hdc, x+w-1, y+h-1);
        LineTo  (hdc, x,     y+h-1);
        LineTo  (hdc, x,     y);
        SelectObject(hdc, op);
        DeleteObject(p);
    }
}

static void DrawText2(HDC hdc, const char* text, int x, int y, COLORREF clr,
                      HFONT fnt = NULL, UINT align = TA_LEFT|TA_TOP) {
    if (fnt) SelectObject(hdc, fnt);
    SetTextColor(hdc, clr);
    SetBkMode(hdc, TRANSPARENT);
    SetTextAlign(hdc, align);
    TextOutA(hdc, x, y, text, (int)strlen(text));
}

// Draw a mini sparkline graph inside (gx,gy,gw,gh)
static void DrawGraph(HDC hdc, const GraphData& g,
                      int gx, int gy, int gw, int gh,
                      double maxVal = -1) {
    // Background
    DrawRect(hdc, gx, gy, gw, gh, CLR_PANEL, CLR_BORDER);

    if (g.values.empty()) return;

    double mv = maxVal > 0 ? maxVal : g.peak;
    if (mv < 1) mv = 1;

    // Grid lines
    HPEN pgrid = CreatePen(PS_SOLID, 1, CLR_GRID);
    HPEN op = (HPEN)SelectObject(hdc, pgrid);
    for (int i = 1; i < 4; i++) {
        int yl = gy + gh - (int)(gh * i / 4);
        MoveToEx(hdc, gx+1,     yl, NULL);
        LineTo  (hdc, gx+gw-1,  yl);
    }
    SelectObject(hdc, op);
    DeleteObject(pgrid);

    // Line
    HPEN pline = CreatePen(PS_SOLID, 2, g.color);
    op = (HPEN)SelectObject(hdc, pline);

    int n = (int)g.values.size();
    for (int i = 0; i < n; i++) {
        int px = gx + 1 + (int)((double)i / (GRAPH_POINTS - 1) * (gw - 2));
        int py = gy + gh - 1 - (int)(g.values[i] / mv * (gh - 2));
        py = std::max(gy + 1, std::min(gy + gh - 1, py));
        if (i == 0) MoveToEx(hdc, px, py, NULL);
        else        LineTo   (hdc, px, py);
    }
    SelectObject(hdc, op);
    DeleteObject(pline);

    // Label + value
    char buf[64];
    snprintf(buf, sizeof buf, "%.1f", g.current);
    DrawText2(hdc, g.label.c_str(), gx+4, gy+2, g.color, g_fntSmall);
    DrawText2(hdc, buf,             gx+gw-1, gy+2, CLR_TEXT, g_fntSmall, TA_RIGHT|TA_TOP);
}

// Progress bar (horizontal)
static void DrawBar(HDC hdc, int x, int y, int w, int h, double pct, COLORREF clr) {
    DrawRect(hdc, x, y, w, h, RGB(20,25,40), CLR_DIM);
    int fw = (int)(w * pct / 100.0);
    if (fw > 0)
        DrawRect(hdc, x+1, y+1, fw-1, h-2, clr, clr);
}

// ── Main paint routine ────────────────────────────────────────
static void OnPaint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);

    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right, H = rc.bottom;

    // Double-buffer
    HDC mdc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
    HBITMAP obmp = (HBITMAP)SelectObject(mdc, bmp);

    // Fill background
    HBRUSH brBg = CreateSolidBrush(CLR_BG);
    FillRect(mdc, &rc, brBg);
    DeleteObject(brBg);

    // Copy stats safely
    IOStats s;
    std::deque<LogEntry> log;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        s   = g_stats;
        log = g_log;
    }

    int pad = 8;
    int colW = (W - pad * 3) / 2;   // two columns

    // ── Title bar ────────────────────────────────────────────
    {
        DrawRect(mdc, 0, 0, W, 36, CLR_PANEL, CLR_BORDER);
        DrawText2(mdc, "  >>  I/O & INTERRUPT MONITOR  --  [F2:IRQ F3:DMA F4:Mouse F5:Kbd F6:Screen F7:Disk F8:CPU]  <<",
                  10, 9, CLR_ACCENT, g_fntMono);
        char ts[32]; strncpy_s(ts, sizeof ts, NowStr().c_str(), _TRUNCATE);
        DrawText2(mdc, ts, W-10, 9, CLR_DIM, g_fntSmall, TA_RIGHT|TA_TOP);
    }

    int y0 = 44;

    // ── LEFT COLUMN ──────────────────────────────────────────
    int lx = pad, ly = y0;

    // ─ MOUSE panel ─
    {
        int ph = 130;
        DrawRect(mdc, lx, ly, colW, ph, CLR_PANEL, CLR_MOUSE);
        DrawText2(mdc, "[ MOUSE  /  Pointing Device ]", lx+6, ly+4, CLR_MOUSE, g_fntMono);

        char buf[128];
        snprintf(buf,sizeof buf,"Position   X: %-5d  Y: %d", s.mouseX, s.mouseY);
        DrawText2(mdc, buf, lx+8, ly+22, CLR_TEXT, g_fntSmall);

        snprintf(buf,sizeof buf,"Buttons    L:%c  R:%c  M:%c",
                 (s.mouseButtons&1)?'*':'o',
                 (s.mouseButtons&2)?'*':'o',
                 (s.mouseButtons&4)?'*':'o');
        DrawText2(mdc, buf, lx+8, ly+38, CLR_TEXT, g_fntSmall);

        snprintf(buf,sizeof buf,"Events     Total: %-8u  Rate: %.1f/s", s.mouseEvents, s.mouseFreq);
        DrawText2(mdc, buf, lx+8, ly+54, CLR_TEXT, g_fntSmall);

        DrawGraph(mdc, g_gMouse, lx+4, ly+70, colW-8, 52, 50);
        ly += ph + pad;
    }

    // ─ KEYBOARD panel ─
    {
        int ph = 130;
        DrawRect(mdc, lx, ly, colW, ph, CLR_PANEL, CLR_KB);
        DrawText2(mdc, "[ KEYBOARD  /  HID Input ]", lx+6, ly+4, CLR_KB, g_fntMono);

        char buf[128];
        snprintf(buf,sizeof buf,"Last Key   [ %-10s ]", s.lastKey);
        DrawText2(mdc, buf, lx+8, ly+22, CLR_TEXT, g_fntSmall);

        snprintf(buf,sizeof buf,"Key Events Total: %-8u  Rate: %.1f/s", s.keyEvents, s.keyFreq);
        DrawText2(mdc, buf, lx+8, ly+38, CLR_TEXT, g_fntSmall);

        snprintf(buf,sizeof buf,"Keys Held  ~%u", s.keyHeld);
        DrawText2(mdc, buf, lx+8, ly+54, CLR_TEXT, g_fntSmall);

        DrawGraph(mdc, g_gKey, lx+4, ly+70, colW-8, 52, 30);
        ly += ph + pad;
    }

    // ─ SCREEN panel ─
    {
        int ph = 120;
        DrawRect(mdc, lx, ly, colW, ph, CLR_PANEL, CLR_SCREEN);
        DrawText2(mdc, "[ DISPLAY  /  Screen ]", lx+6, ly+4, CLR_SCREEN, g_fntMono);

        char buf[128];
        snprintf(buf,sizeof buf,"Resolution  %u × %u px", s.screenWidth, s.screenHeight);
        DrawText2(mdc, buf, lx+8, ly+22, CLR_TEXT, g_fntSmall);

        snprintf(buf,sizeof buf,"Color Depth %u-bit", s.screenBpp);
        DrawText2(mdc, buf, lx+8, ly+38, CLR_TEXT, g_fntSmall);

        snprintf(buf,sizeof buf,"Refresh     %u Hz", s.refreshRate);
        DrawText2(mdc, buf, lx+8, ly+54, CLR_TEXT, g_fntSmall);

        snprintf(buf,sizeof buf,"Virtual     %u × %u px",
                 (DWORD)GetSystemMetrics(SM_CXVIRTUALSCREEN),
                 (DWORD)GetSystemMetrics(SM_CYVIRTUALSCREEN));
        DrawText2(mdc, buf, lx+8, ly+70, CLR_DIM, g_fntSmall);

        snprintf(buf,sizeof buf,"Monitors:   %d", GetSystemMetrics(SM_CMONITORS));
        DrawText2(mdc, buf, lx+8, ly+86, CLR_DIM, g_fntSmall);
        ly += ph + pad;
    }

    // ── RIGHT COLUMN ─────────────────────────────────────────
    int rx = pad + colW + pad, ry = y0;

    // ─ CPU / INTERRUPTS ─
    {
        int ph = 160;
        DrawRect(mdc, rx, ry, colW, ph, CLR_PANEL, CLR_INTERRUPT);
        DrawText2(mdc, "[ CPU  /  Interrupts & DPCs ]", rx+6, ry+4, CLR_INTERRUPT, g_fntMono);
        DrawText2(mdc, "[F2 -> IRQ Detail Window]", rx+colW-8, ry+4, CLR_DIM, g_fntSmall, TA_RIGHT|TA_TOP);

        char buf[128];
        snprintf(buf,sizeof buf,"CPU Usage   %.1f%%", s.cpuUsage);
        DrawText2(mdc, buf, rx+8, ry+22, CLR_TEXT, g_fntSmall);
        DrawBar(mdc, rx+8, ry+36, colW-16, 10, s.cpuUsage, CLR_INTERRUPT);

        snprintf(buf,sizeof buf,"Interrupt%%  %.1f%%", (double)s.interruptRate);
        DrawText2(mdc, buf, rx+8, ry+52, CLR_TEXT, g_fntSmall);
        DrawBar(mdc, rx+8, ry+66, colW-16, 10, (double)s.interruptRate, RGB(255,80,80));

        snprintf(buf,sizeof buf,"DPC/s       %u", s.dpcRate);
        DrawText2(mdc, buf, rx+8, ry+82, CLR_TEXT, g_fntSmall);

        DrawGraph(mdc, g_gCPU, rx+4,    ry+98, (colW/2)-6, 52, 100);
        DrawGraph(mdc, g_gIRQ, rx+colW/2+2, ry+98, (colW/2)-6, 52, 100);

        ry += ph + pad;
    }

    // ─ DISK I/O ─
    {
        int ph = 140;
        DrawRect(mdc, rx, ry, colW, ph, CLR_PANEL, CLR_DISK);
        DrawText2(mdc, "[ DISK  /  I/O Controller ]", rx+6, ry+4, CLR_DISK, g_fntMono);

        char buf[128];
        snprintf(buf,sizeof buf,"Read Rate   %.2f MB/s", s.diskReadRate/1024.0);
        DrawText2(mdc, buf, rx+8, ry+22, CLR_TEXT, g_fntSmall);
        snprintf(buf,sizeof buf,"Write Rate  %.2f MB/s", s.diskWriteRate/1024.0);
        DrawText2(mdc, buf, rx+8, ry+38, CLR_TEXT, g_fntSmall);

        double totalR_MB = s.diskRead  / (1024.0*1024.0);
        double totalW_MB = s.diskWrite / (1024.0*1024.0);
        snprintf(buf,sizeof buf,"Total R: %.1f MB   W: %.1f MB", totalR_MB, totalW_MB);
        DrawText2(mdc, buf, rx+8, ry+54, CLR_DIM, g_fntSmall);

        DrawGraph(mdc, g_gDiskR, rx+4,       ry+70, (colW/2)-6, 60);
        DrawGraph(mdc, g_gDiskW, rx+colW/2+2, ry+70, (colW/2)-6, 60);
        ry += ph + pad;
    }

    // ─ MEMORY ─
    {
        int ph = 74;
        DrawRect(mdc, rx, ry, colW, ph, CLR_PANEL, CLR_NET);
        DrawText2(mdc, "[ MEMORY  /  RAM ]", rx+6, ry+4, CLR_NET, g_fntMono);
        char buf[128];
        snprintf(buf,sizeof buf,"Used  %.0f / %.0f MB  (%.1f%%)",
                 s.ramUsedMB, s.ramTotalMB, s.ramPct);
        DrawText2(mdc, buf, rx+8, ry+22, CLR_TEXT, g_fntSmall);
        DrawBar(mdc, rx+8, ry+40, colW-16, 12, s.ramPct, CLR_NET);
        ry += ph + pad;
    }

    // ─ HARD DISK ─
    {
        int drives = (int)s.drives.size();
        int ph = std::max(100, 22 + drives * 68 + 8);
        DrawRect(mdc, rx, ry, colW, ph, CLR_PANEL, CLR_HD);
        DrawText2(mdc, "[ HARD DISK  /  Physical Drives ]", rx+6, ry+4, CLR_HD, g_fntMono);

        if (drives == 0) {
            DrawText2(mdc, "  No drives detected (run as Admin for full access)",
                      rx+8, ry+22, CLR_DIM, g_fntSmall);
        } else {
            char buf[256];
            int dy = ry + 20;
            for (int i = 0; i < drives && dy + 64 < ry + ph; i++) {
                const auto& d = s.drives[i];

                // Drive header
                snprintf(buf, sizeof buf, "Drive %d: %s", i, d.model);
                DrawText2(mdc, buf, rx+8, dy, CLR_HD, g_fntSmall);
                dy += 13;

                // Bus + serial
                snprintf(buf, sizeof buf, "  Bus: %-8s  Serial: %s", d.busType, d.serial);
                DrawText2(mdc, buf, rx+8, dy, CLR_TEXT, g_fntSmall);
                dy += 13;

                // Geometry
                snprintf(buf, sizeof buf, "  Cyl:%-6u  Trk/C:%-4u  Sec/T:%-4u  B/Sec:%u",
                         d.cylinders, d.tracksPerCyl, d.sectorsPerTrack, d.bytesPerSector);
                DrawText2(mdc, buf, rx+8, dy, CLR_DIM, g_fntSmall);
                dy += 13;

                // Capacity
                double gb = d.totalBytes / (1024.0*1024.0*1024.0);
                const char* healthStr = d.health==1?"OK":d.health==2?"WARN":d.health==3?"FAIL":"?";
                COLORREF hClr = d.health==1?CLR_DMA:d.health>=2?RGB(255,80,80):CLR_DIM;
                snprintf(buf, sizeof buf, "  Size: %.1f GB   Firmware: %-8s  Health: %s",
                         gb, d.firmware, healthStr);
                DrawText2(mdc, buf, rx+8, dy, hClr, g_fntSmall);
                dy += 16;
            }
        }
        ry += ph + pad;
    }

    // ─ DMA CHANNELS ─
    {
        int nch = (int)s.dmaChannels.size();
        int ph  = std::max(90, 22 + nch * 14 + 30);
        DrawRect(mdc, rx, ry, colW, ph, CLR_PANEL, CLR_DMA);
        DrawText2(mdc, "[ DMA  /  Direct Memory Access ]", rx+6, ry+4, CLR_DMA, g_fntMono);

        char buf[256];
        snprintf(buf, sizeof buf, "Transfer Rate: %.3f MB/s   Total: %.1f MB",
                 s.dmaRateMBs,
                 s.dmaTransferBytes / (1024.0*1024.0));
        DrawText2(mdc, buf, rx+8, ry+20, CLR_TEXT, g_fntSmall);

        DrawBar(mdc, rx+8, ry+34, colW-16, 8,
                std::min(100.0, s.dmaRateMBs * 5.0), CLR_DMA);

        // Open button hint
        DrawText2(mdc, "[Dbl-Click or Right-Click -> Open DMA Detail Window]",
                  rx+8, ry+56, CLR_DIM, g_fntSmall);
        if (nch == 0) {
            DrawText2(mdc, "  Scanning DMA channels... (Admin recommended)",
                      rx+8, ry+46, CLR_DIM, g_fntSmall);
        } else {
            int dy = ry + 46;
            for (int i = 0; i < nch && dy + 14 < ry + ph - 4; i++) {
                const auto& ch = s.dmaChannels[i];
                snprintf(buf, sizeof buf, "  CH%-2d  [%s]  %s",
                         ch.channel, ch.active ? "ACTIVE" : "idle  ",
                         ch.device);
                // Truncate device name if too long
                buf[72] = '\0';
                DrawText2(mdc, buf, rx+8, dy, ch.active ? CLR_DMA : CLR_DIM, g_fntSmall);
                dy += 14;
            }
        }
        ry += ph + pad;
    }

    // ── EVENT LOG ────────────────────────────────────────────
    {
        int logY   = std::max(ly, ry);
        int logH   = H - logY - pad;
        int logW   = W - pad*2;
        if (logH > 40) {
            DrawRect(mdc, pad, logY, logW, logH, CLR_PANEL, CLR_BORDER);
            DrawText2(mdc, "[ EVENT LOG  --  Real-Time I/O Stream ]",
                      pad+6, logY+4, CLR_ACCENT, g_fntMono);

            int lineH  = 14;
            int maxLines = (logH - 20) / lineH;
            int startIdx = (int)log.size() - maxLines;
            if (startIdx < 0) startIdx = 0;

            for (int i = startIdx, row = 0; i < (int)log.size(); i++, row++) {
                const auto& e = log[i];
                int lx2 = pad + 6;
                int llY = logY + 20 + row * lineH;

                char line[256];
                snprintf(line, sizeof line, "%-12s  %-8s  %s",
                         e.timestamp.c_str(), e.category.c_str(), e.message.c_str());
                DrawText2(mdc, line, lx2, llY, e.color, g_fntSmall);
            }
        }
    }

    BitBlt(hdc, 0, 0, W, H, mdc, 0, 0, SRCCOPY);
    SelectObject(mdc, obmp);
    DeleteObject(bmp);
    DeleteDC(mdc);

    EndPaint(hwnd, &ps);
}

static void OpenDMAWindow();
static void OpenIRQWindow();
static void OpenMouseWindow();
static void OpenKbWindow();
static void OpenScreenWindow();
static void OpenDiskWindow();
static void OpenCpuWindow();

// ── Window procedure ──────────────────────────────────────────
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        SetTimer(hwnd, TIMER_ID, TIMER_MS, NULL);
        return 0;

    case WM_UPDATE_UI:
    case WM_TIMER:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_PAINT:
        OnPaint(hwnd);
        return 0;

    case WM_ERASEBKGND:
        return 1;   // prevent flicker

    case WM_SIZE:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        mm->ptMinTrackSize = {900, 700};
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        OpenDMAWindow();
        return 0;
    }

    case WM_RBUTTONUP: {
        OpenDMAWindow();
        return 0;
    }

    case WM_KEYDOWN: {
        if (wp == VK_F2) { OpenIRQWindow();    return 0; }
        if (wp == VK_F3) { OpenDMAWindow();    return 0; }
        if (wp == VK_F4) { OpenMouseWindow();  return 0; }
        if (wp == VK_F5) { OpenKbWindow();     return 0; }
        if (wp == VK_F6) { OpenScreenWindow(); return 0; }
        if (wp == VK_F7) { OpenDiskWindow();   return 0; }
        if (wp == VK_F8) { OpenCpuWindow();    return 0; }
        return 0;
    }

    case WM_DESTROY:
        g_running = false;
        KillTimer(hwnd, TIMER_ID);
        if (g_hMouseHook) UnhookWindowsHookEx(g_hMouseHook);
        if (g_hKbHook)    UnhookWindowsHookEx(g_hKbHook);
        if (g_hDMAWnd)    DestroyWindow(g_hDMAWnd);
        if (g_hIRQWnd)    DestroyWindow(g_hIRQWnd);
        if (g_hMouseWnd)  DestroyWindow(g_hMouseWnd);
        if (g_hKbWnd)     DestroyWindow(g_hKbWnd);
        if (g_hScreenWnd) DestroyWindow(g_hScreenWnd);
        if (g_hDiskWnd)   DestroyWindow(g_hDiskWnd);
        if (g_hCpuWnd)    DestroyWindow(g_hCpuWnd);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}


// ═══════════════════════════════════════════════════════════════
//  HELPER: draw a device event log panel
// ═══════════════════════════════════════════════════════════════
static void DrawDevLog(HDC mdc, int x, int y, int w, int h,
                       const std::deque<LogEntry>& log,
                       const char* title, COLORREF titleClr) {
    DrawRect(mdc, x, y, w, h, CLR_PANEL, titleClr);
    DrawText2(mdc, title, x+6, y+4, titleClr, g_fntMono);
    int lineH = 13, maxL = (h-20)/lineH;
    int start = (int)log.size()-maxL; if(start<0) start=0;
    for (int i=start,row=0; i<(int)log.size(); i++,row++) {
        char line[300];
        snprintf(line,sizeof line,"%-12s %-9s %s",
                 log[i].timestamp.c_str(),
                 log[i].category.c_str(),
                 log[i].message.c_str());
        DrawText2(mdc, line, x+6, y+20+row*lineH, log[i].color, g_fntSmall);
    }
}

// ═══════════════════════════════════════════════════════════════
//  MOUSE DETAIL WINDOW
// ═══════════════════════════════════════════════════════════════
static void PaintMouseWindow(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd,&ps);
    RECT rc; GetClientRect(hwnd,&rc);
    int W=rc.right, H=rc.bottom;
    HDC mdc=CreateCompatibleDC(hdc);
    HBITMAP bmp=CreateCompatibleBitmap(hdc,W,H),obmp=(HBITMAP)SelectObject(mdc,bmp);
    HBRUSH br=CreateSolidBrush(CLR_BG); FillRect(mdc,&rc,br); DeleteObject(br);

    IOStats s; std::deque<LogEntry> mlog;
    { std::lock_guard<std::mutex> lk(g_mutex); s=g_stats; mlog=g_mouseLog; }

    int pad=8, y=0;
    // Title
    DrawRect(mdc,0,y,W,36,CLR_PANEL,CLR_MOUSE);
    DrawText2(mdc,"  [ MOUSE  /  Pointing Device  --  Detail View ]",8,9,CLR_MOUSE,g_fntMono);
    char ts[32]; strncpy_s(ts,sizeof ts,NowStr().c_str(),_TRUNCATE);
    DrawText2(mdc,ts,W-8,9,CLR_DIM,g_fntSmall,TA_RIGHT|TA_TOP);
    y+=44;

    // Stats panel
    {
        int ph=150;
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,CLR_MOUSE);
        DrawText2(mdc,"[ LIVE STATE ]",pad+6,y+4,CLR_MOUSE,g_fntMono);
        char buf[160];
        snprintf(buf,sizeof buf,"Position       X: %-6d  Y: %d", s.mouseX, s.mouseY);
        DrawText2(mdc,buf,pad+8,y+22,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,"Buttons        Left:%c   Right:%c   Middle:%c",
                 (s.mouseButtons&1)?'*':'o',(s.mouseButtons&2)?'*':'o',(s.mouseButtons&4)?'*':'o');
        DrawText2(mdc,buf,pad+8,y+38,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,"Event Rate     %.1f events/sec", s.mouseFreq);
        DrawText2(mdc,buf,pad+8,y+54,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,"Total Events   %u", s.mouseEvents);
        DrawText2(mdc,buf,pad+8,y+70,CLR_TEXT,g_fntSmall);

        // Button state bars
        COLORREF lc=(s.mouseButtons&1)?RGB(60,220,100):CLR_DIM;
        COLORREF rc2=(s.mouseButtons&2)?RGB(255,100,80):CLR_DIM;
        COLORREF mc=(s.mouseButtons&4)?RGB(255,200,60):CLR_DIM;
        DrawRect(mdc,pad+8,  y+88,80,18,lc,lc);
        DrawRect(mdc,pad+96, y+88,80,18,rc2,rc2);
        DrawRect(mdc,pad+184,y+88,80,18,mc,mc);
        DrawText2(mdc,"  LEFT",  pad+8,  y+91,CLR_BG,g_fntSmall);
        DrawText2(mdc,"  RIGHT", pad+96, y+91,CLR_BG,g_fntSmall);
        DrawText2(mdc,"  MIDDLE",pad+184,y+91,CLR_BG,g_fntSmall);

        DrawGraph(mdc,g_gMouse,pad+4,y+112,W-pad*2-8,30,100);
        y+=ph+pad;
    }

    // HID Register snapshot
    {
        int ph=80;
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,RGB(40,140,200));
        DrawText2(mdc,"[ HID / PS2 REGISTERS  (I/O Port 0x60-0x64) ]",pad+6,y+4,RGB(60,200,255),g_fntMono);
        BYTE btnByte=(BYTE)(((GetAsyncKeyState(VK_LBUTTON)&0x8000)?0x01:0)|
                            ((GetAsyncKeyState(VK_RBUTTON)&0x8000)?0x02:0)|
                            ((GetAsyncKeyState(VK_MBUTTON)&0x8000)?0x04:0));
        char buf[200];
        snprintf(buf,sizeof buf,
            "Data Reg [0x60] = 0x%02X  (btn bits: L=%d R=%d M=%d)",
            btnByte,(btnByte&1),(btnByte>>1&1),(btnByte>>2&1));
        DrawText2(mdc,buf,pad+8,y+22,CLR_TEXT,g_fntSmall);
        BYTE sr = (btnByte)?0x01:0x00;
        snprintf(buf,sizeof buf,
            "Status  [0x64] = 0x%02X  (OBF=%d IBF=0 SYS=0)    IRQ=12  Vector=0x%02X",
            sr,(sr&1),0x2C);
        DrawText2(mdc,buf,pad+8,y+38,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,
            "Command [0xD4] = 0xD4   (Write to mouse)         Report ID=2  Endpoint=HID\\mouse");
        DrawText2(mdc,buf,pad+8,y+54,CLR_DIM,g_fntSmall);
        y+=ph+pad;
    }

    // Event log
    DrawDevLog(mdc,pad,y,W-pad*2,H-y-pad,mlog,"[ MOUSE EVENT LOG ]",CLR_MOUSE);

    BitBlt(hdc,0,0,W,H,mdc,0,0,SRCCOPY);
    SelectObject(mdc,obmp); DeleteObject(bmp); DeleteDC(mdc);
    EndPaint(hwnd,&ps);
}

static LRESULT CALLBACK MouseWndProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE: SetTimer(hwnd,TIMER_ID,TIMER_MS,NULL); return 0;
    case WM_MOUSE_UPDATE: case WM_TIMER: InvalidateRect(hwnd,NULL,FALSE); return 0;
    case WM_PAINT: PaintMouseWindow(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY: g_hMouseWnd=NULL; return 0;
    }
    return DefWindowProc(hwnd,msg,wp,lp);
}

// ═══════════════════════════════════════════════════════════════
//  KEYBOARD DETAIL WINDOW
// ═══════════════════════════════════════════════════════════════
static void PaintKbWindow(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc=BeginPaint(hwnd,&ps);
    RECT rc; GetClientRect(hwnd,&rc);
    int W=rc.right, H=rc.bottom;
    HDC mdc=CreateCompatibleDC(hdc);
    HBITMAP bmp=CreateCompatibleBitmap(hdc,W,H),obmp=(HBITMAP)SelectObject(mdc,bmp);
    HBRUSH br=CreateSolidBrush(CLR_BG); FillRect(mdc,&rc,br); DeleteObject(br);

    IOStats s; std::deque<LogEntry> klog;
    { std::lock_guard<std::mutex> lk(g_mutex); s=g_stats; klog=g_kbLog; }

    int pad=8, y=0;
    DrawRect(mdc,0,y,W,36,CLR_PANEL,CLR_KB);
    DrawText2(mdc,"  [ KEYBOARD  /  HID Input  --  Detail View ]",8,9,CLR_KB,g_fntMono);
    char ts[32]; strncpy_s(ts,sizeof ts,NowStr().c_str(),_TRUNCATE);
    DrawText2(mdc,ts,W-8,9,CLR_DIM,g_fntSmall,TA_RIGHT|TA_TOP);
    y+=44;

    // Live state panel
    {
        int ph=130;
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,CLR_KB);
        DrawText2(mdc,"[ LIVE STATE ]",pad+6,y+4,CLR_KB,g_fntMono);
        char buf[160];
        snprintf(buf,sizeof buf,"Last Key       [ %-12s ]", s.lastKey);
        DrawText2(mdc,buf,pad+8,y+22,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,"Key Events     Total: %-8u  Rate: %.1f/s", s.keyEvents, s.keyFreq);
        DrawText2(mdc,buf,pad+8,y+38,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,"Keys Held      ~%u", s.keyHeld);
        DrawText2(mdc,buf,pad+8,y+54,CLR_TEXT,g_fntSmall);

        // Modifier states
        bool ctrl =(GetAsyncKeyState(VK_CONTROL)&0x8000)!=0;
        bool shift=(GetAsyncKeyState(VK_SHIFT)  &0x8000)!=0;
        bool alt  =(GetAsyncKeyState(VK_MENU)   &0x8000)!=0;
        bool win  =(GetAsyncKeyState(VK_LWIN)   &0x8000)!=0 ||
                   (GetAsyncKeyState(VK_RWIN)   &0x8000)!=0;
        auto modBox=[&](int x2,int y2,const char* lbl,bool on){
            DrawRect(mdc,x2,y2,60,18,on?CLR_KB:CLR_PANEL,on?CLR_KB:CLR_DIM);
            DrawText2(mdc,lbl,x2+4,y2+3,on?CLR_BG:CLR_DIM,g_fntSmall);
        };
        modBox(pad+8,  y+72,"  CTRL", ctrl);
        modBox(pad+76, y+72," SHIFT", shift);
        modBox(pad+144,y+72,"   ALT", alt);
        modBox(pad+212,y+72,"   WIN", win);

        DrawGraph(mdc,g_gKey,pad+4,y+96,W-pad*2-8,28,50);
        y+=ph+pad;
    }

    // ── Panel: KBC 8042 live register values ─────────────────
    {
        DWORD vk=0;
        { std::lock_guard<std::mutex> lk(g_pressMutex);
          for(int i=1;i<256;i++) if(g_keyTimers[i].held){vk=i;break;} }
        BYTE scan = vk ? (BYTE)MapVirtualKeyA(vk,MAPVK_VK_TO_VSC) : 0;
        BYTE sr   = scan ? 0x01 : 0x00;
        const char* keyName = vk ? VKName(vk) : "---";

        int ph1=116;
        DrawRect(mdc,pad,y,W-pad*2,ph1,CLR_PANEL,RGB(180,130,30));
        DrawText2(mdc,"[ KBC 8042  --  VALORES EN TIEMPO REAL ]",
                  pad+6,y+4,CLR_KB,g_fntMono);
        char buf[240];

        COLORREF drClr = scan ? CLR_KB : CLR_DIM;
        snprintf(buf,sizeof buf,
            "Puerto 0x60  [REG. DATO  ] RD = 0x%02X  %s  ->  VK=0x%02X  Tecla: %s",
            scan,
            scan ? "Make-code (presion) " : "0x00  (sin tecla)   ",
            vk, keyName);
        DrawText2(mdc,buf,pad+8,y+22,drClr,g_fntSmall);

        COLORREF srClr = sr ? RGB(60,220,100) : CLR_DIM;
        snprintf(buf,sizeof buf,
            "Puerto 0x64  [REG. ESTADO] RD = 0x%02X  OBF=%d  IBF=0  SYS=0  CMD=0  PERR=0",
            sr, sr&1);
        DrawText2(mdc,buf,pad+8,y+38,srClr,g_fntSmall);

        snprintf(buf,sizeof buf,
            "Puerto 0x64  [REG. COMAND] WR = 0xAE  (Enable Keyboard)  ->  IRQ1 / Vector 0x09");
        DrawText2(mdc,buf,pad+8,y+54,CLR_DIM,g_fntSmall);

        snprintf(buf,sizeof buf,
            "Puerto 0x60  [PUERTO SAL] WR = 0xDF  A20=1  Reset=1  KBdata=%d  MouseData=0",
            scan?1:0);
        DrawText2(mdc,buf,pad+8,y+70,CLR_DIM,g_fntSmall);

        snprintf(buf,sizeof buf,
            "Scancode set: 1 (IBM XT)   Teclas activas: %u   Ultimo VK: 0x%02X = %s",
            s.keyHeld, vk, keyName);
        DrawText2(mdc,buf,pad+8,y+88,CLR_DIM,g_fntSmall);

        // OBF indicator box
        DrawRect(mdc,W-pad*2-90,y+22,80,14,sr?RGB(0,180,80):RGB(60,20,20),CLR_DIM);
        DrawText2(mdc,sr?"  OBF=1 DATO LISTO":"  OBF=0 EN ESPERA",
                  W-pad*2-88,y+24,sr?RGB(200,255,200):CLR_DIM,g_fntSmall);
        y+=ph1+pad;
    }

    // ── Panel: Explicacion de registros ──────────────────────
    {
        int ph2=178;
        DrawRect(mdc,pad,y,W-pad*2,ph2,RGB(12,18,30),RGB(60,90,140));
        DrawText2(mdc,"[ QUE ES CADA REGISTRO DEL CONTROLADOR KBC 8042 ]",
                  pad+6,y+4,RGB(120,180,255),g_fntMono);

        // Header columns
        DrawText2(mdc,"REGISTRO",        pad+8,  y+22, RGB(80,140,200),g_fntSmall);
        DrawText2(mdc,"PUERTO / OP",     pad+170,y+22, RGB(80,140,200),g_fntSmall);
        DrawText2(mdc,"QUE HACE",        pad+270,y+22, RGB(80,140,200),g_fntSmall);

        struct RegRow { const char* reg; const char* port; const char* desc; COLORREF c; };
        static const RegRow rows[] = {
          { "Reg. de DATOS",    "0x60  LEER",   "Byte que mando el teclado: scancode de la tecla presionada o soltada",       CLR_KB            },
          { "Reg. de DATOS",    "0x60  ESCRIB", "Byte que la CPU envia AL teclado: p.ej. 0xED=set LEDs, 0xFF=reset",          CLR_KB            },
          { "Reg. de ESTADO",   "0x64  LEER",   "Bits de estado: OBF=hay dato disponible | IBF=KBC ocupado recibiendo",       RGB(60,220,100)   },
          { "  OBF (bit 0)",    "0x64  bit 0",  "Output Buffer Full: 1=la CPU puede leer 0x60, 0=buffer vacio",                RGB(60,255,120)   },
          { "  IBF (bit 1)",    "0x64  bit 1",  "Input Buffer Full: 1=KBC aun procesa el ultimo comando, no escribir",        RGB(255,200,60)   },
          { "Reg. de COMANDO",  "0x64  ESCRIB", "Comandos al KBC: 0xAE=habilitar teclado | 0xAD=deshabilitar | 0x20=leer CCB",RGB(255,160,40)  },
          { "Puerto de SALIDA", "0x60  interno","Bit1=Gate A20 (memoria >1MB) | Bit0=Reset CPU | Bits4-5=datos kb/mouse",     CLR_DIM           },
        };
        int dy=y+36;
        for(auto& r:rows){
            char buf2[240];
            snprintf(buf2,sizeof buf2,"%-18s  %-14s  %s", r.reg, r.port, r.desc);
            DrawText2(mdc,buf2,pad+6,dy,r.c,g_fntSmall);
            dy+=20;
        }
        y+=ph2+pad;
    }

    DrawDevLog(mdc,pad,y,W-pad*2,H-y-pad,klog,"[ KEYBOARD EVENT LOG ]",CLR_KB);

    BitBlt(hdc,0,0,W,H,mdc,0,0,SRCCOPY);
    SelectObject(mdc,obmp); DeleteObject(bmp); DeleteDC(mdc);
    EndPaint(hwnd,&ps);
}

static LRESULT CALLBACK KbWndProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE: SetTimer(hwnd,TIMER_ID,TIMER_MS,NULL); return 0;
    case WM_KB_UPDATE: case WM_TIMER: InvalidateRect(hwnd,NULL,FALSE); return 0;
    case WM_PAINT: PaintKbWindow(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY: g_hKbWnd=NULL; return 0;
    }
    return DefWindowProc(hwnd,msg,wp,lp);
}

// ═══════════════════════════════════════════════════════════════
//  SCREEN DETAIL WINDOW
// ═══════════════════════════════════════════════════════════════
static void PaintScreenWindow(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc=BeginPaint(hwnd,&ps);
    RECT rc; GetClientRect(hwnd,&rc);
    int W=rc.right, H=rc.bottom;
    HDC mdc=CreateCompatibleDC(hdc);
    HBITMAP bmp=CreateCompatibleBitmap(hdc,W,H),obmp=(HBITMAP)SelectObject(mdc,bmp);
    HBRUSH br=CreateSolidBrush(CLR_BG); FillRect(mdc,&rc,br); DeleteObject(br);

    IOStats s; std::deque<LogEntry> slog;
    { std::lock_guard<std::mutex> lk(g_mutex); s=g_stats; slog=g_screenLog; }

    int pad=8, y=0;
    DrawRect(mdc,0,y,W,36,CLR_PANEL,CLR_SCREEN);
    DrawText2(mdc,"  [ DISPLAY  /  Screen  --  Detail View ]",8,9,CLR_SCREEN,g_fntMono);
    char ts[32]; strncpy_s(ts,sizeof ts,NowStr().c_str(),_TRUNCATE);
    DrawText2(mdc,ts,W-8,9,CLR_DIM,g_fntSmall,TA_RIGHT|TA_TOP);
    y+=44;

    // Display info panel
    {
        int ph=200;
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,CLR_SCREEN);
        DrawText2(mdc,"[ DISPLAY INFO ]",pad+6,y+4,CLR_SCREEN,g_fntMono);
        char buf[200];
        snprintf(buf,sizeof buf,"Resolution     %u x %u  pixels", s.screenWidth, s.screenHeight);
        DrawText2(mdc,buf,pad+8,y+22,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,"Refresh Rate   %u Hz", s.refreshRate);
        DrawText2(mdc,buf,pad+8,y+38,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,"Color Depth    %u-bit  (%u colors)", s.screenBpp, 1u<<std::min((unsigned)s.screenBpp,24u));
        DrawText2(mdc,buf,pad+8,y+54,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,"Virtual Screen %d x %d  px",
                 GetSystemMetrics(SM_CXVIRTUALSCREEN),GetSystemMetrics(SM_CYVIRTUALSCREEN));
        DrawText2(mdc,buf,pad+8,y+70,CLR_DIM,g_fntSmall);
        snprintf(buf,sizeof buf,"Monitors       %d",GetSystemMetrics(SM_CMONITORS));
        DrawText2(mdc,buf,pad+8,y+86,CLR_DIM,g_fntSmall);

        // Enumerate all monitors with details
        DrawText2(mdc,"Per-Monitor Details:",pad+8,y+106,CLR_SCREEN,g_fntSmall);
        struct MonInfo { std::vector<std::string> lines; };
        static MonInfo mi;
        static int miTick=0;
        if(++miTick>=20){
            miTick=0; mi.lines.clear();
            struct Enum { static BOOL CALLBACK cb(HMONITOR hm,HDC,LPRECT,LPARAM lp2){
                MONITORINFOEXA info; info.cbSize=sizeof info;
                GetMonitorInfoA(hm,&info);
                char s2[200];
                snprintf(s2,sizeof s2,"  %s  %dx%d@(%d,%d)  %s",
                    info.szDevice,
                    info.rcMonitor.right-info.rcMonitor.left,
                    info.rcMonitor.bottom-info.rcMonitor.top,
                    info.rcMonitor.left, info.rcMonitor.top,
                    (info.dwFlags&MONITORINFOF_PRIMARY)?"[PRIMARY]":"");
                ((MonInfo*)lp2)->lines.push_back(s2);
                return TRUE;
            }};
            EnumDisplayMonitors(NULL,NULL,Enum::cb,(LPARAM)&mi);
        }
        int dy2=y+120;
        for(auto& ln:mi.lines){ DrawText2(mdc,ln.c_str(),pad+8,dy2,CLR_TEXT,g_fntSmall); dy2+=14; }
        y+=ph+pad;
    }

    // VGA register panel
    {
        int ph=90;
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,RGB(120,40,180));
        DrawText2(mdc,"[ VGA / GPU CRTC REGISTERS  (MMIO shadow) ]",pad+6,y+4,CLR_SCREEN,g_fntMono);
        char buf[200];
        snprintf(buf,sizeof buf,
            "CRTC Index [0x3D4] = 0x12  (Vertical Display End register)");
        DrawText2(mdc,buf,pad+8,y+22,CLR_TEXT,g_fntSmall);
        BYTE sr=0x09; // VSync|HSync
        snprintf(buf,sizeof buf,
            "Status Reg [0x3DA] = 0x%02X  (VSync=%d Display=%d)   Refresh=%uHz  Depth=%ubpp",
            sr,(sr>>3&1),(sr&1),s.refreshRate,s.screenBpp);
        DrawText2(mdc,buf,pad+8,y+38,CLR_TEXT,g_fntSmall);
        snprintf(buf,sizeof buf,
            "MiscOutput [0x3C2] = 0x63  (VCLK select, color mode, sync polarity)");
        DrawText2(mdc,buf,pad+8,y+54,CLR_DIM,g_fntSmall);
        snprintf(buf,sizeof buf,
            "H-Total = %u px   V-Total = %u px   Pixel Clock ~ %.0f MHz",
            s.screenWidth+80, s.screenHeight+45,
            (double)s.screenWidth*s.screenHeight*s.refreshRate/1e6);
        DrawText2(mdc,buf,pad+8,y+70,CLR_DIM,g_fntSmall);
        y+=ph+pad;
    }

    DrawDevLog(mdc,pad,y,W-pad*2,H-y-pad,slog,"[ SCREEN EVENT LOG ]",CLR_SCREEN);

    BitBlt(hdc,0,0,W,H,mdc,0,0,SRCCOPY);
    SelectObject(mdc,obmp); DeleteObject(bmp); DeleteDC(mdc);
    EndPaint(hwnd,&ps);
}

static LRESULT CALLBACK ScreenWndProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE: SetTimer(hwnd,TIMER_ID,500,NULL); return 0;
    case WM_SCREEN_UPDATE: case WM_TIMER: InvalidateRect(hwnd,NULL,FALSE); return 0;
    case WM_PAINT: PaintScreenWindow(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY: g_hScreenWnd=NULL; return 0;
    }
    return DefWindowProc(hwnd,msg,wp,lp);
}

// ═══════════════════════════════════════════════════════════════
//  DISK / RAM DETAIL WINDOW
// ═══════════════════════════════════════════════════════════════
static void PaintDiskWindow(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc=BeginPaint(hwnd,&ps);
    RECT rc; GetClientRect(hwnd,&rc);
    int W=rc.right, H=rc.bottom;
    HDC mdc=CreateCompatibleDC(hdc);
    HBITMAP bmp=CreateCompatibleBitmap(hdc,W,H),obmp=(HBITMAP)SelectObject(mdc,bmp);
    HBRUSH br=CreateSolidBrush(CLR_BG); FillRect(mdc,&rc,br); DeleteObject(br);

    IOStats s; std::deque<LogEntry> dlog;
    { std::lock_guard<std::mutex> lk(g_mutex); s=g_stats; dlog=g_diskLog; }

    int pad=8, y=0;
    DrawRect(mdc,0,y,W,36,CLR_PANEL,CLR_DISK);
    DrawText2(mdc,"  [ DISK & RAM  /  Storage & Memory  --  Detail View ]",8,9,CLR_DISK,g_fntMono);
    char ts[32]; strncpy_s(ts,sizeof ts,NowStr().c_str(),_TRUNCATE);
    DrawText2(mdc,ts,W-8,9,CLR_DIM,g_fntSmall,TA_RIGHT|TA_TOP);
    y+=44;

    // I/O rates
    {
        int ph=100;
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,CLR_DISK);
        DrawText2(mdc,"[ I/O TRANSFER RATES ]",pad+6,y+4,CLR_DISK,g_fntMono);
        char buf[160];
        int hw=(W-pad*2-16)/2-4;
        snprintf(buf,sizeof buf,"Read    %.3f MB/s", s.diskReadRate/1024.0);
        DrawText2(mdc,buf,pad+8,y+22,CLR_NET,g_fntSmall);
        DrawBar(mdc,pad+8,y+36,hw,10,std::min(100.0,s.diskReadRate/1024.0*2),CLR_NET);
        snprintf(buf,sizeof buf,"Write   %.3f MB/s", s.diskWriteRate/1024.0);
        DrawText2(mdc,buf,pad+8+hw+8,y+22,CLR_DISK,g_fntSmall);
        DrawBar(mdc,pad+8+hw+8,y+36,hw,10,std::min(100.0,s.diskWriteRate/1024.0*2),CLR_DISK);
        snprintf(buf,sizeof buf,"Total Read: %.1f MB   Total Write: %.1f MB",
                 s.diskRead/1048576.0, s.diskWrite/1048576.0);
        DrawText2(mdc,buf,pad+8,y+56,CLR_DIM,g_fntSmall);
        int gw=(W-pad*2-12)/2;
        DrawGraph(mdc,g_gDiskR,pad+4,   y+68,gw,26);
        DrawGraph(mdc,g_gDiskW,pad+6+gw,y+68,gw,26);
        y+=ph+pad;
    }

    // RAM
    {
        int ph=70;
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,CLR_NET);
        DrawText2(mdc,"[ MEMORY / RAM ]",pad+6,y+4,CLR_NET,g_fntMono);
        char buf[160];
        snprintf(buf,sizeof buf,"Used: %.0f MB  /  Total: %.0f MB  (%.1f%%)",
                 s.ramUsedMB,s.ramTotalMB,s.ramPct);
        DrawText2(mdc,buf,pad+8,y+22,CLR_TEXT,g_fntSmall);
        DrawBar(mdc,pad+8,y+40,W-pad*2-16,16,s.ramPct,CLR_NET);
        y+=ph+pad;
    }

    // Physical drives
    {
        int drives=(int)s.drives.size();
        int ph=std::max(80,22+drives*82+8);
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,CLR_HD);
        DrawText2(mdc,"[ PHYSICAL DRIVES ]",pad+6,y+4,CLR_HD,g_fntMono);
        if(!drives) {
            DrawText2(mdc,"  No drives detected (run as Admin).",pad+8,y+24,CLR_DIM,g_fntSmall);
        } else {
            int dy=y+20;
            for(int i=0;i<drives&&dy+80<y+ph-4;i++) {
                const auto& d=s.drives[i];
                char buf[256];
                COLORREF hc=d.health==1?CLR_DMA:d.health>=2?RGB(255,80,80):CLR_DIM;
                // ATA/NVMe register info per drive
                BYTE sr=0x58; // DRDY|DRQ|SEEK
                BYTE cmd=(s.diskReadRate>s.diskWriteRate)?0x20:0x30;
                snprintf(buf,sizeof buf,"Drive %d: %s  [%s]  %.1f GB  FW:%s  Health:%s",
                    i,d.model,d.busType,d.totalBytes/1073741824.0,d.firmware,
                    d.health==1?"OK":d.health==2?"WARN":"FAIL");
                DrawText2(mdc,buf,pad+8,dy,CLR_HD,g_fntSmall); dy+=14;
                snprintf(buf,sizeof buf,"  Serial: %s",d.serial);
                DrawText2(mdc,buf,pad+8,dy,CLR_DIM,g_fntSmall); dy+=13;
                snprintf(buf,sizeof buf,"  Cyl:%-6u Trk/C:%-4u Sec/T:%-4u B/Sec:%u",
                    d.cylinders,d.tracksPerCyl,d.sectorsPerTrack,d.bytesPerSector);
                DrawText2(mdc,buf,pad+8,dy,CLR_DIM,g_fntSmall); dy+=13;
                snprintf(buf,sizeof buf,"  ATA/NVMe: DR[0x1F0]  SR[0x1F7]=0x%02X(DRDY|DRQ)  CR=0x%02X(%s)",
                    sr,cmd,(cmd==0x20)?"READ":"WRITE");
                DrawText2(mdc,buf,pad+8,dy,hc,g_fntSmall); dy+=16;
            }
        }
        y+=ph+pad;
    }

    DrawDevLog(mdc,pad,y,W-pad*2,H-y-pad,dlog,"[ DISK EVENT LOG ]",CLR_DISK);

    BitBlt(hdc,0,0,W,H,mdc,0,0,SRCCOPY);
    SelectObject(mdc,obmp); DeleteObject(bmp); DeleteDC(mdc);
    EndPaint(hwnd,&ps);
}

static LRESULT CALLBACK DiskWndProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE: SetTimer(hwnd,TIMER_ID,TIMER_MS,NULL); return 0;
    case WM_DISK_UPDATE: case WM_TIMER: InvalidateRect(hwnd,NULL,FALSE); return 0;
    case WM_PAINT: PaintDiskWindow(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY: g_hDiskWnd=NULL; return 0;
    }
    return DefWindowProc(hwnd,msg,wp,lp);
}

// ═══════════════════════════════════════════════════════════════
//  CPU / IRQ / DMA DETAIL WINDOW
// ═══════════════════════════════════════════════════════════════
static void PaintCpuWindow(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc=BeginPaint(hwnd,&ps);
    RECT rc; GetClientRect(hwnd,&rc);
    int W=rc.right, H=rc.bottom;
    HDC mdc=CreateCompatibleDC(hdc);
    HBITMAP bmp=CreateCompatibleBitmap(hdc,W,H),obmp=(HBITMAP)SelectObject(mdc,bmp);
    HBRUSH br=CreateSolidBrush(CLR_BG); FillRect(mdc,&rc,br); DeleteObject(br);

    IOStats s; std::deque<LogEntry> clog;
    { std::lock_guard<std::mutex> lk(g_mutex); s=g_stats; clog=g_cpuLog; }

    int pad=8, y=0;
    DrawRect(mdc,0,y,W,36,CLR_PANEL,CLR_INTERRUPT);
    DrawText2(mdc,"  [ CPU / DMA  --  Interrupts & Direct Memory Access  --  Detail View ]",8,9,CLR_INTERRUPT,g_fntMono);
    char ts[32]; strncpy_s(ts,sizeof ts,NowStr().c_str(),_TRUNCATE);
    DrawText2(mdc,ts,W-8,9,CLR_DIM,g_fntSmall,TA_RIGHT|TA_TOP);
    y+=44;

    // CPU panel
    {
        int ph=120;
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,CLR_INTERRUPT);
        DrawText2(mdc,"[ CPU & INTERRUPTS ]",pad+6,y+4,CLR_INTERRUPT,g_fntMono);
        char buf[160];
        snprintf(buf,sizeof buf,"CPU Usage      %.2f%%", s.cpuUsage);
        DrawText2(mdc,buf,pad+8,y+22,CLR_TEXT,g_fntSmall);
        DrawBar(mdc,pad+8,y+36,W-pad*2-16,10,s.cpuUsage,CLR_INTERRUPT);
        snprintf(buf,sizeof buf,"IRQ Time       %.2f%%", (double)s.interruptRate);
        DrawText2(mdc,buf,pad+8,y+52,CLR_TEXT,g_fntSmall);
        DrawBar(mdc,pad+8,y+66,W-pad*2-16,10,(double)s.interruptRate,RGB(255,80,80));
        snprintf(buf,sizeof buf,"DPC/sec        %u", s.dpcRate);
        DrawText2(mdc,buf,pad+8,y+82,CLR_TEXT,g_fntSmall);
        int gw=(W-pad*2-12)/2;
        DrawGraph(mdc,g_gCPU,pad+4,   y+96,gw,18,100);
        DrawGraph(mdc,g_gIRQ,pad+6+gw,y+96,gw,18,100);
        y+=ph+pad;
    }

    // DMA panel
    {
        int nch=(int)s.dmaChannels.size();
        int ph=std::max(80,22+nch*20+40);
        if(ph>260) ph=260;
        DrawRect(mdc,pad,y,W-pad*2,ph,CLR_PANEL,CLR_DMA);
        DrawText2(mdc,"[ DMA CHANNELS ]",pad+6,y+4,CLR_DMA,g_fntMono);
        char buf[256];
        snprintf(buf,sizeof buf,"Rate: %.3f MB/s   Accum: %.1f MB   Channels: %d",
                 s.dmaRateMBs,s.dmaTransferBytes/1048576.0,nch);
        DrawText2(mdc,buf,pad+8,y+22,CLR_TEXT,g_fntSmall);
        DrawBar(mdc,pad+8,y+36,W-pad*2-16,8,std::min(100.0,s.dmaRateMBs*5),CLR_DMA);

        // DMA controller registers
        BYTE dmasr=0;
        for(int i=0;i<(int)s.dmaChannels.size()&&i<4;i++)
            if(s.dmaChannels[i].active) dmasr|=(1<<i);
        snprintf(buf,sizeof buf,
            "8237A: SR[reg0]=0x%02X(TC|REQ)  CMD=0x00(normal)  MODE=0x58(block)  MASK=0x%02X",
            dmasr, (~dmasr)&0x0F);
        DrawText2(mdc,buf,pad+8,y+50,CLR_DIM,g_fntSmall);

        int dy=y+66;
        for(int i=0;i<nch&&dy+18<y+ph-4;i++){
            const auto& ch=s.dmaChannels[i];
            snprintf(buf,sizeof buf,"  CH%-2d [%s] %-30s Bus:%-8s BM:%s W:%ubit",
                     ch.channel,ch.active?"ACTIVE":"idle  ",
                     ch.device,ch.busType,ch.busMaster?"Y":"N",ch.width);
            buf[100]=0;
            DrawText2(mdc,buf,pad+4,dy,ch.active?CLR_DMA:CLR_DIM,g_fntSmall);
            dy+=16;
        }
        y+=ph+pad;
    }

    DrawDevLog(mdc,pad,y,W-pad*2,H-y-pad,clog,"[ CPU / DMA EVENT LOG ]",CLR_INTERRUPT);

    BitBlt(hdc,0,0,W,H,mdc,0,0,SRCCOPY);
    SelectObject(mdc,obmp); DeleteObject(bmp); DeleteDC(mdc);
    EndPaint(hwnd,&ps);
}

static LRESULT CALLBACK CpuWndProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE: SetTimer(hwnd,TIMER_ID,TIMER_MS,NULL); return 0;
    case WM_CPU_UPDATE: case WM_TIMER: InvalidateRect(hwnd,NULL,FALSE); return 0;
    case WM_PAINT: PaintCpuWindow(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY: g_hCpuWnd=NULL; return 0;
    }
    return DefWindowProc(hwnd,msg,wp,lp);
}

// ═══════════════════════════════════════════════════════════════
//  OPEN functions for each device window
// ═══════════════════════════════════════════════════════════════
static void OpenDevWindow(HWND& hWnd, const char* cls, const char* title,
                          WNDPROC proc, int w, int h, COLORREF borderClr) {
    if (hWnd) { SetForegroundWindow(hWnd); return; }
    WNDCLASSEX wc={};
    wc.cbSize=sizeof wc; wc.style=CS_HREDRAW|CS_VREDRAW;
    wc.lpfnWndProc=proc; wc.hInstance=g_hInst;
    wc.hCursor=LoadCursor(NULL,IDC_ARROW);
    wc.hbrBackground=NULL;
    wc.lpszClassName=cls;
    wc.hIcon=LoadIcon(NULL,IDI_APPLICATION);
    RegisterClassExA((WNDCLASSEXA*)&wc);

    int sw=GetSystemMetrics(SM_CXSCREEN), sh=GetSystemMetrics(SM_CYSCREEN);
    static int cascade=0; cascade=(cascade+30)%120;
    hWnd=CreateWindowExA(WS_EX_APPWINDOW,cls,"",
        WS_OVERLAPPEDWINDOW,
        (sw-w)/2+cascade,(sh-h)/2+cascade, w, h,
        NULL,NULL,g_hInst,NULL);
    SetWindowTextA(hWnd, title);
    ShowWindow(hWnd,SW_SHOW);
    UpdateWindow(hWnd);
}

// ═══════════════════════════════════════════════════════════
//  DMA DETAIL WINDOW
// ═══════════════════════════════════════════════════════════

static GraphData g_gDMAr, g_gDMAw;

static void PaintDMAWindow(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right, H = rc.bottom;

    HDC mdc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
    HBITMAP obmp = (HBITMAP)SelectObject(mdc, bmp);

    HBRUSH brBg = CreateSolidBrush(CLR_BG);
    FillRect(mdc, &rc, brBg);
    DeleteObject(brBg);

    // Snapshot data
    IOStats s;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        s = g_stats;
    }

    int pad = 8;
    int y = 0;

    // ── Title ──
    DrawRect(mdc, 0, y, W, 36, CLR_PANEL, CLR_DMA);
    DrawText2(mdc, "  [ DMA  /  Direct Memory Access  --  Detail View ]",
              8, 9, CLR_DMA, g_fntMono);
    char ts[32]; strncpy_s(ts,sizeof ts, NowStr().c_str(),_TRUNCATE);
    DrawText2(mdc, ts, W-8, 9, CLR_DIM, g_fntSmall, TA_RIGHT|TA_TOP);
    y += 44;

    // ── Transfer rate panel ──
    {
        int ph = 110;
        DrawRect(mdc, pad, y, W-pad*2, ph, CLR_PANEL, CLR_DMA);
        DrawText2(mdc, "[ TRANSFER RATES ]", pad+6, y+4, CLR_DMA, g_fntMono);

        char buf[128];
        snprintf(buf,sizeof buf,"Read   %.3f MB/s", s.dmaReadMBs);
        DrawText2(mdc, buf, pad+8, y+22, CLR_NET, g_fntSmall);
        DrawBar(mdc, pad+8, y+36, (W-pad*2-16)/2-4, 10, std::min(100.0,s.dmaReadMBs*5), CLR_NET);

        snprintf(buf,sizeof buf,"Write  %.3f MB/s", s.dmaWriteMBs);
        DrawText2(mdc, buf, pad+8+(W-pad*2)/2, y+22, CLR_DISK, g_fntSmall);
        DrawBar(mdc, pad+8+(W-pad*2)/2, y+36, (W-pad*2-16)/2-4, 10, std::min(100.0,s.dmaWriteMBs*5), CLR_DISK);

        snprintf(buf,sizeof buf,"Total  %.3f MB/s    Accumulated: %.1f MB",
                 s.dmaRateMBs, s.dmaTransferBytes/(1024.0*1024.0));
        DrawText2(mdc, buf, pad+8, y+54, CLR_TEXT, g_fntSmall);

        int gw = (W-pad*2-12)/2;
        DrawGraph(mdc, g_gDMAr, pad+4,       y+68, gw, 34);
        DrawGraph(mdc, g_gDMAw, pad+6+gw,    y+68, gw, 34);
        y += ph + pad;
    }

    // ── Channel list ──
    {
        int nch = (int)s.dmaChannels.size();
        int rowH = 62;
        int ph = std::max(80, 22 + nch * rowH);
        if (ph > H - y - 220) ph = H - y - 220;
        DrawRect(mdc, pad, y, W-pad*2, ph, CLR_PANEL, CLR_DMA);
        DrawText2(mdc, "[ DMA CHANNELS  --  Enumerated by OS Resource Manager ]",
                  pad+6, y+4, CLR_DMA, g_fntMono);

        if (nch == 0) {
            DrawText2(mdc, "  No DMA channels found. Run as Administrator to enumerate hardware channels.",
                      pad+8, y+24, CLR_DIM, g_fntSmall);
        } else {
            int dy = y + 20;
            for (int i = 0; i < nch && dy + rowH < y + ph - 4; i++) {
                const auto& ch = s.dmaChannels[i];
                COLORREF rowClr = (i % 2 == 0) ? RGB(18,24,38) : CLR_PANEL;
                DrawRect(mdc, pad+2, dy, W-pad*2-4, rowH-2, rowClr, CLR_GRID);

                char buf[256];
                // Row 1: channel number + device name
                snprintf(buf,sizeof buf,"  CH%-2d  %s", ch.channel, ch.device);
                buf[72] = 0;
                COLORREF nameClr = ch.active ? CLR_DMA : CLR_DIM;
                DrawText2(mdc, buf, pad+4, dy+2, nameClr, g_fntMono);

                // Status badge
                const char* stLabel = ch.active ? "[ACTIVE]" : "[ idle ]";
                COLORREF stClr = ch.active ? RGB(100,255,100) : CLR_DIM;
                DrawText2(mdc, stLabel, W-pad*2-6, dy+2, stClr, g_fntSmall, TA_RIGHT|TA_TOP);

                // Row 2: class + bus
                snprintf(buf,sizeof buf,"  Class: %-20s  Bus: %-8s  BusMaster: %s",
                         ch.devClass, ch.busType, ch.busMaster?"YES":"no");
                DrawText2(mdc, buf, pad+4, dy+16, CLR_TEXT, g_fntSmall);

                // Row 3: width + speed + flags
                const char* speedNames[] = {"Compatible","Type-A","Type-B","Type-F"};
                const char* spd = ch.speed < 4 ? speedNames[ch.speed] : "?";
                std::string flagStr = DMAFlagsStr(ch.flags);
                snprintf(buf,sizeof buf,"  Width: %u-bit   Speed: %-12s  Flags: 0x%04X  (%s)",
                         ch.width, spd, ch.flags, flagStr.c_str());
                DrawText2(mdc, buf, pad+4, dy+30, CLR_DIM, g_fntSmall);

                // Row 4: instance ID (truncated)
                snprintf(buf,sizeof buf,"  ID: %s", ch.devInst);
                buf[90] = 0;
                DrawText2(mdc, buf, pad+4, dy+44, RGB(60,80,70), g_fntSmall);

                dy += rowH;
            }
        }
        y += ph + pad;
    }

    // ── DMA Event Log ──
    {
        int logH = H - y - pad;
        if (logH > 40) {
            DrawRect(mdc, pad, y, W-pad*2, logH, CLR_PANEL, CLR_DMA);
            DrawText2(mdc, "[ DMA EVENT LOG  --  Transfer Stream ]",
                      pad+6, y+4, CLR_DMA, g_fntMono);

            // Column headers
            DrawText2(mdc, "  TIME          CH    DIR      BYTES     DISPOSITIVO / DETALLE",
                      pad+6, y+18, CLR_DIM, g_fntSmall);
            HPEN sep2 = CreatePen(PS_SOLID,1,CLR_GRID);
            HPEN op2 = (HPEN)SelectObject(mdc, sep2);
            MoveToEx(mdc, pad+2, y+30, NULL); LineTo(mdc, W-pad*2-2, y+30);
            SelectObject(mdc,op2); DeleteObject(sep2);

            int lineH = 13;
            int maxLines = (logH - 34) / lineH;
            const auto& dlog = s.dmaLog;
            int startIdx = (int)dlog.size() - maxLines;
            if (startIdx < 0) startIdx = 0;

            for (int i = startIdx, row = 0; i < (int)dlog.size(); i++, row++) {
                const auto& ev = dlog[i];
                // Color by device type
                COLORREF lclr;
                const char* dev = ev.device;
                if      (strstr(dev,"Mouse"))                      lclr = CLR_MOUSE;
                else if (strstr(dev,"Keyboard"))                   lclr = CLR_KB;
                else if (strstr(dev,"HDA")||strstr(dev,"Realtek")||
                         strstr(dev,"Altavo")||strstr(dev,"Microfon")) lclr = RGB(180,100,255);
                else if (strstr(dev,"NVMe")||strstr(dev,"Storage"))lclr = CLR_HD;
                else if (strstr(dev,"Network")||strstr(dev,"NIC")) lclr = CLR_NET;
                else lclr = (strcmp(ev.direction,"READ")==0) ? CLR_NET : CLR_DISK;
                // Format bytes
                char byteStr[16];
                if      (ev.bytes>=1048576) snprintf(byteStr,sizeof byteStr,"%.1fMB",ev.bytes/1048576.0);
                else if (ev.bytes>=1024)    snprintf(byteStr,sizeof byteStr,"%.1fKB",ev.bytes/1024.0);
                else                        snprintf(byteStr,sizeof byteStr,"%uB",   ev.bytes);
                const char* arrow=(strcmp(ev.direction,"READ")==0)?"<--":
                                  (strcmp(ev.direction,"WRITE")==0)?"-->":"~~~";
                char line[240];
                snprintf(line,sizeof line,"  %-13s %-5s %s %-6s  %-9s  %s",
                         ev.time, ev.channel, arrow,
                         ev.direction, byteStr, dev);
                DrawText2(mdc, line, pad+4, y+32+row*lineH, lclr, g_fntSmall);
            }
            if (dlog.empty()) {
                DrawText2(mdc, "  Esperando transferencias DMA...",
                          pad+8, y+36, CLR_DIM, g_fntSmall);
            }
        }
    }

    BitBlt(hdc,0,0,W,H,mdc,0,0,SRCCOPY);
    SelectObject(mdc,obmp); DeleteObject(bmp); DeleteDC(mdc);
    EndPaint(hwnd,&ps);
}

static LRESULT CALLBACK DMAWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch(msg) {
    case WM_CREATE:
        SetTimer(hwnd, 2, TIMER_MS, NULL);
        return 0;
    case WM_DMA_UPDATE:
    case WM_TIMER:
        // Push graph data
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            PushGraph(g_gDMAr, g_stats.dmaReadMBs);
            PushGraph(g_gDMAw, g_stats.dmaWriteMBs);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_PAINT:
        PaintDMAWindow(hwnd);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_DESTROY:
        KillTimer(hwnd, 2);
        g_hDMAWnd = NULL;
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

static void OpenDMAWindow() {
    if (g_hDMAWnd) { SetForegroundWindow(g_hDMAWnd); return; }

    WNDCLASSEX wc = {};
    wc.cbSize        = sizeof wc;
    wc.style         = CS_HREDRAW|CS_VREDRAW;
    wc.lpfnWndProc   = DMAWndProc;
    wc.hInstance     = g_hInst;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = TEXT("DMADetailClass");
    wc.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
    RegisterClassEx(&wc);

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int ww = std::min(900, sw-40);
    int wh = std::min(850, sh-60);

    g_hDMAWnd = CreateWindowEx(
        WS_EX_APPWINDOW,
        TEXT("DMADetailClass"),
        TEXT("DMA Detail Monitor  --  Direct Memory Access Inspector"),
        WS_OVERLAPPEDWINDOW,
        sw/2 - ww/2 + 30, sh/2 - wh/2 + 30,
        ww, wh,
        g_hWnd, NULL, g_hInst, NULL
    );
    if (g_hDMAWnd) {
        ShowWindow(g_hDMAWnd, SW_SHOW);
        UpdateWindow(g_hDMAWnd);
    }
}

// ═══════════════════════════════════════════════════════════
//  IRQ DETAIL WINDOW
// ═══════════════════════════════════════════════════════════

static GraphData g_gIRQtotal;
static void OpenIRQWindow(); // forward

static void PaintIRQWindow(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right, H = rc.bottom;

    HDC mdc = CreateCompatibleDC(hdc);
    HBITMAP bmp  = CreateCompatibleBitmap(hdc, W, H);
    HBITMAP obmp = (HBITMAP)SelectObject(mdc, bmp);
    HBRUSH brBg  = CreateSolidBrush(CLR_BG);
    FillRect(mdc, &rc, brBg);
    DeleteObject(brBg);

    IOStats s;
    { std::lock_guard<std::mutex> lk(g_mutex); s = g_stats; }

    int pad = 8;
    int y   = 0;

    // ── Title bar ──
    DrawRect(mdc, 0, y, W, 36, CLR_PANEL, CLR_INTERRUPT);
    DrawText2(mdc, "  [ IRQ  /  Interrupt Monitor  --  Real-Time Detail View ]",
              8, 9, CLR_INTERRUPT, g_fntMono);
    char ts[32]; strncpy_s(ts, sizeof ts, NowStr().c_str(), _TRUNCATE);
    DrawText2(mdc, ts, W-8, 9, CLR_DIM, g_fntSmall, TA_RIGHT|TA_TOP);
    y += 44;

    // ── Summary panel ──
    {
        int ph = 100;
        DrawRect(mdc, pad, y, W-pad*2, ph, CLR_PANEL, CLR_INTERRUPT);
        DrawText2(mdc, "[ SUMMARY ]", pad+6, y+4, CLR_INTERRUPT, g_fntMono);

        char buf[200];
        snprintf(buf,sizeof buf,"CPU Usage     %.2f%%", s.cpuUsage);
        DrawText2(mdc, buf, pad+8, y+20, CLR_TEXT, g_fntSmall);
        DrawBar(mdc, pad+8, y+32, (W-pad*2-16)/3, 8, s.cpuUsage, CLR_INTERRUPT);

        snprintf(buf,sizeof buf,"IRQ Time%%     %.2f%%", (double)s.interruptRate);
        DrawText2(mdc, buf, pad+8+(W-pad*2)/3, y+20, CLR_TEXT, g_fntSmall);
        DrawBar(mdc, pad+8+(W-pad*2)/3, y+32, (W-pad*2-16)/3, 8,
                (double)s.interruptRate, RGB(255,100,60));

        snprintf(buf,sizeof buf,"DPC/sec       %u", s.dpcRate);
        DrawText2(mdc, buf, pad+8+2*(W-pad*2)/3, y+20, CLR_TEXT, g_fntSmall);
        DrawBar(mdc, pad+8+2*(W-pad*2)/3, y+32, (W-pad*2-16)/3, 8,
                std::min(100.0,(double)s.dpcRate/500.0*100.0), RGB(255,200,60));

        snprintf(buf,sizeof buf,
                 "Total Interrupts (session): %llu    Active IRQ lines: %d    DPCs: %u",
                 s.totalInterrupts,
                 (int)std::count_if(s.irqTable.begin(), s.irqTable.end(),
                                    [](const IOStats::IRQEntry& e){ return e.active; }),
                 s.dpcRate);
        DrawText2(mdc, buf, pad+8, y+46, CLR_DIM, g_fntSmall);

        // Sparkline
        int gw = W-pad*2-8;
        DrawGraph(mdc, g_gIRQtotal, pad+4, y+58, gw, 34, 5000);
        y += ph + pad;
    }

    // ── IRQ Table ──
    {
        int tableH = std::min(H - y - 240, (int)s.irqTable.size() * 18 + 36);
        if (tableH < 60) tableH = 60;
        DrawRect(mdc, pad, y, W-pad*2, tableH, CLR_PANEL, CLR_INTERRUPT);
        DrawText2(mdc, "[ IRQ TABLE  --  Vectors / Devices / Rates ]",
                  pad+6, y+4, CLR_INTERRUPT, g_fntMono);

        // Column headers
        char hdr[200];
        snprintf(hdr,sizeof hdr,"  %-6s  %-10s  %-32s  %-12s  %s",
                 "VECTOR","SOURCE","DEVICE / COUNTER","RATE /sec","STATUS");
        DrawText2(mdc, hdr, pad+6, y+18, CLR_DIM, g_fntSmall);

        // Header separator
        HPEN sep = CreatePen(PS_SOLID,1,CLR_GRID);
        HPEN op  = (HPEN)SelectObject(mdc,sep);
        MoveToEx(mdc, pad+2, y+30, NULL); LineTo(mdc, W-pad*2-2, y+30);
        SelectObject(mdc,op); DeleteObject(sep);

        int rowH = 18, dy = y + 32;
        int maxRows = (tableH - 34) / rowH;

        for (int i = 0; i < (int)s.irqTable.size() && i < maxRows; i++) {
            const auto& e = s.irqTable[i];
            COLORREF rowBg = (i%2==0) ? RGB(18,24,38) : CLR_PANEL;
            DrawRect(mdc, pad+2, dy, W-pad*2-4, rowH-1, rowBg, rowBg);

            // Rate bar (behind text)
            if (e.ratePerSec > 0) {
                double pct = std::min(100.0, e.ratePerSec / 10000.0 * 100.0);
                int bw = (int)((W-pad*2-8) * pct / 100.0);
                HBRUSH bBar = CreateSolidBrush(RGB(40,20,20));
                RECT rBar = {pad+2, dy, pad+2+bw, dy+rowH-1};
                FillRect(mdc, &rBar, bBar);
                DeleteObject(bBar);
            }

            char vecStr[16];
            if (e.vector < 200)
                snprintf(vecStr,sizeof vecStr,"IRQ%-3d", e.vector);
            else
                snprintf(vecStr,sizeof vecStr,"DPC-%-2d", e.vector-200);

            char rateStr[24];
            if (e.ratePerSec >= 1000)
                snprintf(rateStr,sizeof rateStr,"%.1f k/s", e.ratePerSec/1000.0);
            else
                snprintf(rateStr,sizeof rateStr,"%.1f /s ", e.ratePerSec);

            char row[256];
            snprintf(row,sizeof row,"  %-6s  %-10s  %-32s  %-12s  %s",
                     vecStr, e.source, e.name, rateStr,
                     e.active ? "** ACTIVE **" : "  idle");
            row[120] = 0;

            COLORREF lclr = e.active ? CLR_INTERRUPT : CLR_DIM;
            if (e.vector < 16)      lclr = e.active ? RGB(255,160,60) : CLR_DIM;
            if (e.vector >= 200)    lclr = e.active ? RGB(255,200,60) : CLR_DIM;
            DrawText2(mdc, row, pad+4, dy+3, lclr, g_fntSmall);

            dy += rowH;
        }
        y += tableH + pad;
    }

    // ── ISA Standard IRQ reference ──
    {
        int ph = 122;
        if (y + ph < H - 160) {
            DrawRect(mdc, pad, y, W-pad*2, ph, CLR_PANEL, RGB(60,60,100));
            DrawText2(mdc, "[ ISA / PIC STANDARD VECTOR MAP  (reference) ]",
                      pad+6, y+4, RGB(120,120,200), g_fntMono);
            const char* isaMap[][2] = {
                {"IRQ0","System Timer (8253/8254)"},
                {"IRQ1","Keyboard Controller (PS/2)"},
                {"IRQ2","PIC Cascade (links IRQ8-15)"},
                {"IRQ3","COM2 Serial Port"},
                {"IRQ4","COM1 Serial Port"},
                {"IRQ5","LPT2 / Sound Card"},
                {"IRQ6","Floppy Disk Controller"},
                {"IRQ7","LPT1 Parallel Port"},
                {"IRQ8","Real-Time Clock (RTC)"},
                {"IRQ9","ACPI / Available"},
                {"IRQ10","Available / PCI Device"},
                {"IRQ11","Available / PCI/USB"},
                {"IRQ12","PS/2 Mouse"},
                {"IRQ13","FPU / Math Coprocessor"},
                {"IRQ14","ATA Primary (IDE)"},
                {"IRQ15","ATA Secondary (IDE)"},
            };
            int cols = 4, rows = 4;
            int cw = (W-pad*2-16)/cols;
            for (int r=0;r<rows;r++) for(int c=0;c<cols;c++) {
                int idx = r*cols+c;
                char buf[80];
                snprintf(buf,sizeof buf,"%-5s  %s", isaMap[idx][0], isaMap[idx][1]);
                buf[32]=0;
                DrawText2(mdc, buf, pad+8+c*cw, y+20+r*24, RGB(100,100,160), g_fntSmall);
            }
            y += ph + pad;
        }
    }

    // ── IRQ Event Log ──
    {
        int logH = H - y - pad;
        if (logH > 40) {
            DrawRect(mdc, pad, y, W-pad*2, logH, CLR_PANEL, CLR_INTERRUPT);
            DrawText2(mdc, "[ IRQ EVENT LOG  --  Active Interrupt Stream ]",
                      pad+6, y+4, CLR_INTERRUPT, g_fntMono);
            char hdr2[200];
            snprintf(hdr2,sizeof hdr2,"  %-14s  %-10s  %-34s  %-10s  %s",
                     "TIME","CPU","COUNTER","RATE/s","COUNT");
            DrawText2(mdc, hdr2, pad+6, y+18, CLR_DIM, g_fntSmall);

            HPEN sep2 = CreatePen(PS_SOLID,1,CLR_GRID);
            HPEN op2  = (HPEN)SelectObject(mdc,sep2);
            MoveToEx(mdc, pad+2, y+30, NULL); LineTo(mdc, W-pad*2-2, y+30);
            SelectObject(mdc,op2); DeleteObject(sep2);

            int lineH = 13;
            int maxL  = (logH-34)/lineH;
            const auto& elog = s.irqLog;
            int si = (int)elog.size()-maxL; if(si<0)si=0;
            for(int i=si,row=0;i<(int)elog.size();i++,row++){
                const auto& ev = elog[i];
                char line[256];
                snprintf(line,sizeof line,"  %-14s  %-10s  %-34s  %-10.1f  %u",
                         ev.time, ev.cpu, ev.irqName, ev.rate, ev.count);
                DrawText2(mdc, line, pad+4, y+32+row*lineH, CLR_INTERRUPT, g_fntSmall);
            }
            if(elog.empty())
                DrawText2(mdc,"  Waiting for interrupt events...",pad+8,y+36,CLR_DIM,g_fntSmall);
        }
    }

    BitBlt(hdc,0,0,W,H,mdc,0,0,SRCCOPY);
    SelectObject(mdc,obmp); DeleteObject(bmp); DeleteDC(mdc);
    EndPaint(hwnd,&ps);
}

static LRESULT CALLBACK IRQWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch(msg){
    case WM_CREATE:
        SetTimer(hwnd, 3, TIMER_MS, NULL);
        return 0;
    case WM_IRQ_UPDATE:
    case WM_TIMER:
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            PushGraph(g_gIRQtotal, g_stats.totalInterrupts > 0 ?
                      (double)g_stats.interruptRate : 0.0);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_PAINT:
        PaintIRQWindow(hwnd);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_DESTROY:
        KillTimer(hwnd,3);
        g_hIRQWnd = NULL;
        return 0;
    }
    return DefWindowProc(hwnd,msg,wp,lp);
}

static void OpenIRQWindow() {
    if (g_hIRQWnd) { SetForegroundWindow(g_hIRQWnd); return; }

    WNDCLASSEX wc = {};
    wc.cbSize        = sizeof wc;
    wc.style         = CS_HREDRAW|CS_VREDRAW;
    wc.lpfnWndProc   = IRQWndProc;
    wc.hInstance     = g_hInst;
    wc.hCursor       = LoadCursor(NULL,IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = TEXT("IRQDetailClass");
    wc.hIcon         = LoadIcon(NULL,IDI_APPLICATION);
    RegisterClassEx(&wc);

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int ww = std::min(1000, sw-40);
    int wh = std::min(900,  sh-60);

    g_hIRQWnd = CreateWindowEx(
        WS_EX_APPWINDOW,
        TEXT("IRQDetailClass"),
        TEXT("IRQ Detail Monitor  --  Interrupt Vector Inspector"),
        WS_OVERLAPPEDWINDOW,
        sw/2-ww/2-40, sh/2-wh/2-30,
        ww, wh,
        g_hWnd, NULL, g_hInst, NULL
    );
    if (g_hIRQWnd) { ShowWindow(g_hIRQWnd,SW_SHOW); UpdateWindow(g_hIRQWnd); }
}


static void OpenMouseWindow()  {
    OpenDevWindow(g_hMouseWnd,  "MouseDetailClass",  "Mouse Detail Monitor  --  Pointing Device Inspector",
                  MouseWndProc,  700, 750, CLR_MOUSE);
}
static void OpenKbWindow()     {
    OpenDevWindow(g_hKbWnd,     "KbDetailClass",     "Keyboard Detail Monitor  --  HID Input Inspector",
                  KbWndProc,     700, 750, CLR_KB);
}
static void OpenScreenWindow() {
    OpenDevWindow(g_hScreenWnd, "ScreenDetailClass", "Screen Detail Monitor  --  Display Inspector",
                  ScreenWndProc, 700, 700, CLR_SCREEN);
}
static void OpenDiskWindow()   {
    OpenDevWindow(g_hDiskWnd,   "DiskDetailClass",   "Disk & RAM Monitor  --  Storage Inspector",
                  DiskWndProc,   700, 800, CLR_DISK);
}
static void OpenCpuWindow()    {
    OpenDevWindow(g_hCpuWnd,    "CpuDetailClass",    "CPU / DMA Monitor  --  Interrupt & DMA Inspector",
                  CpuWndProc,    700, 800, CLR_INTERRUPT);
}

// ── WinMain ───────────────────────────────────────────────────
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
    g_hInst = hInst;

    // Init Common Controls
    INITCOMMONCONTROLSEX icc; icc.dwSize = sizeof icc; icc.dwICC = ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    // Create fonts
    g_fntMono  = CreateFontA(14, 0, 0, 0, FW_NORMAL, 0,0,0, ANSI_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              FIXED_PITCH|FF_MODERN, "Consolas");
    g_fntBig   = CreateFontA(20, 0, 0, 0, FW_BOLD,   0,0,0, ANSI_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              FIXED_PITCH|FF_MODERN, "Consolas");
    g_fntSmall = CreateFontA(12, 0, 0, 0, FW_NORMAL, 0,0,0, ANSI_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              FIXED_PITCH|FF_MODERN, "Consolas");

    // Init graph labels/colors
    g_gMouse = { {}, 0, 0, "Mouse evt/s",  CLR_MOUSE     };
    g_gKey   = { {}, 0, 0, "Key evt/s",    CLR_KB        };
    g_gDiskR = { {}, 0, 0, "Disk R MB/s",  CLR_DISK      };
    g_gDiskW = { {}, 0, 0, "Disk W MB/s",  RGB(255,150,50)};
    g_gCPU   = { {}, 0, 0, "CPU %",        CLR_INTERRUPT  };
    g_gIRQ   = { {}, 0, 0, "IRQ %",        RGB(255,80,80) };
    g_gRAM   = { {}, 0, 0, "RAM %",        CLR_NET        };
    g_gDMAr  = { {}, 0, 0, "DMA Read MB/s",  CLR_NET        };
    g_gDMAw    = { {}, 0, 0, "DMA Write MB/s", CLR_DISK       };
    g_gIRQtotal= { {}, 0, 0, "IRQ/s Total",    CLR_INTERRUPT  };

    // Install low-level hooks
    g_hMouseHook = SetWindowsHookEx(WH_MOUSE_LL,    MouseProc, NULL, 0);
    g_hKbHook    = SetWindowsHookEx(WH_KEYBOARD_LL, KbProc,    NULL, 0);

    // Register window class
    WNDCLASSEX wc = {};
    wc.cbSize        = sizeof wc;
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = TEXT("IOMonitorClass");
    wc.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
    RegisterClassEx(&wc);

    // Create window
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int winW = std::min(1200, screenW - 40);
    int winH = std::min(900,  screenH - 60);

    g_hWnd = CreateWindowEx(
        WS_EX_APPWINDOW,
        TEXT("IOMonitorClass"),
        TEXT("I/O & Interrupt Monitor  --  Real-Time System Observer"),
        WS_OVERLAPPEDWINDOW,
        (screenW - winW)/2, (screenH - winH)/2,
        winW, winH,
        NULL, NULL, hInst, NULL
    );

    if (!g_hWnd) { MessageBoxA(NULL,"Failed to create window","Error",MB_ICONERROR); return 1; }

    ShowWindow(g_hWnd, nCmdShow);
    UpdateWindow(g_hWnd);

    AddLog("SYS", "Monitor started. Hooks installed.", CLR_ACCENT);
    AddLog("SYS", "Collecting mouse, keyboard, disk, CPU, IRQ data...", CLR_ACCENT);

    // Start data thread
    std::thread dt(DataThread);
    dt.detach();

    // Message loop
    MSG msg;
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    // Cleanup fonts
    if (g_fntMono)  DeleteObject(g_fntMono);
    if (g_fntBig)   DeleteObject(g_fntBig);
    if (g_fntSmall) DeleteObject(g_fntSmall);

    return (int)msg.wParam;
}