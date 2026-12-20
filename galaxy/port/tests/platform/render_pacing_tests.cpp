#include "platform/render_pacing.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using galaxy::platform::RenderPacer;
namespace {
void require(bool value, const char* why) {
    if (!value) { std::fprintf(stderr, "render pacing: %s\n", why); std::abort(); }
}
constexpr std::uint64_t ms = 1000000;
// Runs frames back to back against the retraces, costing drawn and logic-only frames as given: one that
// starts a retrace or more behind is late. Returns the drawn ('D') and logic-only ('-') pattern.
double behind = 0;
std::string run(RenderPacer& pacer, unsigned frames, std::uint64_t drawn, std::uint64_t logic) {
    std::string pattern;
    for (unsigned i = 0; i < frames; ++i) {
        const bool draw = pacer.begin_frame(behind < 16683333);
        pattern += draw ? 'D' : '-';
        pacer.end_frame(draw ? drawn : logic);
        // The main loop drops what it is more than a few retraces behind.
        behind = std::clamp(behind + double(draw ? drawn : logic) - 16683333, 0.0, 4 * 16683333.0);
    }
    return pattern;
}
}

int main() {
    {
        RenderPacer pacer;
        auto frame = [&](bool on_time) {
            const bool draw = pacer.begin_frame(on_time);
            pacer.end_frame(5 * ms);
            return draw && pacer.consecutive_draws();
        };
        require(!frame(true) && frame(true), "the second full-rate picture may reuse effects");
        require(!frame(false) && !frame(true) && frame(true), "a missed picture breaks effect continuity");
        pacer.plan_logic_frame();
        require(!frame(true) && !frame(true) && frame(true), "fast-forward breaks effect continuity");
        pacer.set_min_interval(2);
        require(!frame(true) && !frame(true), "a slower cadence cannot repeat effects");
    }
    {
        RenderPacer pacer; behind = 0;
        require(run(pacer, 120, 10 * ms, 6 * ms) == std::string(120, 'D') && pacer.interval() == 1,
                "frames that fit draw every retrace");
    }
    {
        RenderPacer pacer; behind = 0;
        run(pacer, 240, 24 * ms, 8 * ms);
        require(pacer.interval() == 2, "drawn frames well over a retrace lengthen the interval");
        const auto steady = run(pacer, 240, 24 * ms, 8 * ms);
        for (std::size_t i = 0; i < steady.size(); ++i)
            require(steady[i] == (steady[0] == 'D' ? "D-" : "-D")[i % 2], "a fitting interval keeps a steady cadence");
    }
    {
        RenderPacer pacer; behind = 0;
        run(pacer, 240, 20 * ms, 8 * ms);
        const auto pattern = run(pacer, 240, 20 * ms, 8 * ms);
        const auto drawn = std::count(pattern.begin(), pattern.end(), 'D');
        require(drawn >= 160 && drawn < 200 && pacer.interval() == 1, "frames somewhat over a retrace keep the interval and skip drawing now and then");
    }
    {
        RenderPacer pacer; behind = 0;
        run(pacer, 240, 24 * ms, 8 * ms);
        require(pacer.interval() == 2, "overload before display-limited recovery");
        run(pacer, 180, 16683333, 4 * ms);
        require(pacer.interval() == 1 && run(pacer, 3700, 16683333, 4 * ms) == std::string(3700, 'D'),
                "a draw that waits out the retrace recovers and holds full rate");
    }
    {
        RenderPacer pacer; behind = 0;
        unsigned draws = 0, changes = 0;
        for (unsigned i = 0; i < 4000; ++i) {
            const unsigned before = pacer.interval();
            const bool draw = pacer.begin_frame(behind < 16683333);
            const auto busy = draw ? (++draws % 4 ? 6 : 80) * ms : 4 * ms;
            pacer.end_frame(busy);
            behind = std::clamp(behind + double(busy) - 16683333, 0.0, 4 * 16683333.0);
            changes += before != pacer.interval();
        }
        require(changes == 1 && pacer.interval() == 2, "a recurring expensive draw settles without repeated trials");
        run(pacer, 180, 12 * ms, 4 * ms);
        require(pacer.interval() == 1, "full rate resumes when the recurring spikes stop");
    }
    {
        RenderPacer pacer; behind = 0;
        run(pacer, 240, 25 * ms, 8 * ms);
        require(pacer.interval() == 2, "slower workload initially needs two retraces");
        unsigned changes = 0;
        for (unsigned i = 0; i < 4000; ++i) {
            const unsigned before = pacer.interval();
            run(pacer, 1, 23 * ms, 8 * ms);
            changes += before != pacer.interval();
        }
        require(changes == 2 && pacer.interval() == 2, "a failed trial sets a new cost baseline");
    }
    {
        // Waits for the display fill the retrace: the frame's time is its whole length, but none is late.
        RenderPacer pacer; behind = 0;
        for (unsigned i = 0; i < 600; ++i) { pacer.begin_frame(true); pacer.end_frame(19 * ms); }
        require(pacer.interval() == 1, "time waited for the display does not lengthen the interval");
        run(pacer, 240, 24 * ms, 8 * ms);
        require(pacer.interval() == 2, "overload interrupts display-limited drawing");
        for (unsigned i = 0; i < 600; ++i) {
            const bool draw = pacer.begin_frame(true);
            pacer.end_frame((draw ? 19 : 4) * ms);
        }
        require(pacer.interval() == 1, "a lower cost with display waits gets a full-rate trial");
    }
    {
        RenderPacer pacer; behind = 0;
        run(pacer, 900, 31 * ms, 13 * ms);
        require(pacer.interval() == RenderPacer::max_interval, "costs beyond every interval keep the longest");
        const auto steady = run(pacer, 40, 31 * ms, 13 * ms);
        require(steady.find("DD") == std::string::npos && steady.find("D-D") == std::string::npos &&
                steady.find("D--D") == std::string::npos && steady.find("D----") == std::string::npos &&
                steady.find("D---D") != std::string::npos, "the longest interval draws one frame in four");
    }
    {
        RenderPacer pacer; behind = 0;
        run(pacer, 240, 24 * ms, 8 * ms);
        require(pacer.interval() == 2, "interval before the late frame");
        while (!pacer.begin_frame(true)) pacer.end_frame(8 * ms);
        pacer.end_frame(20 * ms);
        require(!pacer.begin_frame(true), "the frame after a draw runs logic only");
        pacer.end_frame(8 * ms);
        require(!pacer.begin_frame(false), "a late frame skips drawing");
        pacer.end_frame(8 * ms);
        require(!pacer.begin_frame(false), "a second late frame skips drawing");
        pacer.end_frame(8 * ms);
        require(pacer.begin_frame(false), "the fourth frame draws even when late");
        pacer.end_frame(20 * ms);
    }
    {
        RenderPacer pacer; behind = 0;
        run(pacer, 240, 24 * ms, 8 * ms);
        unsigned frames = 0;
        while (pacer.interval() == 2 && frames < 1000) { run(pacer, 1, 12 * ms, 4 * ms); ++frames; }
        require(pacer.interval() == 1 && frames >= 60 && frames < 120, "headroom shortens the interval after a second");
        run(pacer, 240, 24 * ms, 8 * ms);
        require(pacer.interval() == 2, "a shortening that no longer fits is undone");
        frames = 0;
        while (pacer.interval() == 2 && frames < 1000) { run(pacer, 1, 12 * ms, 4 * ms); ++frames; }
        require(pacer.interval() == 1 && frames >= 120, "an undone shortening waits longer the next time");
    }
    {
        RenderPacer pacer; behind = 0;
        run(pacer, 120, 10 * ms, 6 * ms);
        pacer.begin_frame(true);
        pacer.end_frame(1000 * ms);
        require(run(pacer, 60, 10 * ms, 6 * ms) == std::string(60, 'D') && pacer.interval() == 1,
                "one stall does not change the cadence");
    }
    {
        // Stages load in long stalls; the level after them is light.
        RenderPacer pacer; behind = 0;
        for (unsigned load = 0; load < 6; ++load) {
            run(pacer, 12, 60 * ms, 20 * ms);
            run(pacer, 600, 10 * ms, 6 * ms);
            require(pacer.interval() == 1, "loading a stage does not slow the level after it");
        }
        run(pacer, 2000, 24 * ms, 8 * ms);
        unsigned frames = 0;
        while (pacer.interval() == 2 && frames < 4000) { run(pacer, 1, 12 * ms, 4 * ms); ++frames; }
        require(pacer.interval() == 1 && frames <= 620, "a light room gets its full rate back within ten seconds");
    }
    {
        RenderPacer pacer(2); behind = 0;
        require(run(pacer, 60, 5 * ms, 3 * ms).find("DD") == std::string::npos && pacer.interval() == 2,
                "the configured minimum interval holds");
    }
    {
        RenderPacer pacer; behind = 0;
        pacer.end_frame(1000 * ms);
        require(run(pacer, 10, 10 * ms, 6 * ms) == std::string(10, 'D'), "an end without a begun frame is ignored");
        pacer.begin_frame(true);
        pacer.end_frame(10 * ms);
        pacer.end_frame(1000 * ms);
        require(run(pacer, 10, 10 * ms, 6 * ms) == std::string(10, 'D'), "a second end for one frame is ignored");
    }
    {
        RenderPacer pacer(2); behind = 0;
        require(!pacer.begin_frame(true) && pacer.prepare_next_frame(), "the frame before a draw is prepared");
        require(pacer.begin_frame(true) && !pacer.prepare_next_frame(), "a drawn frame at interval 2 skips preparation");
        require(!pacer.begin_frame(true) && pacer.prepare_next_frame() && pacer.begin_frame(true),
                "preparation resumes for the frame before the next draw");
    }
    {
        // Cheap frames shorten the interval from 2 to 1; a frame after a skipped preparation
        // never draws, including the first one after the shortening.
        RenderPacer pacer; behind = 0;
        run(pacer, 240, 24 * ms, 8 * ms);
        bool unprepared = false, shortened = false;
        for (unsigned i = 0; i < 400; ++i) {
            const bool draw = pacer.begin_frame(true);
            require(!(unprepared && draw), "a frame after a skipped preparation does not draw");
            unprepared = !pacer.prepare_next_frame();
            pacer.end_frame(draw ? 12 * ms : 4 * ms);
            shortened |= pacer.interval() == 1;
        }
        require(shortened, "the interval shortened during the preparation test");
    }
    {
        RenderPacer pacer(2); behind = 0;
        pacer.begin_frame(true);
        pacer.begin_frame(true);
        bool other = false;
        std::thread([&] { other = pacer.prepare_next_frame(); }).join();
        require(other && !pacer.prepare_next_frame(), "only the frame thread skips preparation");
    }
    {
        RenderPacer pacer; behind = 0;
        run(pacer, 60, 10 * ms, 6 * ms);
        for (unsigned i = 0; i < 30; ++i) {
            pacer.plan_logic_frame();
            require(!pacer.prepare_next_frame(), "a planned logic-only frame skips preparation");
            require(!pacer.begin_frame(true), "a planned logic-only frame does not draw");
            pacer.end_frame(1000 * ms);
        }
        require(pacer.interval() == 1 && run(pacer, 10, 10 * ms, 6 * ms) == std::string(10, 'D'),
                "planned logic-only frames leave the cadence and the averages as they were");
    }
    {
        RenderPacer pacer(2); behind = 0;
        pacer.begin_frame(true);
        require(pacer.begin_frame(true), "the cadence draws before the planned frame");
        pacer.plan_logic_frame();
        require(!pacer.begin_frame(true), "the planned frame runs logic only");
        require(!pacer.prepare_next_frame() && !pacer.begin_frame(true), "the cadence resumes where it was");
        require(pacer.prepare_next_frame() && pacer.begin_frame(true), "and draws at its turn");
    }
    std::puts("render pacing contracts passed");
}
