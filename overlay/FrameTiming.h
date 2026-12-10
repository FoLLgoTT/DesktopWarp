#pragma once

#include <Windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Stutter diagnostics, written to the log (--log). For every frame warped because the desktop changed it measures the
// time from the desktop update (DWM) until the GPU has finished the warp. If that is longer than 90 % of a refresh,
// the frame most likely missed the next composition and was shown one refresh late. Also counts desktop updates that
// came later than one refresh after the previous one (the program, e.g. the video renderer, or DWM was late) and
// writes a summary once a minute and when the overlay is closed or rebuilt.
class FrameTiming
{
public:
    FrameTiming() = default;
    ~FrameTiming();
    FrameTiming(const FrameTiming&) = delete;
    FrameTiming& operator=(const FrameTiming&) = delete;

    // Without ID3D11Fence (Windows 10 1703) only the CPU side is measured.
    void Init(ID3D11Device* device, ID3D11DeviceContext* context);

    // After AcquireNextFrame: info of the frame, QPC when it was acquired, whether the desktop changed.
    void OnCapture(const DXGI_OUTDUPL_FRAME_INFO& info, LONGLONG acquired, bool changed);
    // Before the draw calls: starts the GPU timestamps of the warp (pure GPU time, reported in the summary).
    void OnDrawStart();
    // After the draw calls, before Present: marks the end of the warp on the GPU.
    void OnDrawn();
    // After Present of a frame that showed a desktop change (QPC values).
    void OnPresent(LONGLONG renderStart, LONGLONG presentStart, LONGLONG presentEnd);

    static LONGLONG Now();
    static double Ms(LONGLONG ticks);

private:
    struct Frame
    {
        UINT64 drawnFence = 0;      // signaled when the warp is drawn
        UINT64 presentFence = 0;    // signaled after the GPU part of Present
        LONGLONG desktop = 0;       // DWM presented the desktop update
        LONGLONG acquired = 0;
        LONGLONG renderStart = 0;
        LONGLONG presentStart = 0;
        LONGLONG presentEnd = 0;
    };

    void WaitThread();
    void CheckDesktopGap();  // guarded by m_mutex
    void Evaluate(const Frame& frame, LONGLONG drawn, LONGLONG presented);
    LONGLONG WaitFence(UINT64 value);
    UINT64 m_drawnFence = 0;         // render thread: fence value of the frame being rendered, 0 = none
    static LONGLONG QueryPeriod();           // DWM refresh period in QPC ticks, 0 = unknown
    void WriteSummary();                     // guarded by m_mutex
    bool LogLine(const std::wstring& text);  // guarded by m_mutex, rate limited, queued for FlushLog
    // Writes the queued lines and updates the refresh period outside of m_mutex, so that slow log output never holds
    // up the render thread waiting for the mutex. Call without holding m_mutex.
    void FlushLog();

    struct TimestampQueries
    {
        Microsoft::WRL::ComPtr<ID3D11Query> disjoint, begin, end;
        bool pending = false;  // issued, result not read yet
    };
    void CollectTimestamps();

    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_immediate;  // render thread only
    TimestampQueries m_queries[4];
    int m_queryIndex = 0;
    bool m_queryActive = false;

    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> m_context;
    Microsoft::WRL::ComPtr<ID3D11Fence> m_fence;
    UINT64 m_fenceValue = 0;
    HANDLE m_event = nullptr;
    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<Frame> m_pending;
    bool m_stop = false;

    // render thread
    LONGLONG m_desktop = 0;          // desktop update of the frame being rendered, 0 = no desktop change
    LONGLONG m_acquired = 0;
    LONGLONG m_lastDesktop = 0;
    unsigned m_steadyUpdates = 0;    // desktop updates at every refresh in a row

    // statistics (guarded by m_mutex)
    LONGLONG m_period = 0;           // refresh period in QPC ticks
    LONGLONG m_summaryStart = 0;
    unsigned m_frames = 0;
    unsigned m_late = 0;
    unsigned m_tight = 0;            // more than 3/4 of a refresh
    unsigned m_desktopGaps = 0;
    unsigned m_lateStreak = 0;       // late frames in a row
    double m_latencySum = 0.0;
    double m_latencyMax = 0.0;
    double m_drawMax = 0.0;          // from the start of drawing until the GPU finished the warp (including waits)
    double m_gpuSum = 0.0;           // pure GPU time of the warp (timestamps)
    double m_gpuMax = 0.0;
    unsigned m_gpuCount = 0;
    double m_presentWaitMax = 0.0;   // Present call blocked
    unsigned m_linesThisMinute = 0;
    LONGLONG m_minuteStart = 0;
    std::vector<std::wstring> m_logLines;  // written by FlushLog
    bool m_periodUpdate = false;           // FlushLog queries the refresh period again
};

// Logs the time of a section of the render loop if it took longer than thresholdMs (rate limited).
class SlowSection
{
public:
    explicit SlowSection(const wchar_t* name, double thresholdMs = 4.0);
    ~SlowSection();
    SlowSection(const SlowSection&) = delete;
    SlowSection& operator=(const SlowSection&) = delete;

private:
    const wchar_t* m_name;
    double m_threshold;
    LONGLONG m_start;
};
