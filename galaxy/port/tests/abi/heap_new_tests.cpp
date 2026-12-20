#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <algorithm>
#include <array>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>

namespace {
void require(bool value, const char* message) { if (!value) { std::fprintf(stderr,"heap new check failed: %s\n",message); std::abort(); } }
struct alignas(256) Aligned { unsigned char bytes[256]{}; };
struct Throwing { Throwing() { throw 37; } };
struct Constructed { static int count; Constructed() { ++count; } }; int Constructed::count;
void new_handler() { throw 19; }

unsigned heap_errors;
unsigned handler_calls;
u32 failure_size;
void returning_heap_error(void*, u32, int) { ++heap_errors; }
void nested_new_handler() {
    ++handler_calls;
    require(galaxy::compat::heap_error_handler_enabled(), "new-handler runs after error policy restoration");
    auto previous = std::set_new_handler(nullptr);
    require(!::operator new(failure_size, std::nothrow), "nested standard allocation reports OOM");
    std::set_new_handler(previous);
    require(!JKRHeap::alloc(failure_size, 16, nullptr), "raw JKR allocation still reports failure");
    require(!::operator new(failure_size, JKRHeap::getCurrentHeap(), 16), "custom JKR allocation still reports failure");
    throw std::bad_alloc();
}
void standard_heap_failures(JKRExpHeap* root) {
    const bool old_flag = root->mErrorFlag;
    const auto old_heap_handler = JKRHeap::mErrorHandler;
    const auto old_new_handler = std::set_new_handler(nullptr);
    root->mErrorFlag = true;
    JKRHeap::setErrorHandler(nullptr);
    failure_size = root->mSize + 1024;
    {
        galaxy::compat::HeapAllocationScope scope(root);
        bool failed = false;
        try { (void)::operator new(failure_size); } catch (const std::bad_alloc&) { failed = true; }
        require(failed, "error-enabled heap preserves standard bad_alloc");
        require(!::operator new(failure_size, std::nothrow), "error-enabled heap preserves nothrow null");
        require(galaxy::compat::heap_error_handler_enabled(), "OOM restores raw heap error policy");
        JKRHeap::setErrorHandler(returning_heap_error);
        heap_errors = handler_calls = 0;
        std::set_new_handler(nested_new_handler);
        failed = false;
        try { (void)::operator new(failure_size); } catch (const std::bad_alloc&) { failed = true; }
        require(failed && handler_calls == 1 && heap_errors == 2, "nested new-handler preserves raw and custom heap callbacks");
        require(!::operator new(failure_size, std::nothrow), "nothrow catches nested new-handler exception");
        require(handler_calls == 2 && heap_errors == 4, "nothrow handler restores raw and custom heap callbacks");
        std::set_new_handler(nullptr);
        try { (void)new Throwing; require(false, "throwing constructor returned"); } catch (int value) { require(value == 37, "constructor exception preserved"); }
        require(galaxy::compat::heap_error_handler_enabled(), "constructor failure leaves raw heap error policy enabled");
        require(!::operator new(failure_size, root, 16) && heap_errors == 5, "custom callback still runs after constructor failure");
    }
    root->mErrorFlag = old_flag;
    JKRHeap::mErrorHandler = old_heap_handler;
    std::set_new_handler(old_new_handler);
}
void separate_heap_ownership(JKRExpHeap* root) {
    void* storage = nullptr;
    require(posix_memalign(&storage, 32, 8192) == 0, "separate heap storage");
    auto* parent = JKRExpHeap::create(8192, root, false);
    require(parent, "separate heap parent");
    auto* heap = JKRExpHeap::create(storage, 8192, parent, false);
    require(heap && galaxy::compat::may_belong_to_heap(storage), "heap object prefix included");
    require(galaxy::compat::may_belong_to_heap(heap->mStart) &&
            galaxy::compat::may_belong_to_heap(heap->mEnd - 1), "full external data extent included");
    std::array<void*, 3> blocks{};
    for (auto& block : blocks) require(posix_memalign(&block, 32, 4096) == 0, "outer heap storage");
    std::sort(blocks.begin(), blocks.end());
    auto* low = JKRExpHeap::create(blocks[0], 4096, parent, false);
    auto* high = JKRExpHeap::create(blocks[2], 4096, parent, false);
    require(low && high && !galaxy::compat::may_belong_to_heap(blocks[1]), "host memory between heap spans is excluded");
    high->destroy();
    low->destroy();
    int* value;
    {
        galaxy::compat::HeapAllocationScope scope(heap);
        value = new int(73);
    }
    require(JKRHeap::findFromRoot(value) == heap && *value == 73, "separate descendant allocation");
    delete value;
    require(heap->isEmpty() && heap->check(), "separate descendant freed through ordinary delete");
    heap->destroy();
    require(galaxy::compat::may_belong_to_heap(storage), "destroy keeps conservative lifetime bounds");
    parent->destroy();
    std::free(storage);
    for (auto* block : blocks) std::free(block);
}
void external_heap_ownership(JKRExpHeap* root) {
    const auto initial = root->getTotalFreeSize();
    auto* parent = JKRExpHeap::create(16384, root, false);
    void* backing = root->alloc(8192, 32);
    require(parent && backing, "external ownership fixture backing");
    auto* external = JKRExpHeap::create(backing, 8192, parent, false);
    require(external, "external heap can be outside its logical parent's range");
    int* value;
    {
        galaxy::compat::HeapAllocationScope scope(external);
        value = new int(91);
    }
    require(JKRHeap::findFromRoot(value) == external, "registered external descendant owns allocation");
    require(root->check() && external->check(), "external allocation preserves both heaps");
    delete value;
    require(external->isEmpty() && external->check() && root->check(), "ordinary delete frees external allocation without root corruption");
    parent->destroy();
    root->free(backing);
    require(root->getTotalFreeSize() == initial && root->check(), "external hierarchy teardown recovers exact backing capacity");
}
}
int main() {
    require(!galaxy::compat::may_belong_to_heap(nullptr) &&
            !galaxy::compat::may_belong_to_heap(reinterpret_cast<void*>(UINTPTR_MAX)),
            "empty bounds exclude host memory");
    int* before_root = new int(11);
    void* storage = nullptr;
    require(posix_memalign(&storage,64,65536)==0,"arena allocation");
    require(galaxy::compat::configure_heap_arena(storage,65536),"arena configuration");
    auto* root=JKRExpHeap::createRoot(1,false); require(root,"root creation");
    require(galaxy::compat::may_belong_to_heap(root) &&
            galaxy::compat::may_belong_to_heap(root->mStart) &&
            galaxy::compat::may_belong_to_heap(root->mEnd - 1), "root object and full data extent included");
    const auto initial=root->getTotalFreeSize();
    int* host = new int(7);
    require(!JKRHeap::findFromRoot(host),"host allocation ignores current heap outside scope");
    int* game=nullptr; Aligned* aligned=nullptr;
    {
        galaxy::compat::HeapAllocationScope scope(root);
        delete host; delete before_root;
        require(root->getTotalFreeSize()==initial,"host allocations deleted in scope use host free");
        {
            galaxy::compat::HostAllocationScope platform;
            require(!galaxy::compat::heap_allocation_enabled()&&JKRHeap::getCurrentHeap()==root,"host allocation preserves current game heap");
            auto* bookkeeping=new int(29);require(!JKRHeap::findFromRoot(bookkeeping),"platform allocation stays outside game arenas");delete bookkeeping;
        }
        require(galaxy::compat::heap_allocation_enabled(),"game allocation routing restored");
        game=new int(17); aligned=new Aligned;
        require(JKRHeap::findFromRoot(game)==root && JKRHeap::findFromRoot(aligned)==root,"scoped new uses selected heap");
        require(reinterpret_cast<std::uintptr_t>(aligned)%256==0,"C++17 over-aligned new");
        int* current_placement=new (32) int(4); require(current_placement,"alignment-only custom new"); delete current_placement;
        int* heap_placement=new (root) int(5); require(heap_placement,"heap-only custom new"); delete heap_placement;
        int* tail_array=new (-32) int[4]; require(tail_array,"alignment-only array new"); delete[] tail_array;
        Aligned* custom_array=new (root,-32) Aligned[2];
        require(custom_array && reinterpret_cast<std::uintptr_t>(custom_array)%256==0,"aligned heap array with tail allocation"); delete[] custom_array;
        auto* explicit_aligned=new (root,8) Aligned;
        require(explicit_aligned && reinterpret_cast<std::uintptr_t>(explicit_aligned)%256==0,"custom new respects type alignment above explicit alignment");
        delete explicit_aligned;
        auto* array=new Aligned[3]; require(reinterpret_cast<std::uintptr_t>(array)%256==0,"over-aligned array new"); delete[] array;
        const auto available=root->getTotalFreeSize();
        try { (void)new (root,32) Throwing; require(false,"throwing constructor returned"); } catch(int e) { require(e==37,"constructor exception preserved"); }
        require(root->getTotalFreeSize()==available,"matching placement delete reclaims constructor failure");
        try { (void)new (32) Throwing[2]; require(false,"throwing array constructor returned"); } catch(int e) { require(e==37,"array constructor exception preserved"); }
        require(root->getTotalFreeSize()==available,"matching placement array delete reclaims constructor failure");
        try { (void)new Throwing; require(false,"ordinary throwing constructor returned"); } catch(int e) { require(e==37,"ordinary constructor exception preserved"); }
        require(root->getTotalFreeSize()==available,"ordinary constructor cleanup routes by ownership");
        {
            galaxy::compat::HeapAllocationScope missing_heap(nullptr);
            require(!::operator new(8,std::nothrow),"enabled scope with no heap never falls back to host");
        }
        require(JKRHeap::getCurrentHeap()==root,"nested scope restores selected heap");
        bool failed=false;
        try { (void)::operator new(static_cast<std::size_t>(UINT32_MAX)+1); } catch(const std::bad_alloc&) { failed=true; }
        require(failed,"ordinary new throws bad_alloc on overflow");
        require(!::operator new(SIZE_MAX,std::nothrow),"nothrow overflow returns null");
        require(!::operator new(SIZE_MAX,root,16),"custom heap new overflow returns null");
        auto old=std::set_new_handler(new_handler);
        try { (void)::operator new(SIZE_MAX); require(false,"new handler not called"); } catch(int e) { require(e==19,"new handler exception preserved"); }
        std::set_new_handler(old);
        const u32 maximum=root->getMaxAllocatableSize(16);
        void* exhausted=root->alloc(maximum,16); require(exhausted,"consume remaining arena");
        void* fragments[4096]{}; std::size_t fragment_count=0;
        while (auto* p=root->alloc(8,16)) { require(fragment_count<4096,"bounded fragment count"); fragments[fragment_count++]=p; }
        Constructed::count=0;
        auto* absent=new (root,16) Constructed;
        require(!absent && Constructed::count==0,"nullable custom new skips constructor on OOM");
        root->free(exhausted);
        for (std::size_t i=0;i<fragment_count;++i) root->free(fragments[i]);
        std::thread thread;
        {
            galaxy::compat::HostAllocationScope platform;
            thread = std::thread([&] {
                require(JKRHeap::getCurrentHeap()==nullptr && !galaxy::compat::heap_allocation_enabled(),"scope and heap are not implicitly inherited");
                int* p=new int(3); require(!JKRHeap::findFromRoot(p),"worker defaults to host allocation"); delete p;
            });
        }
        thread.join();
    }
    require(*game==17 && aligned->bytes[0]==0,"allocations survive scope exit");
    delete game; delete aligned;
    standard_heap_failures(root);
    external_heap_ownership(root);
    separate_heap_ownership(root);
    require(root->getTotalFreeSize()==initial && root->check(),"game allocations deleted after scope route by ownership");
    galaxy::compat::register_game_arena(storage,65536);
    int* orphan;
    {
        galaxy::compat::HeapAllocationScope scope(root);
        orphan=new int(41);
    }
    root->destroy();
    require(!JKRHeap::findFromRoot(orphan),"destroyed root no longer owns its memory");
    delete orphan;
    galaxy::compat::clear_game_arenas(); std::free(storage);
    int* after_root=new int(23); require(*after_root==23,"host allocation after root teardown"); delete after_root;
    std::puts("scoped global new, ownership, failure and alignment tests passed");
}
