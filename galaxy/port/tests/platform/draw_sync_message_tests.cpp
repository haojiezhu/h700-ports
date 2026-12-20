#include "Game/System/DrawSyncManager.hpp"
#include "platform/native_clock.hpp"
#include "platform/native_threads.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

namespace {
void require(bool value, const char* reason) {
    if (!value) {
        std::fprintf(stderr, "DrawSync message contract failed: %s\n", reason);
        std::abort();
    }
}
struct Control {
    bool enable;
    void* pointer;
    std::thread::id caller;
};
std::mutex controls_mutex;
std::vector<Control> controls;
std::atomic<GXDrawSyncCallback> callback{nullptr};
void* next_write = nullptr;
bool fifo_available = true;
unsigned flushes = 0, fifo_queries = 0, pointer_queries = 0;
std::vector<Control> snapshot() {
    std::lock_guard<std::mutex> lock(controls_mutex);
    return controls;
}
void settled(DrawSyncManager& manager) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    for (;;) {
        const auto token = OSDisableInterrupts();
        const bool waiting = manager.mThread.queue == &manager.mQueue.queueReceive && manager.mQueue.usedCount == 0;
        OSRestoreInterrupts(token);
        if (waiting) return;
        require(std::chrono::steady_clock::now() < deadline, "worker drains queue and waits without terminating");
        std::this_thread::yield();
    }
}
struct TokenRecorder : DrawSyncCallback {
    unsigned calls = 0;
    u16 last = 0;
    void drawSyncCallback(u16 token) override { ++calls; last = token; }
};
void session() {
    const auto main_thread = std::this_thread::get_id();
    const auto beginning = snapshot().size();
    auto* manager = DrawSyncManager::start(8, 16);
    settled(*manager);
    require(callback.load() == DrawSyncManager::drawSyncCallback, "constructor installs actual callback");
    callback.load()(0);
    settled(*manager);
    require(manager->mFifo->getCount() == 0, "empty token cannot consume an uninitialized FIFO slot");

    fifo_available = false;
    const auto queried = pointer_queries;
    manager->pushBreakPoint();
    require(pointer_queries == queried, "failed FIFO query does not use an uninitialized object");
    fifo_available = true;
    for (std::uintptr_t invalid : {std::uintptr_t(0), std::uintptr_t(1), std::uintptr_t(0xffff), std::uintptr_t(0x10000)}) {
        next_write = reinterpret_cast<void*>(invalid);
        manager->pushBreakPoint();
        settled(*manager);
        require(manager->mFifo->getCount() == 0, "low and stop identities never enter the FIFO queue");
    }
    void* low = reinterpret_cast<void*>(std::uintptr_t{0x20000});
    void* high = reinterpret_cast<void*>(std::uintptr_t{0x100020000});
    void* later = reinterpret_cast<void*>(std::uintptr_t{0x200030000});
    next_write = low;
    manager->pushBreakPoint();
    settled(*manager);
    require(manager->mFifo->getCount() == 1 && manager->mFifo->peek(0) == low, "0x20000 is a FIFO identity rather than stop");
    next_write = high;
    manager->pushBreakPoint();
    settled(*manager);
    auto recorded = snapshot();
    require(recorded.size() == beginning + 1 && recorded.back().enable && recorded.back().pointer == high,
            "second pointer enables its complete greater-than-32-bit identity");
    require(recorded.back().caller != main_thread, "actual worker handles FIFO messages");
    next_write = later;
    manager->pushBreakPoint();
    settled(*manager);
    require(manager->mFifo->getCount() == 3 && snapshot().size() == beginning + 1, "third pointer is queued without replacing breakpoint");
    callback.load()(0);
    settled(*manager);
    recorded = snapshot();
    require(manager->mFifo->getCount() == 2 && recorded.size() == beginning + 2 && recorded.back().enable && recorded.back().pointer == later,
            "zero token pops first identity and enables following breakpoint");
    TokenRecorder tokens;
    require(manager->setCallback(3, 0x6000, &tokens) == 0xa000, "high callback range includes maximum token");
    callback.load()(0xffff);
    settled(*manager);
    recorded = snapshot();
    require(tokens.calls == 1 && tokens.last == 0xffff && manager->mFifo->getCount() == 1,
            "maximum 16-bit token follows actual callback and pop path");
    require(recorded.size() == beginning + 3 && !recorded.back().enable && recorded.back().caller != main_thread,
            "one remaining identity disables breakpoint on worker");
    callback.load()(0);
    settled(*manager);
    require(manager->mFifo->getCount() == 0, "final token empties FIFO");

    auto* stack = manager->mStack;
    auto* messages = manager->mMessageBuffer;
    auto* fifo = manager->mFifo;
    auto* array = fifo->mArray;
    DrawSyncManager::end();
    recorded = snapshot();
    require(DrawSyncManager::sInstance == nullptr && callback.load() == nullptr, "destructor removes callback and singleton");
    require(recorded.size() == beginning + 4 && !recorded.back().enable && recorded.back().caller == main_thread,
            "destructor disables breakpoint before stop and joined return");
    // Petari's destructor leaves these allocations owned; reclaim only after its join returns.
    delete[] array;
    delete fifo;
    delete[] messages;
    delete[] stack;
}
}
extern "C" GXDrawSyncCallback GXSetDrawSyncCallback(GXDrawSyncCallback replacement) {
    return callback.exchange(replacement);
}
extern "C" void GXEnableBreakPt(void* pointer) {
    std::lock_guard<std::mutex> lock(controls_mutex);
    controls.push_back({true, pointer, std::this_thread::get_id()});
}
extern "C" void GXDisableBreakPt() {
    std::lock_guard<std::mutex> lock(controls_mutex);
    controls.push_back({false, nullptr, std::this_thread::get_id()});
}
extern "C" void GXFlush() { ++flushes; }
extern "C" GXBool GXGetCPUFifo(GXFifoObj*) { ++fifo_queries; return fifo_available ? GX_TRUE : GX_FALSE; }
extern "C" void GXGetFifoPtrs(const GXFifoObj*, void** read, void** write) {
    ++pointer_queries;
    *read = nullptr;
    *write = next_write;
}
int main() {
    static_assert(sizeof(void*) == 8);
    galaxy::platform::start_native_clock();
    for (unsigned i = 0; i < 4; ++i) session();
    require(flushes == 32 && fifo_queries == 32 && pointer_queries == 28, "actual pushBreakPoint queries and flushes recorded");
    std::puts("DrawSync native messages: FIFO identities, token pops, pointer guards and destructor stop/join passed; GX controls recorded only");
}
