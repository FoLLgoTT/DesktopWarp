#include "FrameTiming.h"

#include "Log.h"

#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <iterator>

namespace
{
    LONGLONG Frequency()
    {
        static const LONGLONG frequency = [] {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return f.QuadPart;
        }();
        return frequency;
    }

    constexpr unsigned kMaxLinesPerMinute = 30;
    constexpr double kSummarySeconds = 60.0;
    constexpr unsigned kSteadyUpdates = 24;  // desktop updates at every refresh before a gap counts as a glitch

    std::wstring Format(const wchar_t* format, ...)
    {
        wchar_t buffer[512];
        va_list args;
        va_start(args, format);
        vswprintf_s(buffer, format, args);
        va_end(args);
        return buffer;
    }
}

LONGLONG FrameTiming::Now()
{
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

double FrameTiming::Ms(LONGLONG ticks)
{
    return static_cast<double>(ticks) * 1000.0 / static_cast<double>(Frequency());
}

FrameTiming::~FrameTiming()
{
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_all();
    if (m_event)
        SetEvent(m_event);
    if (m_thread.joinable())
        m_thread.join();
    if (m_event)
        CloseHandle(m_event);
    if (m_summaryStart != 0)
    {
        {
            std::lock_guard lock(m_mutex);
            WriteSummary();
            m_periodUpdate = false;
        }
        FlushLog();
    }
}

void FrameTiming::Init(ID3D11Device* device, ID3D11DeviceContext* context)
{
    {
        const LONGLONG period = QueryPeriod();
        std::lock_guard lock(m_mutex);
        m_period = period;
        m_summaryStart = m_minuteStart = Now();
    }

    m_immediate = context;
    for (auto& q : m_queries)
    {
        D3D11_QUERY_DESC desc{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        device->CreateQuery(&desc, &q.disjoint);
        desc.Query = D3D11_QUERY_TIMESTAMP;
        device->CreateQuery(&desc, &q.begin);
        device->CreateQuery(&desc, &q.end);
    }

    Microsoft::WRL::ComPtr<ID3D11Device5> device5;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device5))) && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&m_context))) &&
        SUCCEEDED(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence))))
    {
        m_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (m_event)
            m_thread = std::thread(&FrameTiming::WaitThread, this);
    }
    if (!m_thread.joinable())
    {
        m_fence.Reset();
        m_context.Reset();
        Log(L"Frame timing: no GPU fence available, only the CPU side of the frames is measured.");
    }
}

LONGLONG FrameTiming::QueryPeriod()
{
    DWM_TIMING_INFO info{};
    info.cbSize = sizeof(info);
    if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &info)) && info.qpcRefreshPeriod > 0)
        return static_cast<LONGLONG>(info.qpcRefreshPeriod);
    return 0;
}

void FrameTiming::FlushLog()
{
    std::vector<std::wstring> lines;
    bool periodUpdate;
    {
        std::lock_guard lock(m_mutex);
        lines.swap(m_logLines);
        periodUpdate = m_periodUpdate;
        m_periodUpdate = false;
    }
    for (const auto& line : lines)
        Log(line);
    if (periodUpdate)
    {
        const LONGLONG period = QueryPeriod();
        if (period > 0)
        {
            std::lock_guard lock(m_mutex);
            m_period = period;
        }
    }
}

bool FrameTiming::LogLine(const std::wstring& text)
{
    const LONGLONG now = Now();
    if (Ms(now - m_minuteStart) >= 60000.0)
    {
        m_minuteStart = now;
        m_linesThisMinute = 0;
    }
    if (++m_linesThisMinute > kMaxLinesPerMinute)
        return false;
    m_logLines.push_back(text + (m_linesThisMinute == kMaxLinesPerMinute ? L" (further lines this minute suppressed)" : L""));
    return true;
}

void FrameTiming::OnCapture(const DXGI_OUTDUPL_FRAME_INFO& info, LONGLONG acquired, bool changed)
{
    if (!changed || info.LastPresentTime.QuadPart == 0)
        return;
    m_desktop = info.LastPresentTime.QuadPart;
    m_acquired = acquired;

    {
        std::lock_guard lock(m_mutex);
        CheckDesktopGap();
    }
    FlushLog();
}

void FrameTiming::CheckDesktopGap()
{
    if (m_lastDesktop != 0 && m_period > 0)
    {
        const double refreshes = static_cast<double>(m_desktop - m_lastDesktop) / static_cast<double>(m_period);
        unsigned& steady = m_steadyUpdates;
        if (refreshes < 1.5)
        {
            ++steady;
        }
        else
        {
            // Only meaningful while the desktop changed at every refresh before (video at the refresh rate): then a
            // longer gap means that the program (e.g. the video renderer) or DWM missed a refresh.
            if (steady >= kSteadyUpdates && refreshes < 4.5)
            {
                ++m_desktopGaps;
                LogLine(Format(L"Frame timing: the desktop was not updated for %.0f refreshes (%.1f ms) after %u updates at "
                               L"every refresh: the program or DWM was late, not DesktopWarp.",
                               refreshes, Ms(m_desktop - m_lastDesktop), steady));
            }
            steady = 0;
        }
    }
    m_lastDesktop = m_desktop;
}

void FrameTiming::CollectTimestamps()
{
    for (auto& q : m_queries)
    {
        if (!q.pending)
            continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
        if (m_immediate->GetData(q.disjoint.Get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        UINT64 begin = 0, end = 0;
        if (m_immediate->GetData(q.begin.Get(), &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
            m_immediate->GetData(q.end.Get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        q.pending = false;
        if (disjoint.Disjoint || disjoint.Frequency == 0 || end < begin)
            continue;
        const double ms = static_cast<double>(end - begin) * 1000.0 / static_cast<double>(disjoint.Frequency);
        std::lock_guard lock(m_mutex);
        m_gpuSum += ms;
        m_gpuMax = std::max(m_gpuMax, ms);
        ++m_gpuCount;
    }
}

void FrameTiming::OnDrawStart()
{
    m_queryActive = false;
    if (!m_immediate)
        return;
    CollectTimestamps();
    auto& q = m_queries[m_queryIndex];
    if (q.pending || !q.disjoint || !q.begin || !q.end)
        return;  // results of this set not read yet
    m_immediate->Begin(q.disjoint.Get());
    m_immediate->End(q.begin.Get());
    m_queryActive = true;
}

void FrameTiming::OnDrawn()
{
    if (m_queryActive)
    {
        auto& q = m_queries[m_queryIndex];
        m_immediate->End(q.end.Get());
        m_immediate->End(q.disjoint.Get());
        q.pending = true;
        m_queryIndex = (m_queryIndex + 1) % static_cast<int>(std::size(m_queries));
        m_queryActive = false;
    }
    m_drawnFence = 0;
    if (m_desktop == 0 || !m_fence)
        return;
    m_drawnFence = ++m_fenceValue;
    m_context->Signal(m_fence.Get(), m_drawnFence);
}

void FrameTiming::OnPresent(LONGLONG renderStart, LONGLONG presentStart, LONGLONG presentEnd)
{
    if (m_desktop == 0)
        return;  // rendered for another reason (mouse pointer, settings), no desktop update to measure from
    Frame frame;
    frame.desktop = m_desktop;
    frame.acquired = m_acquired;
    frame.renderStart = renderStart;
    frame.presentStart = presentStart;
    frame.presentEnd = presentEnd;
    m_desktop = 0;
    if (m_fence && m_drawnFence != 0)
    {
        frame.drawnFence = m_drawnFence;
        frame.presentFence = ++m_fenceValue;
        m_drawnFence = 0;
        m_context->Signal(m_fence.Get(), frame.presentFence);
        m_context->Flush();
        {
            std::lock_guard lock(m_mutex);
            m_pending.push_back(frame);
        }
        m_wake.notify_one();
    }
    else
    {
        {
            std::lock_guard lock(m_mutex);
            Evaluate(frame, presentEnd, presentEnd);
        }
        FlushLog();
    }
}

LONGLONG FrameTiming::WaitFence(UINT64 value)
{
    if (m_fence->GetCompletedValue() < value && SUCCEEDED(m_fence->SetEventOnCompletion(value, m_event)))
        WaitForSingleObject(m_event, 1000);
    return Now();
}

void FrameTiming::WaitThread()
{
    for (;;)
    {
        Frame frame;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this] { return m_stop || !m_pending.empty(); });
            if (m_stop)
                return;
            frame = m_pending.front();
            m_pending.pop_front();
        }
        const LONGLONG drawn = WaitFence(frame.drawnFence);
        const LONGLONG presented = WaitFence(frame.presentFence);
        {
            std::lock_guard lock(m_mutex);
            if (m_stop)
                return;
            Evaluate(frame, drawn, presented);
        }
        FlushLog();
    }
}

void FrameTiming::Evaluate(const Frame& f, LONGLONG drawn, LONGLONG presented)
{
    const double latency = Ms(drawn - f.desktop);
    const double period = Ms(m_period);
    const double draw = Ms(drawn - f.renderStart);
    const double presentWait = Ms(f.presentEnd - f.presentStart);
    ++m_frames;
    m_latencySum += latency;
    m_latencyMax = std::max(m_latencyMax, latency);
    m_drawMax = std::max(m_drawMax, draw);
    m_presentWaitMax = std::max(m_presentWaitMax, presentWait);

    // DWM composes shortly before the refresh: a frame drawn later than 90 % of a refresh after the desktop update
    // most likely missed the next composition. A Present that blocks for most of a refresh means that the previous
    // frame was still waiting to be shown, i.e. it was late.
    const bool late = period > 0.0 && latency > 0.9 * period;
    const bool blocked = period > 0.0 && presentWait > 0.5 * period;
    if (late || blocked)
    {
        ++m_late;
        // Only the first frame of a series is logged in detail, the end of the series with its length.
        if (m_lateStreak++ == 0)
            LogLine(Format(L"Frame timing: %s: warp done %.1f ms after the desktop update (refresh %.1f ms): captured after "
                           L"%.1f, drawing started after %.1f, %s %.1f ms later, Present blocked %.1f ms, its GPU part done %.1f ms later.",
                           late ? L"late frame" : L"previous frame was late (Present blocked)", latency, period,
                           Ms(f.acquired - f.desktop), Ms(f.renderStart - f.desktop),
                           m_fence ? L"GPU finished the warp (including waiting for the GPU)" : L"drawing (CPU only) finished",
                           draw, presentWait, Ms(presented - f.presentEnd)));
    }
    else
    {
        if (m_lateStreak > 1)
            LogLine(Format(L"Frame timing: back in time after %u late frames in a row.", m_lateStreak));
        m_lateStreak = 0;
        if (period > 0.0 && latency > 0.75 * period)
            ++m_tight;
    }

    if (Ms(Now() - m_summaryStart) >= kSummarySeconds * 1000.0)
        WriteSummary();
}

void FrameTiming::WriteSummary()
{
    const LONGLONG now = Now();
    if (m_frames > 0)
    {
        m_logLines.push_back(Format(L"Frame timing (last %.0f s): %u frames, refresh %.2f ms, desktop update to warp done avg %.1f / max %.1f "
                   L"ms, warp incl. waiting max %.1f ms, pure GPU time of the warp avg %.2f / max %.2f ms, Present blocked max "
                   L"%.1f ms, late %u, tight (> 3/4 refresh) %u, desktop gaps %u.",
                   Ms(now - m_summaryStart) / 1000.0, m_frames, Ms(m_period), m_latencySum / m_frames, m_latencyMax, m_drawMax,
                   m_gpuCount ? m_gpuSum / m_gpuCount : 0.0, m_gpuMax, m_presentWaitMax, m_late, m_tight, m_desktopGaps));
    }
    m_summaryStart = now;
    m_frames = m_late = m_tight = m_desktopGaps = m_gpuCount = 0;
    m_latencySum = m_latencyMax = m_drawMax = m_presentWaitMax = m_gpuSum = m_gpuMax = 0.0;
    m_periodUpdate = true;
}

SlowSection::SlowSection(const wchar_t* name, double thresholdMs) : m_name(name), m_threshold(thresholdMs), m_start(FrameTiming::Now())
{
}

SlowSection::~SlowSection()
{
    const double ms = FrameTiming::Ms(FrameTiming::Now() - m_start);
    if (ms <= m_threshold)
        return;
    static std::atomic<LONGLONG> minuteStart{ 0 };
    static std::atomic<unsigned> lines{ 0 };
    const LONGLONG now = FrameTiming::Now();
    if (FrameTiming::Ms(now - minuteStart.load()) >= 60000.0)
    {
        minuteStart = now;
        lines = 0;
    }
    if (++lines <= kMaxLinesPerMinute)
        Log(Format(L"Frame timing: %s took %.1f ms (blocks the render loop).", m_name, ms));
}
