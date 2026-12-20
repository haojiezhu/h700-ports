#include "platform/native_dvd.hpp"
#include "platform/native_threads.hpp"
#include <revolution/dvd.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <pthread.h>

namespace {
using galaxy::platform::DiscFilesystem;
using galaxy::platform::CancellationDeferral;
constexpr unsigned request_capacity = 128;
constexpr u32 closed_entry = UINT32_MAX;
[[noreturn]] void fail(const char* reason) {
    std::fprintf(stderr, "Native DVD contract failure: %s\n", reason);
    std::abort();
}
void check(int result) { if (result) fail("pthread operation failed"); }
class Gate {
public:
    Gate() : previous_(OSDisableInterrupts()) {}
    ~Gate() { OSRestoreInterrupts(previous_); }
private:
    BOOL previous_;
};
struct Waiter {
    OSThreadQueue queue{};
    bool done = false;
    s32 result = -1;
};
enum class Phase { free, queued, reading, callback };
struct Request {
    Phase phase = Phase::free;
    std::uint64_t sequence = 0;
    DVDCommandBlock* block = nullptr;
    DVDFileInfo* file = nullptr;
    DVDCallback callback = nullptr;
    DVDCBCallback command_callback = nullptr;
    Waiter* waiter = nullptr;
    OSThread* callback_owner = nullptr;
    void* output = nullptr;
    u32 entry = 0;
    u32 offset = 0;
    s32 length = 0;
    s32 priority = 0;
    bool canceled = false;
    bool check_disc = false;
};
struct Service {
    DiscFilesystem* filesystem = nullptr;
    pthread_t worker{};
    OSThreadQueue work{};
    OSThreadQueue changed{};
    std::array<Request, request_capacity> requests{};
    std::uint64_t next_sequence = 0;
    bool stopping = false;
    bool paused = false;
    bool fatal = false;
};
Service service;
thread_local bool on_dvd_worker = false;
DiscFilesystem& filesystem() {
    if (!service.filesystem || service.stopping) fail("DVD service is not mounted");
    return *service.filesystem;
}
Request* active(const DVDCommandBlock* block) {
    for (auto& r : service.requests)
        if (r.block == block && (r.phase == Phase::queued || r.phase == Phase::reading)) return &r;
    return nullptr;
}
Request* next_request() {
    Request* next = nullptr;
    for (auto& r : service.requests) {
        if (r.phase != Phase::queued) continue;
        if (!next || r.priority < next->priority || (r.priority == next->priority && r.sequence < next->sequence)) next = &r;
    }
    return next;
}
void finish(Request& r, s32 result) {
    r.phase = Phase::callback;
    r.callback_owner = OSGetCurrentThread();
    auto* block = r.block;
    block->state = result == -3 ? DVD_STATE_CANCELED : result < 0 ? DVD_STATE_FATAL_ERROR : DVD_STATE_END;
    block->transferredSize = result >= 0 && !r.check_disc ? static_cast<u32>(result) : 0;
    block->currTransferSize = 0;
    if (result == -1) service.fatal = true;
    // A callback may close/free its command or resubmit it. Only the owned
    // request and synchronous waiter may be accessed after the callback returns.
    if (r.callback) r.callback(result, r.file);
    else if (r.command_callback) r.command_callback(result, block);
    if (r.waiter) {
        r.waiter->result = result;
        r.waiter->done = true;
        OSWakeupThread(&r.waiter->queue);
    }
    r = {};
    OSWakeupThread(&service.changed);
}
void* run(void*) {
    on_dvd_worker = true;
    try {
        for (;;) {
            Request* request;
            s32 result;
            {
                Gate gate;
                while (!service.stopping && (service.paused || !(request = next_request()))) OSSleepThread(&service.work);
                if (service.stopping) break;
                request->phase = Phase::reading;
                request->block->state = DVD_STATE_BUSY;
                result = request->check_disc ? !service.fatal : request->length;
            }
            try {
                if (!request->check_disc) {
                    auto file = service.filesystem->open(request->entry);
                    file.read(request->output, static_cast<std::size_t>(request->length), request->offset);
                }
            } catch (const std::exception& error) {
                std::fprintf(stderr, "Native DVD read failed: %s\n", error.what());
                result = -1;
            }
            Gate gate;
            finish(*request, request->canceled ? -3 : result);
        }
    } catch (...) { fail("exception escaped I/O worker or completion callback"); }
    on_dvd_worker = false;
    return nullptr;
}
Request* reserve(DVDCommandBlock* block, s32 priority) {
    filesystem();
    if (!block || priority < 0 || priority > 3 || active(block)) return nullptr;
    for (const auto& r : service.requests)
        if (r.block == block && r.phase == Phase::callback &&
            (r.canceled || r.callback_owner != OSGetCurrentThread())) return nullptr;
    for (auto& r : service.requests) {
        if (r.phase != Phase::free) continue;
        if (service.next_sequence == UINT64_MAX) fail("request sequence exhausted");
        r.sequence = ++service.next_sequence;
        r.block = block;
        r.priority = priority;
        return &r;
    }
    return nullptr;
}
bool submit(DVDFileInfo* info, void* output, s32 length, s32 offset, DVDCallback callback, s32 priority, Waiter* waiter) {
    // The SDK accepts reads up to 31 bytes past the end of a file.
    if (!info || offset < 0 || (offset & 3) || length < 0 || (!output && length)) return false;
    auto& fs = filesystem();
    if (info->nativeEntry >= fs.table().size()) return false;
    const auto& entry = fs.table().entry(info->nativeEntry);
    if (entry.directory || info->length != entry.length || offset > entry.length ||
        std::uint64_t(offset) + std::uint64_t(length) > std::uint64_t(entry.length) + 31) return false;
    auto* r = reserve(&info->cb, priority);
    if (!r) return false;
    r->file = info;
    r->callback = callback;
    r->waiter = waiter;
    r->output = output;
    r->entry = info->nativeEntry;
    r->offset = static_cast<u32>(offset);
    r->length = length;
    r->phase = Phase::queued;
    info->callback = callback;
    info->cb.command = 1;
    info->cb.state = DVD_STATE_WAITING;
    info->cb.offset = info->startAddr + (static_cast<u32>(offset) >> 2);
    info->cb.length = static_cast<u32>(length);
    info->cb.addr = output;
    info->cb.currTransferSize = 0;
    info->cb.transferredSize = 0;
    OSWakeupThread(&service.work);
    return true;
}
}

namespace galaxy::platform {
void start_native_dvd(DiscFilesystem& fs) {
    Gate gate;
    if (service.filesystem) fail("DVD service already mounted");
    service.filesystem = &fs;
    service.stopping = service.paused = service.fatal = false;
    OSInitThreadQueue(&service.work);
    OSInitThreadQueue(&service.changed);
    pthread_attr_t attributes;
    check(pthread_attr_init(&attributes));
    check(pthread_attr_setstacksize(&attributes, 1024 * 1024));
    check(pthread_create(&service.worker, &attributes, run, nullptr));
    check(pthread_attr_destroy(&attributes));
}
void stop_native_dvd() {
    if (on_dvd_worker) fail("DVD worker cannot destroy itself");
    {
        Gate gate;
        filesystem();
        for (const auto& r : service.requests) if (r.phase != Phase::free) fail("DVD shutdown requires completed requests");
        service.stopping = true;
        OSWakeupThread(&service.work);
    }
    check(pthread_join(service.worker, nullptr));
    Gate gate;
    service.filesystem = nullptr;
}
#ifdef GALAXY_TEST_STAGE
bool native_dvd_idle() {
    Gate gate;
    for (const auto& r : service.requests) if (r.phase != Phase::free) return false;
    return true;
}
#endif
}

extern "C" {
void DVDInit() { Gate gate; filesystem(); }
s32 DVDConvertPathToEntrynum(const char* path) {
    Gate gate;
    if (!path) return -1;
    const auto entry = filesystem().table().resolve(path);
    return entry ? static_cast<s32>(*entry) : -1;
}
BOOL DVDFastOpen(s32 index, DVDFileInfo* info) {
    Gate gate;
    const auto& table = filesystem().table();
    if (!info || index < 0 || static_cast<std::size_t>(index) >= table.size() || active(&info->cb)) return FALSE;
    const auto& entry = table.entry(static_cast<u32>(index));
    if (entry.directory) return FALSE;
    info->nativeEntry = static_cast<u32>(index);
    info->startAddr = static_cast<u32>(entry.offset >> 2);
    info->length = entry.length;
    info->callback = nullptr;
    info->cb.state = DVD_STATE_END;
    return TRUE;
}
BOOL DVDOpen(const char* path, DVDFileInfo* info) { return DVDFastOpen(DVDConvertPathToEntrynum(path), info); }
s32 DVDCancel(DVDCommandBlock* block) {
    CancellationDeferral cancellation;
    Gate gate;
    filesystem();
    for (;;) {
        Request* r = nullptr;
        for (auto& pending : service.requests) {
            if (pending.block == block && pending.phase == Phase::callback && pending.callback_owner != OSGetCurrentThread()) {
                r = &pending;
                break;
            }
        }
        if (!r) r = active(block);
        if (!r) return 0;
        r->canceled = true;
        if (r->phase == Phase::queued) {
            finish(*r, -3);
            continue;
        }
        if (on_dvd_worker) fail("blocking cancellation from a DVD callback");
        const auto sequence = r->sequence;
        while (r->phase != Phase::free && r->sequence == sequence) OSSleepThread(&service.changed);
    }
}
BOOL DVDClose(DVDFileInfo* info) {
    if (!info) return FALSE;
    CancellationDeferral cancellation;
    Gate gate;
    info->nativeEntry = closed_entry;
    return DVDCancel(&info->cb) == 0;
}
BOOL DVDReadAsyncPrio(DVDFileInfo* info, void* output, s32 length, s32 offset, DVDCallback callback, s32 priority) {
    Gate gate;
    return submit(info, output, length, offset, callback, priority, nullptr);
}
s32 DVDReadPrio(DVDFileInfo* info, void* output, s32 length, s32 offset, s32 priority) {
    if (on_dvd_worker) fail("blocking read from a DVD callback");
    CancellationDeferral cancellation;
    Gate gate;
    Waiter waiter;
    OSInitThreadQueue(&waiter.queue);
    if (!submit(info, output, length, offset, nullptr, priority, &waiter)) return -1;
    while (!waiter.done) OSSleepThread(&waiter.queue);
    return waiter.result;
}
s32 DVDGetCommandBlockStatus(const DVDCommandBlock* block) {
    Gate gate;
    return block ? block->state : DVD_STATE_FATAL_ERROR;
}
s32 DVDGetDriveStatus() {
    Gate gate;
    filesystem();
    if (service.fatal) return DVD_STATE_FATAL_ERROR;
    for (const auto& r : service.requests) if (r.phase == Phase::reading) return DVD_STATE_BUSY;
    return service.paused ? DVD_STATE_PAUSING : DVD_STATE_END;
}
BOOL DVDCheckDiskAsync(DVDCommandBlock* block, DVDCBCallback callback) {
    Gate gate;
    auto* r = reserve(block, 2);
    if (!r) return FALSE;
    r->command_callback = callback;
    r->check_disc = true;
    r->phase = Phase::queued;
    block->command = 36;
    block->state = DVD_STATE_WAITING;
    block->callback = callback;
    OSWakeupThread(&service.work);
    return TRUE;
}
void DVDPause() { Gate gate; filesystem(); service.paused = true; }
void DVDResume() { Gate gate; filesystem(); service.paused = false; OSWakeupThread(&service.work); }
BOOL DVDOpenDir(const char* path, DVDDir* dir) {
    Gate gate;
    const auto index = DVDConvertPathToEntrynum(path);
    if (!dir || index < 0) return FALSE;
    const auto& entry = filesystem().table().entry(static_cast<u32>(index));
    if (!entry.directory) return FALSE;
    *dir = {static_cast<u32>(index), static_cast<u32>(index) + 1, entry.next};
    return TRUE;
}
BOOL DVDReadDir(DVDDir* dir, DVDDirEntry* result) {
    Gate gate;
    if (!dir || !result || dir->location <= dir->entryNum || dir->location >= dir->next) return FALSE;
    const auto& table = filesystem().table();
    if (dir->entryNum >= table.size() || !table.entry(dir->entryNum).directory || dir->next != table.entry(dir->entryNum).next) return FALSE;
    const auto& entry = table.entry(dir->location);
    *result = {dir->location, entry.directory, const_cast<char*>(entry.name.c_str())};
    dir->location = entry.directory ? entry.next : dir->location + 1;
    return TRUE;
}
BOOL DVDCloseDir(DVDDir* dir) {
    if (!dir) return FALSE;
    dir->location = dir->next;
    return TRUE;
}
BOOL DVDGetCurrentDir(char* path, u32 capacity) {
    if (!path || !capacity) return FALSE;
    path[0] = capacity > 1 ? '/' : '\0';
    if (capacity > 1) path[1] = '\0';
    return capacity > 1;
}
}
