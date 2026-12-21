#include "game/frame_split.hpp"
#include "compat/native_heap.hpp"
#include "compat/native_j3d_shape.hpp"
#include "graphics/native_gx_sdk.hpp"
#include "platform/render_pacing.hpp"
#include "platform/split_worker.hpp"

#include "Game/Animation/XanimeCore.hpp"
#include "Game/Animation/XanimePlayer.hpp"
#include "Game/Camera/CameraContext.hpp"
#include "Game/Camera/CameraCover.hpp"
#include "Game/Camera/CameraDirector.hpp"
#include "Game/Effect/EffectSystem.hpp"
#include "Game/LiveActor/ActorLightCtrl.hpp"
#include "Game/LiveActor/DisplayListMaker.hpp"
#include "Game/LiveActor/LiveActor.hpp"
#include "Game/LiveActor/MirrorCamera.hpp"
#include "Game/LiveActor/ModelManager.hpp"
#include "Game/LiveActor/ModelObj.hpp"
#include "Game/LiveActor/PartsModel.hpp"
#include "Game/LiveActor/ShadowController.hpp"
#include "Game/LiveActor/ShadowDrawer.hpp"
#include "Game/Map/LightDataHolder.hpp"
#include "Game/Map/LightDirector.hpp"
#include "Game/Map/LightFunction.hpp"
#include "Game/Map/LightPointCtrl.hpp"
#include "Game/MapObj/BrightObj.hpp"
#include "Game/NPC/TalkDirector.hpp"
#include "Game/NameObj/NameObjCategoryList.hpp"
#include "Game/NameObj/NameObjListExecutor.hpp"
#include "Game/Player/J3DModelX.hpp"
#include "Game/Player/Mario.hpp"
#include "Game/Player/MarioActor.hpp"
#include "Game/Player/MarioHolder.hpp"
#include "Game/Player/MarioSearchLight.hpp"
#include "Game/Player/MarioShadow.hpp"
#include "Game/Player/MarioState.hpp"
#include "Game/Player/ModelHolder.hpp"
#include "Game/Player/TornadoMario.hpp"
#include "Game/Ride/SwingRopePoint.hpp"
#include "Game/Ride/Trapeze.hpp"
#include "Game/Scene/GameScene.hpp"
#include "Game/Scene/PlayTimerScene.hpp"
#include "Game/Scene/ScenarioSelectScene.hpp"
#include "Game/Scene/SceneFunction.hpp"
#include "Game/Scene/SceneObjHolder.hpp"
#include "Game/Scene/StopSceneController.hpp"
#include "Game/Screen/BloomEffect.hpp"
#include "Game/Screen/CaptureScreenDirector.hpp"
#include "Game/Screen/CenterScreenBlur.hpp"
#include "Game/Screen/HomeButtonLayout.hpp"
#include "Game/Screen/ImageEffectBase.hpp"
#include "Game/Screen/LayoutActor.hpp"
#include "Game/Screen/LayoutManager.hpp"
#include "Game/Screen/LensFlare.hpp"
#include "Game/Screen/OdhConverter.hpp"
#include "Game/Screen/SceneWipeHolder.hpp"
#include "Game/Screen/ScreenPreserver.hpp"
#include "Game/Screen/StarPointerDirector.hpp"
#include "Game/Screen/StarPointerLayout.hpp"
#include "Game/Screen/SystemWipeHolder.hpp"
#include "Game/Screen/WaterCameraFilter.hpp"
#include "Game/Screen/WipeLayoutBase.hpp"
#include "Game/System/DrawBuffer.hpp"
#include "Game/System/DrawBufferExecuter.hpp"
#include "Game/System/DrawBufferGroup.hpp"
#include "Game/System/DrawBufferHolder.hpp"
#include "Game/System/DrawSyncManager.hpp"
#include "Game/System/GameSequenceDirector.hpp"
#include "Game/System/GameSequenceFunction.hpp"
#include "Game/System/GameSystem.hpp"
#include "Game/System/GameSystemErrorWatcher.hpp"
#include "Game/System/GameSystemFunction.hpp"
#include "Game/System/GameSystemObjHolder.hpp"
#include "Game/System/GameSystemResetAndPowerProcess.hpp"
#include "Game/System/GameSystemSceneController.hpp"
#include "Game/System/MainLoopFramework.hpp"
#include "Game/System/ShapePacketUserData.hpp"
#include "Game/Util/CameraUtil.hpp"
#include "Game/Util/DemoUtil.hpp"
#include "Game/Util/DirectDraw.hpp"
#include "Game/Util/DrawUtil.hpp"
#include "Game/Util/FootPrint.hpp"
#include "Game/Util/FurCtrl.hpp"
#include "Game/Util/LayoutUtil.hpp"
#include "Game/Util/LightUtil.hpp"
#include "Game/Util/LiveActorUtil.hpp"
#include "Game/Util/MathUtil.hpp"
#include "Game/Util/ModelUtil.hpp"
#include "Game/Util/ObjUtil.hpp"
#include "Game/Util/ScreenUtil.hpp"
#include "Game/Util/SingletonHolder.hpp"
#include "Game/Util/StringUtil.hpp"
#include "graphics/native_gx_writer.h"

#include <JSystem/J3DGraphAnimator/J3DJoint.hpp>
#include <JSystem/J3DGraphAnimator/J3DModel.hpp>
#include <JSystem/J3DGraphAnimator/J3DModelData.hpp>
#include <JSystem/J3DGraphAnimator/J3DMtxBuffer.hpp>
#include <JSystem/J3DGraphBase/J3DMaterial.hpp>
#include <JSystem/J3DGraphBase/J3DPacket.hpp>
#include <JSystem/J3DGraphBase/J3DShape.hpp>
#include <JSystem/J3DGraphBase/J3DShapeDraw.hpp>
#include <JSystem/J3DGraphBase/J3DShapeMtx.hpp>
#include <JSystem/J3DGraphBase/J3DSys.hpp>
#include <JSystem/J3DGraphBase/J3DTexture.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <JSystem/JParticle/JPAEmitter.hpp>
#include <JSystem/JParticle/JPAEmitterManager.hpp>
#include <JSystem/JUtility/JUTVideo.hpp>
#include <JSystem/JUtility/JUTXfb.hpp>
#include <revolution/gx.h>
#include <revolution/wpad.h>
#undef gx

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

extern "C" void galaxy_gx_emit_secondary_2d_preamble(s32 width, s32 height);

namespace galaxy::game {
namespace {

struct RawByteBuf {
    u8* data = nullptr;
    u32 size = 0;
    u32 cap = 0;

    ~RawByteBuf() { std::free(data); }
    void clear() noexcept { size = 0; }
    u32 append(const void* src, u32 n) {
        const u32 offset = size;
        if (offset + n > cap) {
            u32 nextCap = cap ? cap * 2 : 65536u;
            while (nextCap < offset + n) nextCap *= 2;
            u8* next = static_cast<u8*>(std::realloc(data, nextCap));
            if (!next) std::abort();
            data = next;
            cap = nextCap;
        }
        std::memcpy(data + offset, src, n);
        size = offset + n;
        return offset;
    }
};

template <typename T>
struct PodBuf {
    static_assert(std::is_trivially_copyable_v<T>);
    T* data = nullptr;
    u32 count = 0;
    u32 cap = 0;

    ~PodBuf() { std::free(data); }
    void clear() noexcept { count = 0; }
    u32 size() const noexcept { return count; }
    void reserve(u32 minCap) {
        if (minCap <= cap) return;
        u32 nextCap = cap ? cap * 2 : 64u;
        while (nextCap < minCap) nextCap *= 2;
        T* next = static_cast<T*>(std::realloc(data, static_cast<std::size_t>(nextCap) * sizeof(T)));
        if (!next) std::abort();
        data = next;
        cap = nextCap;
    }
    T* alloc_tail(u32 n) {
        if (count + n > cap) reserve(count + n);
        return data + count;
    }
    void push_back(const T& v) {
        if (count == cap) reserve(count + 1);
        data[count++] = v;
    }
    T& operator[](std::size_t i) noexcept { return data[i]; }
    const T& operator[](std::size_t i) const noexcept { return data[i]; }
};

struct DrawBufferPacketSnap {
    J3DShapePacket* packet;
    union {
        const void* diffPtr;
        u32 diffOffset;
    };
    s32 lightIdx;
    u32 diffSizeAndFlags; // bits 0..28 = diffSize, bit 29 = shapeVisible, bit 30 = packetVisible, bit 31 = diffInBuf
    J3DCurrentMtxInfo currentMtx;

    static constexpr u32 kSizeMask = 0x1FFFFFFFu;
    static constexpr u32 kShapeVisibleBit = 1u << 29;
    static constexpr u32 kPacketVisibleBit = 1u << 30;
    static constexpr u32 kDiffInBufBit = 1u << 31;

    u32 diffSize() const noexcept { return diffSizeAndFlags & kSizeMask; }
    bool shapeVisible() const noexcept { return (diffSizeAndFlags & kShapeVisibleBit) != 0; }
    bool packetVisible() const noexcept { return (diffSizeAndFlags & kPacketVisibleBit) != 0; }
    bool diffInBuf() const noexcept { return (diffSizeAndFlags & kDiffInBufBit) != 0; }
};
static_assert(sizeof(DrawBufferPacketSnap) == 32);

struct PostTexMtxSnap {
    u32 slot;
    J3DTexMtxInfo info;
};

struct DrawBufferDrawerSnap {
    const void* matDLPtr;
    u32 matDLSize;
    J3DShape* firstShape;
    ShapePacketUserData* userData;
    J3DCurrentMtx currentMtx;
    u32 postTexMtxBegin;
    u32 postTexMtxCount;
    u32 packetBegin;
    u32 packetCount;
    u8 matLightFlags;
};

struct DrawBufferExecSnap {
    s32 lightType;
    u32 opaDrawerBegin;
    u32 opaDrawerCount;
    u32 xluDrawerBegin;
    u32 xluDrawerCount;
};

struct DrawBufferGroupSnap {
    bool captured;
    s32 lightLoadType;
    u32 execBegin;
    u32 execCount;
};

struct FurSnap {
    FurCtrl* ctrl;
    f32 furUVScale;
    bool hasLight;
    bool isMovementCalcAnim;
    J3DCurrentMtxInfo origCurrentMtx;
    ActorLightInfo lightInfo;
};

struct alignas(JPABaseEmitter) RawEmitterCopy {
    unsigned char bytes[sizeof(JPABaseEmitter)];
    JPABaseEmitter* ptr() noexcept { return reinterpret_cast<JPABaseEmitter*>(bytes); }
};

struct ThreadDrawCaches {
    void* oldVcdVatCmd = nullptr;
    bool envelopeFlag = false;
    u16 mtxLoadCache[10]{};
    u32 currentPipeline = 0;
    u8* currentScaleFlag = nullptr;
    bool nbtFlag = false;
    bool lodFlag = false;
    u32 texMtxLoadType = 0;
    J3DTexGenBlock* texGenBlock = nullptr;
    J3DTexMtxObj* texMtxObj = nullptr;
    J3DTexCoordScaleInfo texCoordScaleTable[8]{};
    Mtx tdViewMtx{};
};

void save_thread_draw_caches(ThreadDrawCaches& dst) noexcept {
    dst.oldVcdVatCmd = J3DShape::sOldVcdVatCmd;
    dst.envelopeFlag = J3DShape::sEnvelopeFlag;
    std::memcpy(dst.mtxLoadCache, J3DShapeMtx::sMtxLoadCache, sizeof(dst.mtxLoadCache));
    dst.currentPipeline = J3DShapeMtx::sCurrentPipeline;
    dst.currentScaleFlag = J3DShapeMtx::sCurrentScaleFlag;
    dst.nbtFlag = J3DShapeMtx::sNBTFlag;
    dst.lodFlag = J3DShapeMtx::sLODFlag;
    dst.texMtxLoadType = J3DShapeMtx::sTexMtxLoadType;
    dst.texGenBlock = J3DDifferedTexMtx::sTexGenBlock;
    dst.texMtxObj = J3DDifferedTexMtx::sTexMtxObj;
    std::memcpy(dst.texCoordScaleTable, J3DSys::sTexCoordScaleTable, sizeof(dst.texCoordScaleTable));
    TDDraw::getViewMtx(dst.tdViewMtx);
}

void load_thread_draw_caches(const ThreadDrawCaches& src) noexcept {
    J3DShape::sOldVcdVatCmd = src.oldVcdVatCmd;
    J3DShape::sEnvelopeFlag = src.envelopeFlag;
    std::memcpy(J3DShapeMtx::sMtxLoadCache, src.mtxLoadCache, sizeof(src.mtxLoadCache));
    J3DShapeMtx::sCurrentPipeline = src.currentPipeline;
    J3DShapeMtx::sCurrentScaleFlag = src.currentScaleFlag;
    J3DShapeMtx::sNBTFlag = src.nbtFlag;
    J3DShapeMtx::sLODFlag = src.lodFlag;
    J3DShapeMtx::sTexMtxLoadType = src.texMtxLoadType;
    J3DDifferedTexMtx::sTexGenBlock = src.texGenBlock;
    J3DDifferedTexMtx::sTexMtxObj = src.texMtxObj;
    std::memcpy(J3DSys::sTexCoordScaleTable, src.texCoordScaleTable, sizeof(src.texCoordScaleTable));
    TDDraw::setViewMtx(const_cast<MtxPtr>(src.tdViewMtx));
}

struct SplitSignal {
    std::atomic<unsigned> state{0}; // 0 = unset, 1 = waiting, 2 = signaled
    std::mutex mutex;
    std::condition_variable cv;

    void reset() noexcept {
        state.store(0, std::memory_order_relaxed);
    }
    void signal() {
        if (state.exchange(2, std::memory_order_acq_rel) == 1) {
            std::lock_guard<std::mutex> lock(mutex);
            cv.notify_one();
        }
    }
    void wait() {
        if (state.load(std::memory_order_acquire) == 2) return;
        for (unsigned i = 0; i < 64; ++i) {
            if (state.load(std::memory_order_acquire) == 2) return;
#if defined(__aarch64__)
            asm volatile("yield");
#elif defined(__x86_64__)
            __builtin_ia32_pause();
#endif
        }
        if (state.load(std::memory_order_acquire) == 2) return;
        std::unique_lock<std::mutex> lock(mutex);
        unsigned expected = 0;
        if (state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            cv.wait(lock, [this] { return state.load(std::memory_order_acquire) == 2; });
        }
    }
};

struct SplitDrawState {
    galaxy::gx::SecondaryGxStream secondaryGx;
    J3DSys secondaryJ3DSys{};
    ThreadDrawCaches preShadowCaches{};
    ThreadDrawCaches preDrawCaches{};
    ThreadDrawCaches postDrawCaches{};
    SplitSignal shadowTexDone;
    SplitSignal snapshotReady;
    bool runShadowTexOnHelper = false;
    bool splitInFlight = false;
    bool draw2DRecorded = false;
    bool had2DModels = false;
    bool finishedEarly = false;

    const GameScene* scene = nullptr;
    JKRHeap* savedHeap = nullptr;

    // Camera & Mirror snapshots
    bool hasCamera = false;
    alignas(CameraContext) unsigned char cameraStorage[sizeof(CameraContext)]{};
    bool hasMirror = false;
    alignas(MirrorCamera) unsigned char mirrorStorage[sizeof(MirrorCamera)]{};
    bool isDrawMirror = false;

    const CameraContext* cameraSnap() const noexcept {
        return hasCamera ? reinterpret_cast<const CameraContext*>(cameraStorage) : nullptr;
    }
    const MirrorCamera* mirrorSnap() const noexcept {
        return hasMirror ? reinterpret_cast<const MirrorCamera*>(mirrorStorage) : nullptr;
    }

    // mDrawList snapshot
    NameObjCategoryList* drawList = nullptr;
    std::vector<u32> drawCategoryOffset;
    std::vector<u32> drawCategoryCount;
    std::vector<NameObj*> drawObjs;

    // DrawBufferHolder snapshot
    const DrawBufferHolder* drawBufferHolder = nullptr;
    u32 dlSnapGen = 0;
    u32 lightSnapGen = 0;
    std::vector<DrawBufferGroupSnap> dbGroups;
    PodBuf<DrawBufferExecSnap> dbExecs;
    PodBuf<DrawBufferDrawerSnap> dbDrawers;
    PodBuf<DrawBufferPacketSnap> dbPackets;
    PodBuf<ActorLightInfo> dbPacketLights;
    std::vector<PostTexMtxSnap> postTexMtxs;
    RawByteBuf diffDLBytes;

    // LightDirector player light snapshot
    const LightDirector* lightDirector = nullptr;
    bool hasPlayerActorLight = false;
    ActorLightInfo playerActorLight{};
    bool hasPlayerPointLight = false;
    PointLightInfo playerPointLight{};

    // ShadowController snapshots (intrusive generation-stamped index on ShadowController)
    u32 shadowSnapGen = 0;
    std::vector<ShadowSnapshot> shadows;

    // Custom DrawType actor snapshots (small flat vectors, zero hash allocations)
    std::vector<std::pair<const Trapeze*, TrapezeSnapshot>> trapezes;
    std::vector<std::pair<const NameObj*, BrightSnapshot>> brights;

    // FurDrawManager snapshot
    const FurDrawManager* furManager = nullptr;
    std::vector<FurSnap> furs;

    // Particle snapshot (3D groups 0..5)
    static constexpr u32 kParticle3DGroupCount = 6;
    JPAEmitterManager* particleManager = nullptr;
    u32 particleGroupOffset[kParticle3DGroupCount]{};
    u32 particleGroupCount[kParticle3DGroupCount]{};
    Mtx particleYBBCamMtx{};
    std::vector<RawEmitterCopy> particleEmitters;
    std::vector<JPABaseEmitter*> particleEmitterPtrs;
    std::vector<const JPABaseEmitter*> particleOrigEmitters;

    // DrawSync snapshots
    const LensFlareDirector* lensFlareDirector = nullptr;
    u16 lensFlareTokenToSignal = 0;
    bool starPointerSyncShouldRun = false;
    const TalkPeekZ* talkPeekZ = nullptr;

    // BloomEffect snapshot
    bool bloomOn = false;
    bool bloomForEachModel = false;
    const BloomEffect* bloomEffect = nullptr;
    BloomDrawSnapshot bloomSnap{};

    // MarioActor snapshot
    const MarioActor* marioActor = nullptr;
    MarioDrawSnapshot marioSnap{};
    std::vector<FootPrintInfo> footPrintInfos;

    // CaptureScreenDirector snapshot
    const CaptureScreenDirector* captureDirector = nullptr;
};

SplitDrawState& split_state() {
    static SplitDrawState* instance = [] {
        galaxy::compat::HostAllocationScope host;
        auto* st = new SplitDrawState();
        st->drawObjs.reserve(512);
        st->dbExecs.reserve(256);
        st->dbDrawers.reserve(1024);
        st->dbPackets.reserve(2048);
        st->dbPacketLights.reserve(1024);
        st->postTexMtxs.reserve(128);
        st->shadows.reserve(256);
        st->furs.reserve(64);
        st->particleEmitters.reserve(256);
        st->particleEmitterPtrs.reserve(256);
        st->particleOrigEmitters.reserve(256);
        return st;
    }();
    return *instance;
}

__thread const ShadowController* tl_last_shadow_ctrl = nullptr;
__thread const ShadowSnapshot* tl_last_shadow_snap = nullptr;
__thread const DrawBufferDrawerSnap* tl_active_drawer_snap = nullptr;

bool particle_draw_hook(void* manager, const void* draw_info, unsigned char group_id) {
    auto& st = split_state();
    if (!st.splitInFlight || manager != st.particleManager || group_id >= SplitDrawState::kParticle3DGroupCount) {
        return false;
    }
    const u32 offset = st.particleGroupOffset[group_id];
    const u32 count = st.particleGroupCount[group_id];
    static_cast<JPAEmitterManager*>(manager)->drawEmitterSnapshot(
        static_cast<const JPADrawInfo*>(draw_info),
        count ? (st.particleEmitterPtrs.data() + offset) : nullptr,
        count,
        st.particleYBBCamMtx);
    return true;
}

void particle_before_force_delete_hook(void* manager, void* emitter) {
    auto& st = split_state();
    if (!st.splitInFlight || manager != st.particleManager) {
        return;
    }
    const auto* target = static_cast<const JPABaseEmitter*>(emitter);
    if (std::find(st.particleOrigEmitters.begin(), st.particleOrigEmitters.end(), target) != st.particleOrigEmitters.end()) {
        finish_split_draw_early();
    }
}

void dl_before_reuse_hook(void* dl_obj) {
    auto& st = split_state();
    if (!st.splitInFlight || galaxy::platform::on_helper_thread()) {
        return;
    }
    auto* dl = static_cast<J3DDisplayListObj*>(dl_obj);
    if (dl->mSplitBeginDLGen == st.dlSnapGen) {
        finish_split_draw_early();
    } else {
        dl->mSplitBeginDLGen = st.dlSnapGen;
    }
}

void capture_draw_list(SplitDrawState& st, NameObjCategoryList* list) {
    st.drawList = list;
    const s32 count = list->mCategoryInfo.size();
    st.drawCategoryOffset.resize(static_cast<std::size_t>(count));
    st.drawCategoryCount.resize(static_cast<std::size_t>(count));
    st.drawObjs.clear();
    st.trapezes.clear();
    st.brights.clear();
    for (s32 i = 0; i < count; ++i) {
        const auto& arr = list->mCategoryInfo[i].mNameObjArr;
        st.drawCategoryOffset[static_cast<std::size_t>(i)] = static_cast<u32>(st.drawObjs.size());
        st.drawCategoryCount[static_cast<std::size_t>(i)] = static_cast<u32>(arr.size());
        for (s32 j = 0; j < arr.size(); ++j) {
            NameObj* obj = arr[j];
            st.drawObjs.push_back(obj);
            if (i == MR::DrawType_Trapeze) {
                const Trapeze* t = static_cast<const Trapeze*>(obj);
                TrapezeSnapshot snap{};
                snap.validDraw = MR::isValidDraw(t);
                if (snap.validDraw) {
                    snap.hasRider = (t->mRider != nullptr);
                    snap.grabCoord = t->mGrabCoord;
                    snap.ropeLength = t->mRopeLength;
                    snap.pos = t->mPosition;
                    snap.side = t->mSide;
                    if (t->mHangPoint != nullptr) {
                        snap.hangPos = t->mHangPoint->mPosition;
                        snap.hangSide = t->mHangPoint->mSide;
                        snap.hangFront = t->mHangPoint->mFront;
                    }
                    if (t->mStickPoint != nullptr) {
                        snap.stickPos = t->mStickPoint->mPosition;
                        snap.stickSide = t->mStickPoint->mSide;
                        snap.stickFront = t->mStickPoint->mFront;
                    }
                }
                st.trapezes.emplace_back(t, snap);
            } else if (i == MR::DrawType_BrightSun) {
                const LiveActor* actor = static_cast<const LiveActor*>(obj);
                BrightSnapshot snap{};
                snap.visible = !MR::isDead(actor) && !MR::isHiddenModel(actor) && !MR::isClipped(actor);
                snap.pos = actor->mPosition;
                st.brights.emplace_back(obj, snap);
            }
        }
    }
}

u8 scan_mat_dl_light_flags(const void* dlPtr, u32 dlSize) noexcept {
    if (!dlPtr || dlSize == 0u) return 0u;
    const auto* p = static_cast<const u8*>(dlPtr);
    u8 flags = 0u;
    u32 pos = 0u;
    while (pos < dlSize) {
        const u8 op = p[pos++];
        if (op == 0x00u) continue;
        if (op == 0x61u) {
            if (pos + 4u > dlSize) return 0x3u;
            pos += 4u;
        } else if (op == 0x08u) {
            if (pos + 5u > dlSize) return 0x3u;
            pos += 5u;
        } else if (op == 0x10u) {
            if (pos + 4u > dlSize) return 0x3u;
            if (p[pos] != 0u) return 0x3u;
            const u32 count = static_cast<u32>(p[pos + 1]) + 1u;
            const u32 addr = (static_cast<u32>(p[pos + 2]) << 8) | static_cast<u32>(p[pos + 3]);
            const u32 payload = 4u + count * 4u;
            if (payload > dlSize - pos) return 0x3u;
            const u32 endAddr = addr + count;
            if (addr <= 0x100Au && endAddr > 0x100Au) {
                flags |= 0x1u;
            }
            if (addr < 0x630u && endAddr > 0x600u) {
                flags |= 0x2u;
            }
            if (flags == 0x3u) return 0x3u;
            pos += payload;
        } else {
            return 0x3u;
        }
    }
    return flags;
}

void capture_drawer_range(SplitDrawState& st, const DrawBuffer* db, s32 beginIdx, s32 endIdx, u32& outBegin, u32& outCount) {
    outBegin = st.dbDrawers.size();
    const u32 lightGen = st.lightSnapGen;
    for (s32 idx = beginIdx; idx < endIdx; ++idx) {
        if (idx + 2 < endIdx) {
            __builtin_prefetch(db->getShapeDrawerByIndex(idx + 2), 0, 1);
        }
        if (idx + 1 < endIdx) {
            const DrawBufferShapeDrawer* nextDrawer = db->getShapeDrawerByIndex(idx + 1);
            if (nextDrawer && nextDrawer->mNumPackets > 0) {
                __builtin_prefetch(nextDrawer->mMatPacket, 0, 1);
                __builtin_prefetch(nextDrawer->mPackets[0], 0, 1);
            }
        }
        const DrawBufferShapeDrawer* drawer = db->getShapeDrawerByIndex(idx);
        if (!drawer || drawer->mNumPackets <= 0) continue;
        J3DDisplayListObj* matDLObj = drawer->mMatPacket->mpDisplayListObj;
        u8 lightMask = matDLObj->mSplitLightModMask;
        if (lightMask == 0u) {
            lightMask = static_cast<u8>(0x4u | scan_mat_dl_light_flags(matDLObj->mpDisplayList[0], matDLObj->mSize));
            matDLObj->mSplitLightModMask = lightMask;
        }
        J3DShapePacket* firstPacket = drawer->mPackets[0]->mShapePacket;
        J3DShape* firstShape = firstPacket->mpShape;
        const bool firstShapeVisible = ((firstShape->mFlags & 1) == 0);
        const J3DCurrentMtx firstCurrentMtx = firstShape->mCurrentMtx;
        DrawBufferDrawerSnap dSnap{};
        dSnap.matDLPtr = matDLObj->mpDisplayList[0];
        dSnap.matDLSize = matDLObj->mSize;
        dSnap.firstShape = firstShape;
        dSnap.userData = static_cast<ShapePacketUserData*>(firstPacket->getUserArea());
        dSnap.currentMtx = firstCurrentMtx;
        dSnap.matLightFlags = static_cast<u8>(lightMask & 0x3u);
        dSnap.postTexMtxBegin = static_cast<u32>(st.postTexMtxs.size());
        if (dSnap.userData != nullptr && drawer->mMaterial != nullptr) {
            for (u32 slot = 0; slot < dSnap.userData->mTexGenNum; ++slot) {
                if (dSnap.userData->mTexMtxInfo[slot].mType != 0) {
                    J3DTexMtx* texMtx = drawer->mMaterial->getTexMtx(slot);
                    if (texMtx != nullptr) {
                        st.postTexMtxs.push_back({slot, texMtx->getTexMtxInfo()});
                    }
                }
            }
        }
        dSnap.postTexMtxCount = static_cast<u32>(st.postTexMtxs.size()) - dSnap.postTexMtxBegin;
        dSnap.packetBegin = st.dbPackets.size();
        const s32 numPackets = drawer->mNumPackets;
        DrawBufferPacketSnap* out = st.dbPackets.alloc_tail(static_cast<u32>(numPackets));
        u32 written = 0;
        for (s32 p = 0; p < numPackets; ++p) {
            if (p + 2 < numPackets) {
                __builtin_prefetch(drawer->mPackets[p + 2], 0, 1);
            }
            if (p + 1 < numPackets) {
                const auto* nextEntry = drawer->mPackets[p + 1];
                __builtin_prefetch(nextEntry->mShapePacket, 0, 1);
                if (nextEntry->mLightLoader != nullptr) {
                    __builtin_prefetch(nextEntry->mLightLoader, 0, 1);
                }
            }
            const auto* entry = drawer->mPackets[p];
            J3DShapePacket* pkt = entry->mShapePacket;
            ActorLightCtrl* loader = entry->mLightLoader;
            const bool hasLight = (loader != nullptr && loader->mAreaLightInf != nullptr);
            J3DShape* shape = pkt->mpShape;
            const bool sameShape = (shape == firstShape);
            const bool shapeVisible = sameShape ? firstShapeVisible : ((shape->mFlags & 1) == 0);
            if (!hasLight && !shapeVisible) continue;
            DrawBufferPacketSnap& pSnap = out[written++];
            pSnap.packet = pkt;
            pSnap.diffPtr = nullptr;
            pSnap.currentMtx = sameShape ? firstCurrentMtx : shape->mCurrentMtx;
            u32 flags = shapeVisible ? DrawBufferPacketSnap::kShapeVisibleBit : 0u;
            if (shapeVisible && !pkt->checkFlag(J3DShpFlag_Hidden)) {
                flags |= DrawBufferPacketSnap::kPacketVisibleBit;
            }
            if (hasLight) {
                if (loader->mSplitLightSnapGen == lightGen) {
                    pSnap.lightIdx = loader->mSplitLightSnapIdx;
                } else {
                    const s32 lIdx = static_cast<s32>(st.dbPacketLights.size());
                    st.dbPacketLights.push_back(*loader->getActorLight());
                    loader->mSplitLightSnapGen = lightGen;
                    loader->mSplitLightSnapIdx = lIdx;
                    pSnap.lightIdx = lIdx;
                }
            } else {
                pSnap.lightIdx = -1;
            }
            if (shapeVisible && pkt->mpDisplayListObj != nullptr) {
                const J3DDisplayListObj* dlObj = pkt->mpDisplayListObj;
                const u32 dlSize = dlObj->mSize;
                if (dlSize > 0) {
                    flags |= (dlSize & DrawBufferPacketSnap::kSizeMask);
                    if (dlObj->mpDisplayList[0] != dlObj->mpDisplayList[1]) {
                        pSnap.diffPtr = dlObj->mpDisplayList[0];
                    } else {
                        pSnap.diffOffset = st.diffDLBytes.append(dlObj->mpDisplayList[0], dlSize);
                        flags |= DrawBufferPacketSnap::kDiffInBufBit;
                    }
                }
            }
            pSnap.diffSizeAndFlags = flags;
        }
        st.dbPackets.count += written;
        dSnap.packetCount = written;
        st.dbDrawers.push_back(dSnap);
    }
    outCount = st.dbDrawers.size() - outBegin;
}

void capture_draw_buffers(SplitDrawState& st, const DrawBufferHolder* holder) {
    st.drawBufferHolder = holder;
    if (++st.dlSnapGen == 0) st.dlSnapGen = 1;
    if (++st.lightSnapGen == 0) st.lightSnapGen = 1;
    const s32 groupCount = holder->mBufferGroups.size();
    st.dbGroups.assign(static_cast<std::size_t>(groupCount), DrawBufferGroupSnap{});
    st.dbExecs.clear();
    st.dbDrawers.clear();
    st.dbPackets.clear();
    st.dbPacketLights.clear();
    st.postTexMtxs.clear();
    st.diffDLBytes.clear();

    for (s32 g = 0; g < groupCount; ++g) {
        if (g == MR::DrawBufferType_0x26) continue;
        const DrawBufferGroup& group = holder->mBufferGroups[g];
        if (group.mDrawCameraType == MR::CameraType_2D) continue;
        auto& gSnap = st.dbGroups[static_cast<std::size_t>(g)];
        gSnap.captured = true;
        gSnap.lightLoadType = group.mLightLoadType;
        gSnap.execBegin = static_cast<u32>(st.dbExecs.size());
        for (u32 e = 0; e < group.mActiveExecutors.size(); ++e) {
            const DrawBufferExecuter* exec = group.mActiveExecutors[e];
            const DrawBuffer* db = exec->mDrawBuffer;
            DrawBufferExecSnap eSnap{};
            eSnap.lightType = exec->mLightType;
            if (db && db->mNumActors > 0) {
                capture_drawer_range(st, db, 0, db->mNumOpaShapeDrawers, eSnap.opaDrawerBegin, eSnap.opaDrawerCount);
                capture_drawer_range(st, db, db->mNumOpaShapeDrawers, db->mNumShapeDrawers, eSnap.xluDrawerBegin, eSnap.xluDrawerCount);
            }
            st.dbExecs.push_back(eSnap);
        }
        gSnap.execCount = static_cast<u32>(st.dbExecs.size()) - gSnap.execBegin;
    }
}

void capture_shadows(SplitDrawState& st) {
    if (++st.shadowSnapGen == 0) st.shadowSnapGen = 1;
    const u32 gen = st.shadowSnapGen;
    st.shadows.clear();
    // Index 0 is the shared non-drawn sentinel snapshot.
    st.shadows.push_back(ShadowSnapshot{});
    if (!MR::isExistSceneObj(SceneObj_ShadowControllerHolder)) return;
    ShadowControllerHolder* holder = MR::getSceneObj<ShadowControllerHolder>(SceneObj_ShadowControllerHolder);
    const s32 count = holder->_C.size();
    for (s32 i = 0; i < count; ++i) {
        if (i + 2 < count) {
            __builtin_prefetch(holder->_C[i + 2], 0, 1);
        }
        ShadowController* ctrl = holder->_C[i];
        ctrl->mSplitSnapGen = gen;
        if (!ctrl->isDraw()) {
            ctrl->mSplitSnapIdx = 0;
            continue;
        }
        ShadowSnapshot snap{};
        snap.isDraw = true;
        snap.isProjected = ctrl->isProjected();
        snap.isFollowHostScale = ctrl->isFollowHostScale();
        snap.dropLength = ctrl->getDropLength();
        snap.projLength = ctrl->getProjectionLength();
        ctrl->getDropPos(&snap.dropPos);
        ctrl->getDropDir(&snap.dropDir);
        ctrl->getProjectionPos(&snap.projPos);
        ctrl->getProjectionNormal(&snap.projNorm);
        if (ctrl->mActor != nullptr) {
            snap.hostScale = ctrl->mActor->mScale;
        }
        if (ctrl->mDrawer != nullptr) {
            f32 sz[3] = {0.0f, 0.0f, 0.0f};
            ctrl->mDrawer->captureSplitGeometry(snap.drawerRadius, sz);
            snap.drawerSize.x = sz[0];
            snap.drawerSize.y = sz[1];
            snap.drawerSize.z = sz[2];
        }
        if (ctrl->_18 != nullptr) {
            snap.hasMtx18 = true;
            std::memcpy(snap.mtx18, ctrl->_18, sizeof(snap.mtx18));
        }
        ctrl->mSplitSnapIdx = static_cast<u32>(st.shadows.size());
        st.shadows.push_back(snap);
    }
}

bool is_in_movement_calc_anim(const NameObjCategoryList* calcAnimList, const NameObj* actor) {
    if (!calcAnimList || !actor) return false;
    static constexpr s32 kMoveCalcTypes[4] = {
        MR::CalcAnimType_ClippedMapParts,
        MR::CalcAnimType_Planet,
        MR::CalcAnimType_CollisionMapObj,
        MR::CalcAnimType_CollisionEnemy,
    };
    for (s32 t : kMoveCalcTypes) {
        if (t >= calcAnimList->mCategoryInfo.size()) continue;
        const auto& arr = calcAnimList->mCategoryInfo[t].mNameObjArr;
        for (s32 j = 0; j < arr.size(); ++j) {
            if (arr[j] == actor) return true;
        }
    }
    return false;
}

void capture_fur(SplitDrawState& st, const NameObjCategoryList* calcAnimList) {
    st.furManager = nullptr;
    st.furs.clear();
    if (!MR::isExistSceneObj(SceneObj_FurDrawManager)) return;
    FurDrawManager* mgr = MR::getFurDrawManager();
    st.furManager = mgr;
    for (u32 i = 0; i < mgr->mCounts[1]; ++i) {
        FurCtrl* ctrl = mgr->mFurCtrls[1][i];
        if (!MR::isClipped(ctrl->mActor) && !MR::isDead(ctrl->mActor) && !MR::isHiddenModel(ctrl->mActor) && ctrl->mVisible == 1) {
            J3DModelData* pModelData = ctrl->mModel->getModelData();
            if (MR::getJ3DModel(ctrl->mActor)->getShapePacket(ctrl->mShapeIndex)->checkFlag(0x10)) continue;
            if (pModelData->getShapeNodePointer(ctrl->mShapeIndex)->checkFlag(1)) continue;
            FurSnap fSnap{};
            fSnap.ctrl = ctrl;
            fSnap.furUVScale = ctrl->mFurUVScale;
            fSnap.isMovementCalcAnim = is_in_movement_calc_anim(calcAnimList, ctrl->mActor);
            fSnap.origCurrentMtx = pModelData->getShapeNodePointer(ctrl->mShapeIndex)->mCurrentMtx;
            if (ctrl->mDynamicParam.mLightParam->mLightType == -1) {
                ActorLightCtrl* lightCtrl = MR::getLightCtrl(ctrl->mActor);
                if (lightCtrl != nullptr && lightCtrl->mAreaLightInf != nullptr) {
                    fSnap.hasLight = true;
                    fSnap.lightInfo = *lightCtrl->getActorLight();
                }
            }
            st.furs.push_back(fSnap);
        }
    }
}

void capture_particles(SplitDrawState& st) {
    st.particleManager = nullptr;
    st.particleEmitters.clear();
    st.particleEmitterPtrs.clear();
    st.particleOrigEmitters.clear();
    std::memset(st.particleGroupOffset, 0, sizeof(st.particleGroupOffset));
    std::memset(st.particleGroupCount, 0, sizeof(st.particleGroupCount));

    if (!MR::isExistSceneObj(SceneObj_EffectSystem)) return;
    EffectSystem* effectSys = MR::getEffectSystem();
    if (!effectSys || !effectSys->mEmitterManager) return;
    JPAEmitterManager* mgr = effectSys->mEmitterManager;
    st.particleManager = mgr;
    PSMTXCopy(mgr->pWd->mYBBCamMtx, st.particleYBBCamMtx);

    const u32 maxGroup = std::min<u32>(SplitDrawState::kParticle3DGroupCount, mgr->gidMax);
    for (u32 g = 0; g < maxGroup; ++g) {
        st.particleGroupOffset[g] = static_cast<u32>(st.particleEmitters.size());
        for (JSULink<JPABaseEmitter>* pLink = mgr->pEmtrUseList[g].getFirst();
             pLink != mgr->pEmtrUseList[g].getEnd(); pLink = pLink->getNext()) {
            JPABaseEmitter* emtr = pLink->getObject();
            if (!emtr->checkStatus(0x04)) {
                st.particleEmitters.emplace_back();
                std::memcpy(st.particleEmitters.back().bytes, emtr, sizeof(JPABaseEmitter));
                st.particleOrigEmitters.push_back(emtr);
            }
        }
        st.particleGroupCount[g] = static_cast<u32>(st.particleEmitters.size()) - st.particleGroupOffset[g];
    }
    st.particleEmitterPtrs.reserve(st.particleEmitters.size());
    for (auto& copy : st.particleEmitters) {
        st.particleEmitterPtrs.push_back(copy.ptr());
    }
}

void fill_default_proj_and_viewport(const CameraContext* cam, f32 proj[7], f32 vp[6]) {
    proj[0] = 0.0f; // GX_PERSPECTIVE
    proj[1] = cam->mProjection.mMtx[0][0];
    proj[2] = cam->mProjection.mMtx[0][2];
    proj[3] = cam->mProjection.mMtx[1][1];
    proj[4] = cam->mProjection.mMtx[1][2];
    proj[5] = cam->mProjection.mMtx[2][2];
    proj[6] = cam->mProjection.mMtx[2][3];
    vp[0] = 0.0f;
    vp[1] = 0.0f;
    vp[2] = static_cast<f32>(MR::getFrameBufferWidth());
    vp[3] = static_cast<f32>(MR::getScreenHeight());
    vp[4] = 0.0f;
    vp[5] = 1.0f;
}

void capture_mario(SplitDrawState& st, MarioActor* pMario) {
    st.marioActor = pMario;
    st.marioSnap = MarioDrawSnapshot{};
    st.footPrintInfos.clear();
    if (!pMario) return;

    auto& m = st.marioSnap;
    m.valid = true;
    m.is481or482 = pMario->is481or482On();
    m.isAllHidden = pMario->isAllHidden();
    m.isHiddenModel = pMario->mFlag.mIsHiddenModel;
    m.isA61 = pMario->_A61;
    m.is1C3 = pMario->_1C3;
    m.isA58 = pMario->_A58;
    m.isEA4 = pMario->_EA4;
    m.is934 = pMario->_934;
    m.isFaceHidden = (pMario->_A5C == nullptr) || MR::isHiddenModel(pMario->_A5C);
    m.isHandHidden = (pMario->_A48 == nullptr) || MR::isHiddenModel(pMario->_A48);
    m.isIndirectHandHidden = (pMario->_A40 == nullptr) || MR::isHiddenModel(pMario->_A40);

    bool tornadoHidden = false;
    if (pMario->mTornadoMario != nullptr) {
        if (pMario->mMario->mMovementStates._F && pMario->mMario->_544 > 2) {
            tornadoHidden = true;
        } else if (!MR::isDead(pMario->mTornadoMario) &&
                   (MR::isBckPlaying(pMario->mTornadoMario, "MarioTornadoEnd") ||
                    MR::isBckPlaying(pMario->mTornadoMario, "MarioTornadoLoop"))) {
            tornadoHidden = true;
        }
    }
    m.isTornadoHidden = tornadoHidden;

    bool shadowVis = !(pMario->_482 || pMario->_481);
    if ((pMario->_A08 & 1) == 0) shadowVis = false;
    if (pMario->mPlayerMode == PlayerMode_Teresa) shadowVis = false;
    if (pMario->mBeeWallWalk && pMario->mMario->mMovementStates._1) shadowVis = false;
    if (pMario->_924 != nullptr && pMario->selectNoShadow(pMario->_924)) shadowVis = false;
    if (pMario->mMario->mMovementStates._F && pMario->mMario->_544 > 1) shadowVis = false;
    if (pMario->mMario->mSinkTimer > 180) shadowVis = false;
    m.isShadowVisible = shadowVis;

    bool silVis = !(pMario->_482 || pMario->_483 || pMario->_481);
    if (pMario->mMario->isStatusActive(MarioStatus_Sukekiyo)) silVis = false;
    if (pMario->mMario->mSinkTimer) silVis = false;
    if (pMario->mPlayerMode == PlayerMode_Teresa) silVis = false;
    if (pMario->_EA4 || pMario->_934) silVis = false;
    m.isSilhouetteVisible = silVis;

    m.isRecoveryWarpBubble = pMario->mMario->isVisibleRecoveryWarpBubble();
    m.currModel = pMario->mCurrModel;
    m.playerMode = pMario->mPlayerMode;
    m.frameCounter = pMario->_37C;
    m.dlSize = pMario->mDLSize;
    m.dlPtr = pMario->mDL[pMario->mCurrDL];

    m.isSpinEffectVisible = (pMario->_6D4 != 0.0f) && pMario->isEnableNerveChange();
    if (m.isSpinEffectVisible) {
        m.spinRadius = pMario->_6D4;
        m.spinHeight = pMario->_6D8;
        m.center2A0 = pMario->_2A0;
        m.headVec = pMario->mMario->mHeadVec;
        m.frontVec = pMario->mMario->mFrontVec;
        for (u32 i = 0; i < 130; ++i) {
            m.spinRand[i] = MR::getRandom();
        }
    }

    if (pMario->_B48 != nullptr && pMario->_B48->mPrintNum > 0) {
        const FootPrint* fp = pMario->_B48;
        m.hasFootPrint = true;
        m.footPrintTex = fp->_C;
        m.footPrint2C = fp->_2C;
        m.footPrint30 = fp->_30;
        m.footPrint34 = fp->_34;
        m.footPrintNum = fp->mPrintNum;
        st.footPrintInfos.assign(fp->mPrints, fp->mPrints + fp->mPrintNum);
        m.footPrints = st.footPrintInfos.data();
    }
}

bool can_split_frame(GameSystem* sys, GameScene*& outScene) {
    if (!galaxy::platform::split_enabled()) return false;
    MainLoopFramework* mlf = MainLoopFramework::sManager;
    if (!mlf || !mlf->mDoRenderFrame || mlf->mPreRenderCallback != nullptr) return false;
    if (!JUTXfb::sManager || JUTXfb::sManager->mBufferNum != 3) return false;
    if (!sys->isNormalPlayForSplit()) return false;
    if (!sys->mSceneController || !sys->mSceneController->isNormalSplitReady()) return false;

    GameScene* scene = static_cast<GameScene*>(sys->mSceneController->mScene);
    if (!scene || !scene->isNormalActionForSplit()) return false;
    if (scene->isDrawMirror()) return false;
    if (MR::isDemoActive()) return false;
    if (MR::isWipeActive() || !MR::isWipeOpen()) return false;
    if (MR::isExistSceneObj(SceneObj_SceneWipeHolder)) {
        WipeLayoutBase* curWipe = MR::getSceneObj<SceneWipeHolder>(SceneObj_SceneWipeHolder)->getCurrent();
        if (curWipe != nullptr && !MR::isDead(curWipe)) return false;
    }
    if (MR::isSystemWipeActive()) return false;
    if (sys->mSystemWipeHolder != nullptr &&
        (!sys->mSystemWipeHolder->isOpen() || sys->mSystemWipeHolder->isCurrentAlive())) return false;
    if (MR::isExistSceneObj(SceneObj_CenterScreenBlur) &&
        !MR::isDead(MR::getSceneObj<CenterScreenBlur>(SceneObj_CenterScreenBlur))) return false;
    if (MR::isExistSceneObj(SceneObj_BloomEffectSimple) &&
        MR::getSceneObj<ImageEffectBase>(SceneObj_BloomEffectSimple)->isVisible()) return false;
    if (MR::isExistSceneObj(SceneObj_ScreenBlurEffect) &&
        MR::getSceneObj<ImageEffectBase>(SceneObj_ScreenBlurEffect)->isVisible()) return false;
    if (MR::isExistSceneObj(SceneObj_DepthOfFieldBlur) &&
        MR::getSceneObj<ImageEffectBase>(SceneObj_DepthOfFieldBlur)->isVisible()) return false;
    if (MR::isRequestedCaptureOdhImage()) return false;
    if (sys->mHomeButtonLayout->isActive()) return false;
    if (sys->mErrorWatcher->isWarning()) return false;
    if (GameSystemFunction::isOccurredSystemWarning()) return false;
    if (SingletonHolder<GameSystemResetAndPowerProcess>::get()->isActive()) return false;
    if (GameSequenceFunction::isActiveSaveDataHandleSequence()) return false;
    if (sys->mObjHolder->mScreenPreserver != nullptr && sys->mObjHolder->mScreenPreserver->mIsActive) return false;
    if (sys->mObjHolder->mCaptureScreenDirector != nullptr &&
        sys->mObjHolder->mCaptureScreenDirector->getCurrentTiming() != nullptr) return false;
    if (MR::isExistSceneObj(SceneObj_StopSceneController) &&
        MR::getSceneObj<StopSceneController>(SceneObj_StopSceneController)->isSceneStopped()) return false;
    if (MR::isExistSceneObj(SceneObj_CameraDirector)) {
        CameraDirector* camDir = MR::getCameraDirector();
        if (camDir->mCover != nullptr && (camDir->mCover->_3C != 0 || camDir->mCover->_41)) return false;
    }

    if (MR::isExistSceneObj(SceneObj_MiiFacePartsHolder)) return false;
    if (!MR::isExistSceneObj(SceneObj_MarioHolder)) return false;
    MarioActor* pMario = MR::getMarioHolder()->getMarioActor();
    if (pMario == nullptr) return false;

    if (!galaxy::gx::bound_offscreen_available()) return false;
    if (!pMario->isEnableNerveChange()) return false;
    if (pMario->mBlackHole != nullptr) return false;
    if (pMario->_A61) return false;
    if (pMario->_390 != 0 || pMario->_3DA != 0) return false;
    if (pMario->_3D8 != 0 || pMario->_3DF != 0 || pMario->mPowerupCollected ||
        pMario->mTransforming || pMario->mSuperKinokoCollected) return false;
    if (pMario->mMario->_1C._3) return false;
    if (pMario->_1E4 != 0.0f) return false;
    if (pMario->_A6E != 0) return false;
    if (pMario->_1C3) return false;
    if (pMario->mCurrModel == 4 || pMario->mPlayerMode == 1) return false;
    if (pMario->mMario->isStatusActive(MarioStatus_FpView)) return false;
    if (pMario->mMario->isStatusActive(MarioStatus_Bury)) return false;
    if (pMario->mMario->isStatusActive(MarioStatus_Swim)) return false;
    if (pMario->mMario->isStatusActive(MarioStatus_Foo)) return false;
    if (pMario->mMario->isVisibleRecoveryWarpBubble()) return false;
    if (pMario->mMario->mDrawStates._1) return false;
    if (pMario->mMario->_97C != nullptr && pMario->mMario->_97C->getBlurOffset() != 0.0f) return false;
    if (pMario->mMario->_974 != nullptr) return false;
    if (pMario->_214 != nullptr && pMario->_214->_C == 3) return false;
    if ((pMario->_A08 & 2) != 0) return false;
    if (pMario->mBeeWallWalk) return false;
    if (pMario->_BC4) return false;
    if (pMario->_1C6) return false;
    if (pMario->_A0C != 0) return false;
    if (MR::isCameraInWater()) return false;
    if (NameObjListExecutor* exec = sys->mSceneController->getNameObjListExecutor()) {
        if (exec->mDrawList != nullptr &&
            static_cast<s32>(MR::DrawType_WaterCameraFilter) < exec->mDrawList->mCategoryInfo.size()) {
            const auto& arr = exec->mDrawList->mCategoryInfo[MR::DrawType_WaterCameraFilter].mNameObjArr;
            for (s32 i = 0; i < arr.size(); ++i) {
                const auto* filter = static_cast<const WaterCameraFilter*>(arr[i]);
                if (filter != nullptr && filter->mWaterAlpha > 0.0f) return false;
            }
        }
    }
    if (pMario->mSearchLight != nullptr && !MR::isDead(pMario->mSearchLight)) return false;

    outScene = scene;
    return true;
}

void helper_draw3d_entry(void* ctx) {
    auto& st = *static_cast<SplitDrawState*>(ctx);
    tl_last_shadow_ctrl = nullptr;
    tl_last_shadow_snap = nullptr;
    tl_active_drawer_snap = nullptr;
    gCurrentJ3DSysOverride = nullptr;
    JKRHeap* prevHeap = JKRHeap::sCurrentHeap;
    JKRHeap::sCurrentHeap = st.savedHeap;
    load_thread_draw_caches(st.preShadowCaches);
    st.secondaryGx.adopt_primary_on_helper();
    bool signaledShadow = false;
    try {
        if (st.runShadowTexOnHelper) {
            st.marioActor->drawShadowTexture();
            MR::reinitGX();
            if (st.marioSnap.isShadowVisible && st.marioActor->_214 != nullptr) {
                st.marioActor->_214->_307 = st.marioActor->mBeeWallWalk ? 0 : 1;
            }
            st.secondaryGx.snapshot_gx_data_for_secondary();
            st.secondaryJ3DSys = gMainJ3DSys;
            save_thread_draw_caches(st.preDrawCaches);
        } else {
            st.secondaryJ3DSys = gMainJ3DSys;
            st.preDrawCaches = st.preShadowCaches;
        }
        signaledShadow = true;
        st.shadowTexDone.signal();
        st.snapshotReady.wait();
        st.scene->drawMirror();
        st.scene->draw3D();
    } catch (...) {
        if (!signaledShadow) {
            st.secondaryJ3DSys = gMainJ3DSys;
            save_thread_draw_caches(st.preDrawCaches);
            st.shadowTexDone.signal();
        }
        save_thread_draw_caches(st.postDrawCaches);
        st.secondaryGx.release_primary_on_helper();
        JKRHeap::sCurrentHeap = prevHeap;
        throw;
    }
    save_thread_draw_caches(st.postDrawCaches);
    st.secondaryGx.release_primary_on_helper();
    JKRHeap::sCurrentHeap = prevHeap;
}

void emit_secondary_2d_preamble() {
    galaxy_gx_emit_secondary_2d_preamble(MR::getFrameBufferWidth(), MR::getScreenHeight());
}

void complete_split_draw(SplitDrawState& st, bool runEndRenderCopy) {
    if (!st.splitInFlight) return;
    galaxy::platform::join_helper_task();
    st.splitInFlight = false;
    galaxy::platform::set_split_particle_hooks(nullptr, nullptr);
    galaxy::platform::set_split_dl_reuse_hook(nullptr);

    // Restore J3DSys from post-draw2D secondary state, preserving mDrawBuffer slots.
    if (st.draw2DRecorded) {
        J3DDrawBuffer* db0 = gMainJ3DSys.mDrawBuffer[0];
        J3DDrawBuffer* db1 = gMainJ3DSys.mDrawBuffer[1];
        gMainJ3DSys = st.secondaryJ3DSys;
        gMainJ3DSys.mDrawBuffer[0] = db0;
        gMainJ3DSys.mDrawBuffer[1] = db1;

        Mtx curTdView;
        TDDraw::getViewMtx(curTdView);
        if (std::memcmp(curTdView, st.preDrawCaches.tdViewMtx, sizeof(curTdView)) == 0) {
            TDDraw::setViewMtx(st.postDrawCaches.tdViewMtx);
        }
        for (int i = 0; i < 8; ++i) {
            if (std::memcmp(&J3DSys::sTexCoordScaleTable[i], &st.preDrawCaches.texCoordScaleTable[i],
                            sizeof(J3DTexCoordScaleInfo)) == 0) {
                J3DSys::sTexCoordScaleTable[i] = st.postDrawCaches.texCoordScaleTable[i];
            }
        }
        if (std::memcmp(J3DShapeMtx::sMtxLoadCache, st.preDrawCaches.mtxLoadCache,
                        sizeof(st.preDrawCaches.mtxLoadCache)) == 0) {
            std::memcpy(J3DShapeMtx::sMtxLoadCache, st.postDrawCaches.mtxLoadCache,
                        sizeof(st.postDrawCaches.mtxLoadCache));
        }
        if (!st.had2DModels) {
            J3DShape::sEnvelopeFlag = st.postDrawCaches.envelopeFlag;
            J3DShapeMtx::sCurrentPipeline = st.postDrawCaches.currentPipeline;
            J3DShapeMtx::sCurrentScaleFlag = st.postDrawCaches.currentScaleFlag;
            J3DShapeMtx::sNBTFlag = st.postDrawCaches.nbtFlag;
            J3DShapeMtx::sLODFlag = st.postDrawCaches.lodFlag;
            J3DShapeMtx::sTexMtxLoadType = st.postDrawCaches.texMtxLoadType;
            J3DDifferedTexMtx::sTexGenBlock = st.postDrawCaches.texGenBlock;
            J3DDifferedTexMtx::sTexMtxObj = st.postDrawCaches.texMtxObj;
        }
    } else {
        load_thread_draw_caches(st.postDrawCaches);
    }
    gCurrentJ3DSysOverride = nullptr;

    if (st.particleManager != nullptr) {
        PSMTXCopy(st.particleYBBCamMtx, st.particleManager->pWd->mYBBCamMtx);
    }
    // Apply FurCtrl's post-draw shape mCurrentMtx mutation for non-movement-CalcAnim actors
    // (movement-CalcAnim actors like PlanetMap already updated mCurrentMtx for the next frame).
    for (const auto& fSnap : st.furs) {
        if (fSnap.isMovementCalcAnim) continue;
        J3DShape* pShape = fSnap.ctrl->mModel->getModelData()->getShapeNodePointer(fSnap.ctrl->mShapeIndex);
        if (pShape->mCurrentMtx.mMtxIdxRegA == fSnap.origCurrentMtx.mMtxIdxRegA &&
            pShape->mCurrentMtx.mMtxIdxRegB == fSnap.origCurrentMtx.mMtxIdxRegB) {
            pShape->mCurrentMtx.mMtxIdxRegA = 0x3C921780;
            pShape->mCurrentMtx.mMtxIdxRegB = 0x00F3CF3C;
        }
    }
    st.secondaryGx.finish_and_replay_on_primary();
    st.draw2DRecorded = false;

    if (runEndRenderCopy) {
        MainLoopFramework* mlf = MainLoopFramework::sManager;
        if (mlf->mDoRenderFrame) {
            mlf->copyXfb_triple();
        }
        mlf->calcCombinationRatio();
    }
}

} // namespace

bool try_split_frame_loop(GameSystem* sys) {
    MainLoopFramework* mlf = MainLoopFramework::sManager;
    mlf->beginRender();

    GameScene* scene = nullptr;
    if (!can_split_frame(sys, scene)) {
        if (mlf->mDoRenderFrame) {
            sys->draw();
        }
        mlf->endRender();
        sys->update();
        mlf->planNextFrame();
        mlf->completeDrawDone();
        sys->calcAnim();
        sys->mObjHolder->captureIfAllowForScreenPreserver();
        mlf->endFrame();
        mlf->waitForRetrace();
        return true;
    }

    auto& st = split_state();
    st.scene = scene;
    st.finishedEarly = false;

    // 1. Run the tiny pre-fork prologue sequentially on Game Thread:
    //    drawInit, initLightRegisterAll, drawOdhCapture, MiiFaceIcon/New.
    MR::drawInit();
    LightFunction::initLightRegisterAll();
    scene->drawOdhCapture();
    CategoryList::execute(MR::DrawType_MiiFaceIcon);
    CategoryList::execute(MR::DrawType_MiiFaceNew);

    // 2. Hand off primary GX context to Helper Thread (drains any due deferred draw syncs first).
    if (!st.secondaryGx.begin_split_primary()) {
        // Rare fallback if GX cannot split (e.g. error latched)
        scene->drawMirror();
        scene->draw3D();
        scene->draw2D();
        MR::reinitGX();
        sys->mSceneController->mPlayTimerScene->draw();
        sys->mSceneController->mScenarioSelectScene->draw();
        sys->mSequenceDirector->draw();
        sys->mObjHolder->drawStarPointer();
        sys->mObjHolder->drawBeforeEndRender();
        if (sys->mSystemWipeHolder != nullptr) sys->mSystemWipeHolder->draw();
        sys->mErrorWatcher->draw();
        sys->mHomeButtonLayout->draw();
        SingletonHolder<GameSystemResetAndPowerProcess>::get()->draw();
        mlf->endRender();
        sys->update();
        mlf->planNextFrame();
        mlf->completeDrawDone();
        sys->calcAnim();
        sys->mObjHolder->captureIfAllowForScreenPreserver();
        mlf->endFrame();
        mlf->waitForRetrace();
        return true;
    }

    // 3. Snapshot minimal state required by Mario's offscreen shadow texture pass before forking.
    MarioActor* pMario = MR::isExistSceneObj(SceneObj_MarioHolder) ? MR::getMarioHolder()->getMarioActor() : nullptr;
    NameObjListExecutor* exec = sys->mSceneController->getNameObjListExecutor();
    {
        galaxy::compat::HostAllocationScope host;

        // Camera & Mirror (can_split_frame guarantees !scene->isDrawMirror())
        st.hasCamera = MR::isExistSceneObj(SceneObj_CameraContext);
        if (st.hasCamera) {
            CameraContext* cam = MR::getSceneObj<CameraContext>(SceneObj_CameraContext);
            std::memcpy(st.cameraStorage, static_cast<const void*>(cam), sizeof(CameraContext));
        }
        st.isDrawMirror = false;
        st.hasMirror = MR::isExistSceneObj(SceneObj_MirrorCamera);
        if (st.hasMirror) {
            MirrorCamera* mir = MR::getMirrorCamera();
            std::memcpy(st.mirrorStorage, static_cast<const void*>(mir), sizeof(MirrorCamera));
        }

        capture_mario(st, pMario);
        if (pMario != nullptr && st.marioSnap.isShadowVisible && pMario->_214 != nullptr && pMario->_214->_C != 3 &&
            (pMario->_214->_304 || (pMario->_214->_306 && !(pMario->_214->_308 & 2)))) {
            MR::setMarioShadowVec(pMario->_214->_24);
        }
    }

    // DrawSync & capture pre-work on Game Thread before forking so update() can run concurrently.
    st.lensFlareDirector = nullptr;
    st.lensFlareTokenToSignal = 0;
    if (MR::isExistSceneObj(SceneObj_LensFlareDirector)) {
        LensFlareDirector* lfd = MR::getSceneObj<LensFlareDirector>(SceneObj_LensFlareDirector);
        st.lensFlareDirector = lfd;
        st.lensFlareTokenToSignal = static_cast<u16>(lfd->_7C + lfd->mDrawSyncTokenIndex);
        lfd->mDrawSyncTokenIndex ^= 1;
    }

    StarPointerDirector* spDir = sys->mObjHolder->mStarPointerDirector;
    st.starPointerSyncShouldRun = false;
    if (spDir != nullptr) {
        const bool v0 = spDir->getStarPointerLayout(WPAD_CHAN0)->mIsPointerValid;
        const bool v1 = spDir->getStarPointerLayout(WPAD_CHAN1)->mIsPointerValid;
        st.starPointerSyncShouldRun = (v0 || v1);
        if (st.starPointerSyncShouldRun && st.hasCamera && spDir->mPeekZ != nullptr) {
            fill_default_proj_and_viewport(st.cameraSnap(), spDir->mPeekZ->mProjectionParameters,
                                           spDir->mPeekZ->mViewportParameters);
        }
    }

    st.talkPeekZ = nullptr;
    if (MR::isExistSceneObj(SceneObj_TalkDirector)) {
        TalkDirector* td = MR::getSceneObj<TalkDirector>(SceneObj_TalkDirector);
        if (td != nullptr && td->mPeekZ != nullptr) {
            st.talkPeekZ = td->mPeekZ;
            if (st.hasCamera) {
                fill_default_proj_and_viewport(st.cameraSnap(), &td->mPeekZ->_20, &td->mPeekZ->_3C);
            }
            td->mPeekZ->_8 = 0;
        }
    }

    st.captureDirector = sys->mObjHolder->mCaptureScreenDirector;
    st.had2DModels = !exec->mBufferHolder->isBufferGroupEmpty(MR::DrawBufferType_Model3DFor2D) ||
                     !exec->mBufferHolder->isBufferGroupEmpty(MR::DrawBufferType_0x25) ||
                     !exec->mBufferHolder->isBufferGroupEmpty(MR::DrawBufferType_0x26);
    st.savedHeap = JKRHeap::sCurrentHeap;
    save_thread_draw_caches(st.preShadowCaches);
    st.shadowTexDone.reset();
    st.snapshotReady.reset();
    st.runShadowTexOnHelper = (pMario != nullptr);
    st.splitInFlight = true;
    st.draw2DRecorded = true;

    // 4. Fork game-helper immediately: it runs Mario's offscreen shadow texture + MR::reinitGX()
    //    in parallel with Game Thread's scene snapshot capture, then waits on snapshotReady for draw3D().
    galaxy::platform::start_helper_task(&helper_draw3d_entry, &st);

    // 5. Snapshot read-only 3D draw state under HostAllocationScope in parallel with helper's drawShadowTexture().
    {
        struct SnapshotSignalGuard {
            SplitSignal& sig;
            bool armed = true;
            ~SnapshotSignalGuard() {
                if (armed) sig.signal();
            }
        } snapGuard{st.snapshotReady};

        galaxy::compat::HostAllocationScope host;
        capture_draw_list(st, exec->mDrawList);
        capture_draw_buffers(st, exec->mBufferHolder);

        // LightDirector player light
        st.lightDirector = nullptr;
        st.hasPlayerActorLight = false;
        st.hasPlayerPointLight = false;
        if (MR::isExistSceneObj(SceneObj_LightDirector)) {
            LightDirector* ld = MR::getSceneObj<LightDirector>(SceneObj_LightDirector);
            st.lightDirector = ld;
            if (ld->_1C != nullptr && ld->_1C->mAreaLightInf != nullptr) {
                st.hasPlayerActorLight = true;
                st.playerActorLight = *ld->_1C->getActorLight();
            }
            if (ld->mPointCtrl != nullptr && ld->mPointCtrl->mCurrentInfo != nullptr) {
                st.hasPlayerPointLight = true;
                st.playerPointLight = *ld->mPointCtrl->mCurrentInfo;
            }
        }

        capture_shadows(st);
        capture_fur(st, exec->mCalcAnimList);
        capture_particles(st);

        // BloomEffect snapshot
        st.bloomOn = MR::isNormalBloomOn();
        st.bloomForEachModel = MR::isNormalBloomForEachModel();
        st.bloomEffect = nullptr;
        if (MR::isExistSceneObj(SceneObj_BloomEffect)) {
            BloomEffect* be = MR::getSceneObj<BloomEffect>(SceneObj_BloomEffect);
            st.bloomEffect = be;
            st.bloomSnap.visible = be->isVisible();
            st.bloomSnap._14 = be->_14;
            st.bloomSnap._18 = be->_18;
            st.bloomSnap._1C = be->_1C;
            st.bloomSnap._20 = be->_20;
            st.bloomSnap.fadeIntensity = be->getFadeIntensity();
        }

        galaxy::platform::set_split_particle_hooks(&particle_draw_hook, &particle_before_force_delete_hook);
        galaxy::platform::set_split_dl_reuse_hook(&dl_before_reuse_hook);
        snapGuard.armed = false;
        st.snapshotReady.signal();
    }

    // Wait for helper's drawShadowTexture() + MR::reinitGX() snapshot (normally already complete).
    st.shadowTexDone.wait();
    load_thread_draw_caches(st.preDrawCaches);
    gCurrentJ3DSysOverride = &st.secondaryJ3DSys;

    // 6. In parallel with helper draw3D(): record draw2D + UI tail + endGX into SecondaryGxStream.
    st.secondaryGx.enter_secondary();
    emit_secondary_2d_preamble();
    scene->draw2D();
    MR::reinitGX();
    sys->mSceneController->mPlayTimerScene->draw();
    sys->mSceneController->mScenarioSelectScene->draw();
    sys->mSequenceDirector->draw();
    sys->mObjHolder->drawStarPointer();
    sys->mObjHolder->drawBeforeEndRender();
    if (sys->mSystemWipeHolder != nullptr) {
        sys->mSystemWipeHolder->draw();
    }
    sys->mErrorWatcher->draw();
    sys->mHomeButtonLayout->draw();
    SingletonHolder<GameSystemResetAndPowerProcess>::get()->draw();
    mlf->endGX();
    st.secondaryGx.leave_secondary();

    // 6. Still in parallel with helper draw3D(): run game logic update() on Game Thread.
    //    Keep gCurrentJ3DSysOverride = &st.secondaryJ3DSys active across sys->update()
    //    so movement-time CalcAnim does not touch gMainJ3DSys; cleared in complete_split_draw().
    sys->update();

    // 7. Join helper draw3D(), restore J3DSys/caches, replay recorded 2D stream, and copy XFB.
    if (!st.finishedEarly) {
        complete_split_draw(st, true);
    }

    // 8. Finish frame normally (planNextFrame, completeDrawDone, calcAnim, ScreenPreserver, endFrame, waitForRetrace).
    mlf->planNextFrame();
    mlf->completeDrawDone();
    sys->calcAnim();
    sys->mObjHolder->captureIfAllowForScreenPreserver();
    mlf->endFrame();
    mlf->waitForRetrace();
    return true;
}

void finish_split_draw_early() {
    auto& st = split_state();
    if (!st.splitInFlight || galaxy::platform::on_helper_thread()) return;
    complete_split_draw(st, true);
    st.finishedEarly = true;
}

void poll_finish_split_draw() {
    auto& st = split_state();
    if (st.splitInFlight && !galaxy::platform::on_helper_thread() && galaxy::platform::helper_task_done()) {
        complete_split_draw(st, true);
        st.finishedEarly = true;
    }
}

const CameraContext* split_camera_context() noexcept {
    if (!galaxy::platform::on_helper_thread()) return nullptr;
    const auto& st = split_state();
    return (st.splitInFlight && st.hasCamera) ? st.cameraSnap() : nullptr;
}

const MirrorCamera* split_mirror_camera() noexcept {
    if (!galaxy::platform::on_helper_thread()) return nullptr;
    const auto& st = split_state();
    return (st.splitInFlight && st.hasMirror) ? st.mirrorSnap() : nullptr;
}

bool split_is_draw_mirror(bool& out) noexcept {
    if (!galaxy::platform::on_helper_thread()) return false;
    const auto& st = split_state();
    if (!st.splitInFlight) return false;
    out = st.isDrawMirror;
    return true;
}

bool split_execute_draw_category(NameObjCategoryList* pList, int idx) {
    if (!galaxy::platform::on_helper_thread()) return false;
    const auto& st = split_state();
    if (!st.splitInFlight || pList != st.drawList) return false;
    if (idx < 0 || static_cast<std::size_t>(idx) >= st.drawCategoryCount.size()) return false;
    const u32 offset = st.drawCategoryOffset[static_cast<std::size_t>(idx)];
    const u32 count = st.drawCategoryCount[static_cast<std::size_t>(idx)];
    pList->executeSnapshot(idx, count ? (st.drawObjs.data() + offset) : nullptr, count);
    return true;
}

namespace {
inline bool gx_color_eq(const GXColor& a, const GXColor& b) noexcept {
    u32 va, vb;
    std::memcpy(&va, &a, 4);
    std::memcpy(&vb, &b, 4);
    return va == vb;
}

inline bool light_info_eq(const LightInfo& a, const LightInfo& b) noexcept {
    return gx_color_eq(a.mColor, b.mColor) &&
           a.mIsFollowCamera == b.mIsFollowCamera &&
           std::memcmp(&a.mPos, &b.mPos, sizeof(Vec)) == 0;
}

inline bool actor_lights_eq(const ActorLightInfo& a, const ActorLightInfo& b) noexcept {
    return a.mAlpha2 == b.mAlpha2 &&
           light_info_eq(a.mInfo0, b.mInfo0) &&
           light_info_eq(a.mInfo1, b.mInfo1);
}

bool replay_draw_buffer(const DrawBufferHolder* pHolder, s32 drawBufferType, bool isOpa) {
    if (!galaxy::platform::on_helper_thread()) return false;
    auto& st = split_state();
    if (!st.splitInFlight || pHolder != st.drawBufferHolder) return false;
    if (drawBufferType < 0 || static_cast<std::size_t>(drawBufferType) >= st.dbGroups.size()) return false;
    const auto& gSnap = st.dbGroups[static_cast<std::size_t>(drawBufferType)];
    if (!gSnap.captured) return false;
    if (gSnap.execCount == 0) return true;

    j3dSys.mDrawMode = isOpa ? 3 : 4;
    if (gSnap.lightLoadType != -1) {
        MR::loadLight(gSnap.lightLoadType);
    }

    bool lightRegsValid = false;
    bool ambValid = false;
    ActorLightInfo lastLightInfo{};
    for (u32 e = 0; e < gSnap.execCount; ++e) {
        const auto& eSnap = st.dbExecs[gSnap.execBegin + e];
        if (eSnap.lightType != -1) {
            MR::loadLight(eSnap.lightType);
            lightRegsValid = false;
            ambValid = false;
        }
        J3DShape::sOldVcdVatCmd = nullptr;
        const u32 dBegin = isOpa ? eSnap.opaDrawerBegin : eSnap.xluDrawerBegin;
        const u32 dCount = isOpa ? eSnap.opaDrawerCount : eSnap.xluDrawerCount;
        bool vtxArraysValid = false;
        void* lastVtxPos = nullptr;
        void* lastVtxNrm = nullptr;
        GXColor* lastVtxCol = nullptr;
        bool lastHasNBT = false;
        bool mtxArraysValid = false;
        const Mtx* lastDrawMtx = nullptr;
        const Mtx33* lastNrmMtx = nullptr;
        const J3DMtxBuffer* lastMtxBuf = nullptr;
        const DrawBufferDrawerSnap* drawers = st.dbDrawers.data;
        const DrawBufferPacketSnap* packets = st.dbPackets.data;
        const ActorLightInfo* packetLights = st.dbPacketLights.data;
        for (u32 d = 0; d < dCount; ++d) {
            const auto& dSnap = drawers[dBegin + d];
            GXCallDisplayList(dSnap.matDLPtr, dSnap.matDLSize);
            if (dSnap.matLightFlags & 0x1u) ambValid = false;
            if (dSnap.matLightFlags & 0x2u) lightRegsValid = false;
            J3DShape* const firstShape = dSnap.firstShape;
            if (J3DShape::sOldVcdVatCmd != firstShape->mVcdVatCmd) {
                GXCallDisplayList(firstShape->mVcdVatCmd, J3DShape::kVcdVatDLSize);
                J3DShape::sOldVcdVatCmd = firstShape->mVcdVatCmd;
                vtxArraysValid = false;
            }
            dSnap.currentMtx.load();
            if (dSnap.userData != nullptr) {
                dSnap.userData->callDL();
                vtxArraysValid = false;
                lightRegsValid = false;
                ambValid = false;
            }
            tl_active_drawer_snap = dSnap.postTexMtxCount ? &dSnap : nullptr;

            auto tex_mtx_indices_safe = [](const J3DCurrentMtxInfo& cm) noexcept -> bool {
                if ((cm.mMtxIdxRegA & 0x3Fu) != 0u) return false;
                if (((cm.mMtxIdxRegA >> 6) & 0x3Fu) < 30u) return false;
                if (((cm.mMtxIdxRegA >> 12) & 0x3Fu) < 30u) return false;
                if (((cm.mMtxIdxRegA >> 18) & 0x3Fu) < 30u) return false;
                if (((cm.mMtxIdxRegA >> 24) & 0x3Fu) < 30u) return false;
                if ((cm.mMtxIdxRegB & 0x3Fu) < 30u) return false;
                if (((cm.mMtxIdxRegB >> 6) & 0x3Fu) < 30u) return false;
                if (((cm.mMtxIdxRegB >> 12) & 0x3Fu) < 30u) return false;
                if (((cm.mMtxIdxRegB >> 18) & 0x3Fu) < 30u) return false;
                return true;
            };
            u32 maxInstBatch = 0u;
            u16 instUseMtxIdx = 0u;
            if (dSnap.packetCount >= 2u && dSnap.userData == nullptr && firstShape != nullptr &&
                firstShape->mHasCachedVcdLo && (firstShape->mCachedVcdLo & 1u) == 0u &&
                firstShape->mMtxGroupNum == 1u && !firstShape->mHasPNMTXIdx && !firstShape->mHasNBT &&
                (firstShape->mFlags & (J3DShpFlag_NoMtx | 0x1Cu)) == 0u &&
                firstShape->getTexMtxLoadType() == 0u &&
                tex_mtx_indices_safe(dSnap.currentMtx) &&
                firstShape->mShapeMtx != nullptr && firstShape->mShapeMtx[0] != nullptr &&
                firstShape->mShapeMtx[0]->getType() == 0x534D5458u && // 'SMTX'
                firstShape->mShapeMtx[0]->getUseMtxNum() == 1u &&
                firstShape->mShapeDraw != nullptr && firstShape->mShapeDraw[0] != nullptr) {
                const u16 uIdx = firstShape->mShapeMtx[0]->getUseMtxIndex(0);
                if (uIdx != 0xFFFFu) {
                    instUseMtxIdx = uIdx;
                    maxInstBatch = firstShape->mShapeDraw[0]->getInstancedMaxBatch(firstShape->mCachedVtxStride);
                }
            }
            bool inInstancedVcd = false;
            auto leave_instanced_vcd = [&]() {
                if (inInstancedVcd) {
                    galaxy_gx_write_cp(0x50, firstShape->mCachedVcdLo);
                    dSnap.currentMtx.load();
                    inInstancedVcd = false;
                }
            };
            auto is_inst_pkt_ok = [&](const DrawBufferPacketSnap* q, const J3DVertexBuffer*& outVb,
                                      const float*& outPosMtx, const float*& outNrmMtx) noexcept -> bool {
                if (!q->shapeVisible() || !q->packetVisible()) return false;
                J3DShapePacket* qPkt = q->packet;
                if (!qPkt || qPkt->mpShape != firstShape) return false;
                if (qPkt->getUserArea() != nullptr || qPkt->mpTexMtxObj != nullptr) return false;
                if (q->currentMtx.mMtxIdxRegA != dSnap.currentMtx.mMtxIdxRegA ||
                    q->currentMtx.mMtxIdxRegB != dSnap.currentMtx.mMtxIdxRegB) return false;
                J3DModel* qMdl = qPkt->mpModel;
                J3DMtxBuffer* qMtxBuf = qPkt->mpMtxBuffer;
                if (!qMdl || !qMtxBuf) return false;
                if (qMtxBuf->mpDrawMtxArr[0] == qMtxBuf->mpDrawMtxArr[1]) return false;
                if (instUseMtxIdx >= qMtxBuf->mNativeMatrixCount) return false;
                if ((qMdl->mFlags & (J3DMdlFlag_SkinPosCpu | J3DMdlFlag_SkinNrmCpu)) != 0u) return false;
                const Mtx* qDraw = qMtxBuf->getDrawMtxPtr();
                const Mtx33* qNrm = qMtxBuf->getNrmMtxPtr();
                if (!qDraw || !qNrm) return false;
                outVb = qMdl->getVertexBuffer();
                outPosMtx = reinterpret_cast<const float*>(qDraw[instUseMtxIdx]);
                outNrmMtx = reinterpret_cast<const float*>(qNrm[instUseMtxIdx]);
                return true;
            };

            const DrawBufferPacketSnap* pEnd = packets + dSnap.packetBegin + dSnap.packetCount;
            for (const DrawBufferPacketSnap* pPtr = packets + dSnap.packetBegin; pPtr < pEnd; ++pPtr) {
                if (pPtr + 1 < pEnd) {
                    __builtin_prefetch(pPtr + 1, 0, 1);
                    if ((pPtr + 1)->packet != nullptr) {
                        __builtin_prefetch((pPtr + 1)->packet, 0, 1);
                    }
                }
                const auto& pSnap = *pPtr;
                if (pSnap.lightIdx >= 0) {
                    const ActorLightInfo& curLight = packetLights[pSnap.lightIdx];
                    const bool needLights = !lightRegsValid || !actor_lights_eq(curLight, lastLightInfo);
                    const bool needAmb = !ambValid || !gx_color_eq(curLight.mColor, lastLightInfo.mColor);
                    if (needLights || needAmb) {
                        leave_instanced_vcd();
                        LightFunction::loadActorLightInfoParts(&curLight, needLights, needAmb);
                        if (needLights) {
                            lastLightInfo.mInfo0 = curLight.mInfo0;
                            lastLightInfo.mInfo1 = curLight.mInfo1;
                            lastLightInfo.mAlpha2 = curLight.mAlpha2;
                            lightRegsValid = true;
                        }
                        if (needAmb) {
                            lastLightInfo.mColor = curLight.mColor;
                            ambValid = true;
                        }
                    }
                }
                if (pSnap.shapeVisible()) {
                    const u32 dlSize = pSnap.diffSize();
                    if (dlSize > 0) {
                        leave_instanced_vcd();
                        const void* dlPtr =
                            pSnap.diffInBuf() ? static_cast<const void*>(st.diffDLBytes.data + pSnap.diffOffset) : pSnap.diffPtr;
                        GXCallDisplayList(dlPtr, dlSize);
                        vtxArraysValid = false;
                        lightRegsValid = false;
                        ambValid = false;
                    }
                    if (pSnap.packetVisible()) {
                        if (maxInstBatch >= 2u && (pPtr + 1) < pEnd) {
                            const J3DVertexBuffer* vb0 = nullptr;
                            const float* posPtrs[10];
                            const float* nrmPtrs[10];
                            if (is_inst_pkt_ok(pPtr, vb0, posPtrs[0], nrmPtrs[0])) {
                                u32 batchCount = 1u;
                                const u32 limit = std::min<u32>(maxInstBatch, static_cast<u32>(pEnd - pPtr));
                                while (batchCount < limit) {
                                    const DrawBufferPacketSnap* q = pPtr + batchCount;
                                    if (q->diffSize() != 0u) break;
                                    if (q->lightIdx >= 0) {
                                        if (!lightRegsValid || !ambValid) break;
                                        const ActorLightInfo& qLight = packetLights[q->lightIdx];
                                        if (!actor_lights_eq(qLight, lastLightInfo) ||
                                            !gx_color_eq(qLight.mColor, lastLightInfo.mColor)) {
                                            break;
                                        }
                                    }
                                    const J3DVertexBuffer* qVb = nullptr;
                                    if (!is_inst_pkt_ok(q, qVb, posPtrs[batchCount], nrmPtrs[batchCount])) break;
                                    if (qVb->mCurrentVtxPos != vb0->mCurrentVtxPos ||
                                        qVb->mCurrentVtxNrm != vb0->mCurrentVtxNrm ||
                                        qVb->mCurrentVtxCol != vb0->mCurrentVtxCol) {
                                        break;
                                    }
                                    ++batchCount;
                                }
                                if (batchCount >= 2u) {
                                    const auto* instDL =
                                        firstShape->mShapeDraw[0]->getInstancedDL(firstShape->mCachedVtxStride, batchCount);
                                    if (instDL != nullptr) {
                                        if (!vtxArraysValid || lastHasNBT ||
                                            vb0->mCurrentVtxPos != lastVtxPos ||
                                            vb0->mCurrentVtxNrm != lastVtxNrm ||
                                            vb0->mCurrentVtxCol != lastVtxCol) {
                                            galaxy::compat::load_j3d_vtx_arrays(vb0->mCurrentVtxPos, vb0->mCurrentVtxNrm,
                                                                                vb0->mCurrentVtxCol, false);
                                            lastVtxPos = vb0->mCurrentVtxPos;
                                            lastVtxNrm = vb0->mCurrentVtxNrm;
                                            lastVtxCol = vb0->mCurrentVtxCol;
                                            lastHasNBT = false;
                                            vtxArraysValid = true;
                                        }
                                        J3DShapePacket* lastPkt = (pPtr + batchCount - 1)->packet;
                                        J3DModel* lastMdl = lastPkt->mpModel;
                                        lastMdl->getVertexBuffer()->setArray();
                                        j3dSys.setModel(lastMdl);
                                        j3dSys.setShapePacket(lastPkt);
                                        J3DShapeMtx::setLODFlag(lastMdl->checkFlag(J3DMdlFlag_EnableLOD) != 0);
                                        J3DShapeMtx::setCurrentPipeline(0);
                                        J3DShapeMtx::sCurrentScaleFlag = lastPkt->mpMtxBuffer->getDrawScaleFlagArray();
                                        J3DShapeMtx::sNBTFlag = false;
                                        J3DShape::sEnvelopeFlag = false;
                                        J3DShapeMtx::sTexMtxLoadType = firstShape->getTexMtxLoadType();
                                        J3DDifferedTexMtx::sTexGenBlock = nullptr;
                                        lastMdl->getModelData()->syncJ3DSysFlags();

                                        if (!inInstancedVcd) {
                                            galaxy_gx_flush_dirty_state();
                                            galaxy_gx_write_cp(0x50, firstShape->mCachedVcdLo | 1u);
                                            inInstancedVcd = true;
                                        }
                                        galaxy_gx_write_instanced_mtxs(posPtrs, nrmPtrs, batchCount);
                                        GXCallDisplayList(instDL->bytes.data(), static_cast<u32>(instDL->bytes.size()));
                                        pPtr += batchCount - 1u;
                                        continue;
                                    }
                                }
                            }
                        }

                        leave_instanced_vcd();
                        J3DShapePacket* pkt = pSnap.packet;
                        J3DShape* pktShape = pkt->mpShape;
                        const bool sameShape = (pktShape == firstShape);
                        bool skipVtxArrayLoad = false;
                        if (sameShape && pkt->mpModel != nullptr) {
                            const J3DVertexBuffer* vb = pkt->mpModel->getVertexBuffer();
                            const bool hasNBT = firstShape->mHasNBT;
                            if (vtxArraysValid && hasNBT == lastHasNBT && vb->mCurrentVtxPos == lastVtxPos &&
                                vb->mCurrentVtxNrm == lastVtxNrm && vb->mCurrentVtxCol == lastVtxCol) {
                                skipVtxArrayLoad = true;
                            } else {
                                lastVtxPos = vb->mCurrentVtxPos;
                                lastVtxNrm = vb->mCurrentVtxNrm;
                                lastVtxCol = vb->mCurrentVtxCol;
                                lastHasNBT = hasNBT;
                                vtxArraysValid = true;
                            }
                        } else {
                            vtxArraysValid = false;
                        }
                        J3DMtxBuffer* mtxBuf = pkt->mpMtxBuffer;
                        const Mtx* curDrawMtx = mtxBuf ? mtxBuf->getDrawMtxPtr() : nullptr;
                        const Mtx33* curNrmMtx =
                            mtxBuf ? (pktShape->mHasNBT ? (mtxBuf->mpBumpMtxArr[1] ? mtxBuf->getBumpMtxPtr(pktShape->mBumpMtxOffset) : nullptr)
                                                        : mtxBuf->getNrmMtxPtr())
                                   : nullptr;
                        const bool skipMtxArrayLoad =
                            (mtxArraysValid && curDrawMtx != nullptr && curNrmMtx != nullptr && j3dSys.mModelDrawMtx == curDrawMtx &&
                             j3dSys.mModelNrmMtx == curNrmMtx && curDrawMtx == lastDrawMtx && curNrmMtx == lastNrmMtx);
                        const bool skipBindNative = (skipMtxArrayLoad && mtxBuf == lastMtxBuf);
                        pkt->drawFastPrepared(&pSnap.currentMtx, skipVtxArrayLoad, skipMtxArrayLoad, skipBindNative);
                        if (curDrawMtx != nullptr && curNrmMtx != nullptr && j3dSys.mModelDrawMtx == curDrawMtx &&
                            j3dSys.mModelNrmMtx == curNrmMtx) {
                            mtxArraysValid = true;
                            lastDrawMtx = curDrawMtx;
                            lastNrmMtx = curNrmMtx;
                            lastMtxBuf = mtxBuf;
                        } else {
                            mtxArraysValid = false;
                            lastMtxBuf = nullptr;
                        }
                    }
                }
            }
            leave_instanced_vcd();
            tl_active_drawer_snap = nullptr;
        }
    }
    return true;
}
} // namespace

bool split_draw_buffer_opa(const DrawBufferHolder* pHolder, s32 drawBufferType) {
    return replay_draw_buffer(pHolder, drawBufferType, true);
}

bool split_draw_buffer_xlu(const DrawBufferHolder* pHolder, s32 drawBufferType) {
    return replay_draw_buffer(pHolder, drawBufferType, false);
}

const J3DTexMtxInfo* split_get_post_tex_mtx_info(u32 slot) noexcept {
    const auto* dSnap = tl_active_drawer_snap;
    if (!dSnap) return nullptr;
    const auto& st = split_state();
    for (u32 i = 0; i < dSnap->postTexMtxCount; ++i) {
        const auto& entry = st.postTexMtxs[dSnap->postTexMtxBegin + i];
        if (entry.slot == slot) return &entry.info;
    }
    return nullptr;
}

bool split_load_light_player(const LightDirector* pDirector) {
    if (!galaxy::platform::on_helper_thread()) return false;
    const auto& st = split_state();
    if (!st.splitInFlight || pDirector != st.lightDirector) return false;
    if (st.hasPlayerActorLight) {
        LightFunction::loadActorLightInfo(&st.playerActorLight);
    }
    if (st.hasPlayerPointLight) {
        LightFunction::loadPointLightInfo(&st.playerPointLight);
    }
    return true;
}

const ShadowSnapshot* split_find_shadow(const ShadowController* pController) noexcept {
    if (!pController || !galaxy::platform::on_helper_thread()) return nullptr;
    if (pController == tl_last_shadow_ctrl) return tl_last_shadow_snap;
    const auto& st = split_state();
    if (!st.splitInFlight) return nullptr;
    if (pController->mSplitSnapGen != st.shadowSnapGen || pController->mSplitSnapIdx >= st.shadows.size()) {
        return nullptr;
    }
    const ShadowSnapshot* snap = &st.shadows[pController->mSplitSnapIdx];
    tl_last_shadow_ctrl = pController;
    tl_last_shadow_snap = snap;
    return snap;
}

const TrapezeSnapshot* split_find_trapeze(const Trapeze* pTrapeze) noexcept {
    if (!pTrapeze || !galaxy::platform::on_helper_thread()) return nullptr;
    const auto& st = split_state();
    if (!st.splitInFlight) return nullptr;
    for (const auto& entry : st.trapezes) {
        if (entry.first == pTrapeze) return &entry.second;
    }
    return nullptr;
}

const BrightSnapshot* split_find_bright(const NameObj* pObj) noexcept {
    if (!pObj || !galaxy::platform::on_helper_thread()) return nullptr;
    const auto& st = split_state();
    if (!st.splitInFlight) return nullptr;
    for (const auto& entry : st.brights) {
        if (entry.first == pObj) return &entry.second;
    }
    return nullptr;
}

bool split_draw_fur(const FurDrawManager* pManager) {
    if (!galaxy::platform::on_helper_thread()) return false;
    const auto& st = split_state();
    if (!st.splitInFlight || pManager != st.furManager) return false;
    for (const auto& fSnap : st.furs) {
        fSnap.ctrl->drawFurSnapshot(fSnap.furUVScale, fSnap.hasLight ? &fSnap.lightInfo : nullptr);
    }
    return true;
}

bool split_lens_flare_draw_sync(const LensFlareDirector* pDirector) {
    if (!galaxy::platform::on_helper_thread()) return false;
    const auto& st = split_state();
    if (!st.splitInFlight || pDirector != st.lensFlareDirector) return false;
    DrawSyncManager::sInstance->pushBreakPoint();
    galaxy_gx_set_effect_draw_sync(st.lensFlareTokenToSignal, pDirector);
    return true;
}

bool split_star_pointer_draw_sync_should_run(bool& out) noexcept {
    if (!galaxy::platform::on_helper_thread()) return false;
    const auto& st = split_state();
    if (!st.splitInFlight) return false;
    out = st.starPointerSyncShouldRun;
    return true;
}

bool split_talk_peek_z_draw_sync(TalkPeekZ* pPeek) {
    if (!galaxy::platform::on_helper_thread()) return false;
    const auto& st = split_state();
    if (!st.splitInFlight || pPeek != st.talkPeekZ) return false;
    DrawSyncManager::sInstance->pushBreakPoint();
    GXSetDrawSync(pPeek->mDrawSync);
    return true;
}

bool split_bloom_state(bool& isOn, bool& forEachModel) noexcept {
    if (!galaxy::platform::on_helper_thread()) return false;
    const auto& st = split_state();
    if (!st.splitInFlight) return false;
    isOn = st.bloomOn;
    forEachModel = st.bloomForEachModel;
    return true;
}

const BloomDrawSnapshot* split_bloom_snapshot(const BloomEffect* pEffect) noexcept {
    if (!pEffect || !galaxy::platform::on_helper_thread()) return nullptr;
    const auto& st = split_state();
    if (!st.splitInFlight || pEffect != st.bloomEffect) return nullptr;
    return &st.bloomSnap;
}

const MarioDrawSnapshot* split_mario_snapshot(const MarioActor* pActor) noexcept {
    if (!pActor || !galaxy::platform::on_helper_thread()) return nullptr;
    const auto& st = split_state();
    if (!st.splitInFlight || pActor != st.marioActor || !st.marioSnap.valid) return nullptr;
    return &st.marioSnap;
}

bool split_capture_screen_if_allow(CaptureScreenDirector* pDirector, const char* pName) {
    if (!galaxy::platform::on_helper_thread()) return false;
    const auto& st = split_state();
    if (!st.splitInFlight || pDirector != st.captureDirector) return false;
    if (pName != nullptr && std::strcmp(pName, "Indirect") == 0) {
        pDirector->capture();
    }
    return true;
}

namespace {

struct VtableProbes {
    std::size_t calcAnimSlot = 0;
    std::size_t calcViewSlot = 0;
    std::size_t calcBaseMtxSlot = 0;
    const void* liveActorCalcAnim = nullptr;
    const void* liveActorCalcView = nullptr;
    const void* layoutActorCalcAnim = nullptr;
    const void* partsModelCalcAnim = nullptr;
    const void* modelObjCalcBaseMtx = nullptr;
    const void* modelObjNpcCalcBaseMtx = nullptr;
    bool valid = false;

    static bool extract_slot(const void* pmfBytes, std::size_t& outSlot) noexcept {
        std::uintptr_t words[2]{};
        std::memcpy(words, pmfBytes, sizeof(words));
#if defined(__aarch64__) || defined(__arm__)
        // ARM / AArch64 C++ ABI (IHI 0041 / IHI 0059 §3.2.1):
        // virtual PMF has (words[1] & 1) == 1, this_adj = words[1] >> 1 (must be 0), vtable byte offset = words[0].
        if (words[1] != 1u) return false;
        const std::size_t byteOff = static_cast<std::size_t>(words[0]);
#else
        // Generic Itanium C++ ABI (x86_64):
        // virtual PMF has (words[0] & 1) == 1, vtable byte offset = words[0] - 1, this_adj = words[1] == 0.
        if ((words[0] & 1u) == 0 || words[1] != 0) return false;
        const std::size_t byteOff = static_cast<std::size_t>(words[0] - 1u);
#endif
        if ((byteOff % sizeof(void*)) != 0) return false;
        outSlot = byteOff / sizeof(void*);
        return true;
    }

    static const void* vfn_at(const void* obj, std::size_t slot) noexcept {
        const void* const* vptr = *reinterpret_cast<const void* const* const*>(obj);
        return vptr[slot];
    }

    VtableProbes() noexcept {
        void (NameObj::*pCalcAnim)() = &NameObj::calcAnim;
        void (NameObj::*pCalcView)() = &NameObj::calcViewAndEntry;
        void (LiveActor::*pCalcBaseMtx)() = &LiveActor::calcAndSetBaseMtx;
        static_assert(sizeof(pCalcAnim) == 2 * sizeof(std::uintptr_t));
        static_assert(sizeof(pCalcView) == 2 * sizeof(std::uintptr_t));
        static_assert(sizeof(pCalcBaseMtx) == 2 * sizeof(std::uintptr_t));
        if (!extract_slot(&pCalcAnim, calcAnimSlot)) return;
        if (!extract_slot(&pCalcView, calcViewSlot)) return;
        if (!extract_slot(&pCalcBaseMtx, calcBaseMtxSlot)) return;

        NameObj nameProbe(NameObj::SplitProbeTag{});
        LiveActor liveProbe(NameObj::SplitProbeTag{});
        LayoutActor layoutProbe(NameObj::SplitProbeTag{});
        PartsModel partsProbe(NameObj::SplitProbeTag{});
        ModelObj modelObjProbe(NameObj::SplitProbeTag{});
        ModelObjNpc modelObjNpcProbe(NameObj::SplitProbeTag{});

        const void* baseCalcAnim = vfn_at(&nameProbe, calcAnimSlot);
        const void* baseCalcView = vfn_at(&nameProbe, calcViewSlot);
        liveActorCalcAnim = vfn_at(&liveProbe, calcAnimSlot);
        liveActorCalcView = vfn_at(&liveProbe, calcViewSlot);
        layoutActorCalcAnim = vfn_at(&layoutProbe, calcAnimSlot);
        const void* layoutCalcView = vfn_at(&layoutProbe, calcViewSlot);
        partsModelCalcAnim = vfn_at(&partsProbe, calcAnimSlot);
        const void* liveCalcBaseMtx = vfn_at(&liveProbe, calcBaseMtxSlot);
        modelObjCalcBaseMtx = vfn_at(&modelObjProbe, calcBaseMtxSlot);
        modelObjNpcCalcBaseMtx = vfn_at(&modelObjNpcProbe, calcBaseMtxSlot);

        valid = (liveActorCalcAnim != nullptr && liveActorCalcView != nullptr && layoutActorCalcAnim != nullptr &&
                 partsModelCalcAnim != nullptr && modelObjCalcBaseMtx != nullptr && modelObjNpcCalcBaseMtx != nullptr &&
                 liveActorCalcAnim != baseCalcAnim && layoutActorCalcAnim != baseCalcAnim &&
                 liveActorCalcAnim != layoutActorCalcAnim && partsModelCalcAnim != liveActorCalcAnim &&
                 partsModelCalcAnim != baseCalcAnim && liveActorCalcView != baseCalcView &&
                 layoutCalcView == baseCalcView && modelObjCalcBaseMtx != liveCalcBaseMtx &&
                 modelObjNpcCalcBaseMtx != liveCalcBaseMtx && modelObjCalcBaseMtx != modelObjNpcCalcBaseMtx);
    }
};

const VtableProbes& vtable_probes() noexcept {
    static const VtableProbes probes;
    return probes;
}

struct ModelCalcItem {
    LiveActor* actor = nullptr;
    ModelManager* mgr = nullptr;
    const void* keys[5]{};
    std::uintptr_t anmMtxBegin = 0;
    std::uintptr_t anmMtxEnd = 0;
    u32 weight = 1;
    u32 nextInBucket = ~0u;
};

struct SavedJointCallback {
    u16 jointIdx;
    J3DJointCallBack cb;
    void* userData;
};

struct KeyHashTable {
    struct Slot {
        const void* key = nullptr;
        u32 gen = 0;
        u32 itemIdx = 0;
    };
    std::vector<Slot> slots;
    u32 gen = 1;
    u32 count = 0;

    void init(u32 cap) {
        slots.assign(cap, Slot{});
        gen = 1;
        count = 0;
    }
    void clear() noexcept {
        count = 0;
        if (++gen == 0) {
            gen = 1;
            for (auto& s : slots) s.gen = 0;
        }
    }
    static u32 hash_ptr(const void* p) noexcept {
        std::uintptr_t x = reinterpret_cast<std::uintptr_t>(p);
        x >>= 4;
        x ^= x >> 16;
        return static_cast<u32>(x * 0x9e3779b1u);
    }
    void grow() {
        galaxy::compat::HostAllocationScope host;
        std::vector<Slot> old = std::move(slots);
        const u32 newCap = static_cast<u32>(old.size() * 2);
        slots.assign(newCap, Slot{});
        const u32 mask = newCap - 1;
        const u32 curGen = gen;
        for (const auto& s : old) {
            if (s.gen != curGen) continue;
            u32 pos = hash_ptr(s.key) & mask;
            while (slots[pos].gen == curGen) pos = (pos + 1) & mask;
            slots[pos] = s;
        }
    }
    u32 insert_or_find(const void* key, u32 itemIdx) {
        if (count * 2 >= slots.size()) grow();
        const u32 mask = static_cast<u32>(slots.size() - 1);
        const u32 curGen = gen;
        u32 pos = hash_ptr(key) & mask;
        for (;;) {
            auto& s = slots[pos];
            if (s.gen != curGen) {
                s.key = key;
                s.gen = curGen;
                s.itemIdx = itemIdx;
                ++count;
                return ~0u;
            }
            if (s.key == key) return s.itemIdx;
            pos = (pos + 1) & mask;
        }
    }
    u32 find(const void* key) const noexcept {
        const u32 mask = static_cast<u32>(slots.size() - 1);
        const u32 curGen = gen;
        u32 pos = hash_ptr(key) & mask;
        for (;;) {
            const auto& s = slots[pos];
            if (s.gen != curGen) return ~0u;
            if (s.key == key) return s.itemIdx;
            pos = (pos + 1) & mask;
        }
    }
};

struct ModelCalcBucket {
    u32 head = ~0u;
    u32 tail = ~0u;
    u32 weight = 0;
};

struct SplitCalcAnimState {
    J3DSys helperJ3DSys{};
    J3DTexCoordScaleInfo preTexCoordScaleTable[8]{};
    JKRHeap* savedHeap = nullptr;
    galaxy::gx::NativeGx* gxContext = nullptr;
    bool prepareNextFrame = true;

    // Wave 1A / 1C / Movement CalcAnim (parallel ModelManager::calcAnim grouped by shared J3DModelData / ResourceHolder / XanimeCore)
    std::vector<ModelCalcItem> modelItems;
    std::vector<u32> ufParent;
    std::vector<u32> rootToBucket;
    KeyHashTable keyTable;
    KeyHashTable actorTable;
    std::uintptr_t minAnmMtx = ~std::uintptr_t{0};
    std::uintptr_t maxAnmMtx = 0;
    u32 liveModelCount = 0;
    std::vector<ModelCalcBucket> buckets;
    std::vector<LiveActor*> collisionPostActors;
    std::vector<NameObj*> serialPostObjs;
    std::vector<SavedJointCallback> savedJointCbs;
    std::atomic<u32> nextBucket{0};

    // Wave 1B (Layouts in parallel with Player + PlayerDecoration)
    std::vector<LayoutActor*> layouts;
    std::vector<NameObj*> serialLayouts;
    std::atomic<u32> nextLayout{0};

    // Wave 2 (ShadowController + 3D viewCalc in parallel with ParticleCalcExecutor)
    ShadowControllerHolder* shadowHolder = nullptr;
    ShadowController* const* shadowList = nullptr;
    u32 shadowCount = 0;
    bool shadowFarClipEnabled = false;
    f32 shadowFarClip = 4000.0f;
    std::vector<J3DModel*> viewModels;
    std::vector<LiveActor*> specialViewActors;
    std::atomic<u32> nextShadow{0};
    std::atomic<u32> nextViewModel{0};
};

SplitCalcAnimState& calc_anim_state() {
    static SplitCalcAnimState* instance = [] {
        galaxy::compat::HostAllocationScope host;
        auto* st = new SplitCalcAnimState();
        st->modelItems.reserve(512);
        st->ufParent.reserve(512);
        st->rootToBucket.reserve(512);
        st->keyTable.init(1024);
        st->actorTable.init(512);
        st->buckets.reserve(256);
        st->collisionPostActors.reserve(128);
        st->serialPostObjs.reserve(64);
        st->savedJointCbs.reserve(32);
        st->layouts.reserve(64);
        st->serialLayouts.reserve(16);
        st->viewModels.reserve(512);
        st->specialViewActors.reserve(64);
        return st;
    }();
    return *instance;
}

template <typename Vec, typename T>
inline void host_push_back(Vec& vec, T&& value) {
    if (vec.size() == vec.capacity()) {
        galaxy::compat::HostAllocationScope host;
        vec.push_back(std::forward<T>(value));
    } else {
        vec.push_back(std::forward<T>(value));
    }
}

bool has_any_joint_callback(const J3DModelData* pModelData) noexcept {
    if (pModelData->mJointTree.mOwnerTreeBound) {
        return pModelData->mJointTree.mCallBackCount != 0u;
    }
    const u16 jointNum = pModelData->getJointNum();
    for (u16 j = 0; j < jointNum; ++j) {
        if (pModelData->getJointNodePointer(j)->getCallBack() != nullptr) {
            return true;
        }
    }
    return false;
}

bool is_model_manager_parallel_safe(ModelManager* mgr, bool prepareNextFrame) noexcept {
    if (!mgr) return false;
    J3DModel* mdl = mgr->getJ3DModel();
    if (!mdl || !mdl->mModelData || !mdl->mMtxBuffer) return false;
    if (mdl->mCalcCallBack != nullptr || mdl->mDeformData != nullptr || mdl->mSkinDeform != nullptr ||
        mdl->mVtxColorCalc != nullptr || mdl->mUnkCalc1 != nullptr || mdl->mUnkCalc2 != nullptr) {
        return false;
    }
    if (has_any_joint_callback(mdl->mModelData)) return false;
    if (prepareNextFrame && mgr->mDisplayListMaker != nullptr && mgr->mDisplayListMaker->mHasTexCoordScaleDiff) {
        const DisplayListMaker* dlm = mgr->mDisplayListMaker;
        const u16 matNum = mdl->mModelData->getMaterialNum();
        for (u16 i = 0; i < matNum; ++i) {
            if (dlm->mCurFlag[i] != 0 && (dlm->getDiffFlag(i) & J3DDiffFlag_TexCoordScale) != 0) {
                return false;
            }
        }
    }
    return true;
}

void fill_model_keys(ModelManager* mgr, const void* outKeys[5]) noexcept {
    J3DModel* mdl = mgr->getJ3DModel();
    outKeys[0] = mdl ? static_cast<const void*>(mdl->mModelData) : nullptr;
    const void* modelRes = mgr->mModelResourceHolder;
    const void* res = mgr->getResourceHolder();
    outKeys[1] = modelRes;
    outKeys[2] = (res != modelRes) ? res : nullptr;
    if (mgr->mXanimePlayer != nullptr && mgr->mXanimePlayer->mCore != nullptr) {
        outKeys[3] = mgr->mXanimePlayer->mCore->mJointList;
        outKeys[4] = mgr->mXanimePlayer->mCore->mTransformList;
    } else {
        outKeys[3] = nullptr;
        outKeys[4] = nullptr;
    }
}

u32 uf_find(std::vector<u32>& parent, u32 x) noexcept {
    while (parent[x] != x) {
        parent[x] = parent[parent[x]];
        x = parent[x];
    }
    return x;
}

void uf_unite(std::vector<u32>& parent, u32 a, u32 b) noexcept {
    a = uf_find(parent, a);
    b = uf_find(parent, b);
    if (a != b) {
        if (a < b) parent[b] = a;
        else parent[a] = b;
    }
}

void drain_root_components(SplitCalcAnimState& st, const u32* roots, u32 numRoots, bool prepareNextFrame) {
    const u32 n = static_cast<u32>(st.modelItems.size());
    J3DDisplayListObj::sSkipInterruptGuard = true;
    struct Guard {
        ~Guard() { J3DDisplayListObj::sSkipInterruptGuard = false; }
    } guard;
    for (u32 i = 0; i < n; ++i) {
        ModelManager* mgr = st.modelItems[i].mgr;
        if (mgr == nullptr) continue;
        const u32 r = uf_find(st.ufParent, i);
        bool match = false;
        for (u32 k = 0; k < numRoots; ++k) {
            if (r == roots[k]) {
                match = true;
                break;
            }
        }
        if (match) {
            st.modelItems[i].mgr = nullptr;
            st.modelItems[i].actor = nullptr;
            --st.liveModelCount;
            mgr->calcAnimParallel(prepareNextFrame);
        }
    }
}

void drain_conflicting_deferred(SplitCalcAnimState& st, const void* const keys[5], bool prepareNextFrame) {
    if (st.liveModelCount == 0) return;
    u32 roots[5];
    u32 numRoots = 0;
    for (int k = 0; k < 5; ++k) {
        if (!keys[k]) continue;
        const u32 hit = st.keyTable.find(keys[k]);
        if (hit == ~0u) continue;
        const u32 r = uf_find(st.ufParent, hit);
        bool dup = false;
        for (u32 j = 0; j < numRoots; ++j) {
            if (roots[j] == r) {
                dup = true;
                break;
            }
        }
        if (!dup) roots[numRoots++] = r;
    }
    if (numRoots == 0) return;
    drain_root_components(st, roots, numRoots, prepareNextFrame);
}

void drain_deferred_owning_anm_mtx(SplitCalcAnimState& st, const void* mtxPtr, bool prepareNextFrame) {
    if (!mtxPtr || st.liveModelCount == 0) return;
    const std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(mtxPtr);
    if (addr < st.minAnmMtx || addr >= st.maxAnmMtx) return;
    const u32 n = static_cast<u32>(st.modelItems.size());
    for (u32 i = 0; i < n; ++i) {
        const auto& item = st.modelItems[i];
        if (item.mgr != nullptr && addr >= item.anmMtxBegin && addr < item.anmMtxEnd) {
            const u32 root = uf_find(st.ufParent, i);
            drain_root_components(st, &root, 1, prepareNextFrame);
            return;
        }
    }
}

bool is_actor_deferred(const SplitCalcAnimState& st, const LiveActor* actor) noexcept {
    if (!actor || st.liveModelCount == 0) return false;
    const u32 idx = st.actorTable.find(actor);
    return idx != ~0u && st.modelItems[idx].mgr != nullptr;
}

void drain_model_buckets(SplitCalcAnimState& st) {
    const u32 numBuckets = static_cast<u32>(st.buckets.size());
    const bool prep = st.prepareNextFrame;
    for (;;) {
        const u32 bIdx = st.nextBucket.fetch_add(1, std::memory_order_relaxed);
        if (bIdx >= numBuckets) break;
        for (u32 idx = st.buckets[bIdx].head; idx != ~0u; idx = st.modelItems[idx].nextInBucket) {
            st.modelItems[idx].mgr->calcAnimParallel(prep);
        }
    }
}

void helper_wave1_models_entry(void* ctx) {
    auto& st = *static_cast<SplitCalcAnimState*>(ctx);
    galaxy::gx::ScopedWriteReportContext writeReport(st.gxContext);
    JKRHeap* prevHeap = JKRHeap::sCurrentHeap;
    JKRHeap::sCurrentHeap = st.savedHeap;
    gCurrentJ3DSysOverride = &st.helperJ3DSys;
    std::memcpy(J3DSys::sTexCoordScaleTable, st.preTexCoordScaleTable, sizeof(st.preTexCoordScaleTable));
    J3DDisplayListObj::sSkipInterruptGuard = true;
    struct Guard {
        JKRHeap* prev;
        ~Guard() {
            J3DDisplayListObj::sSkipInterruptGuard = false;
            gCurrentJ3DSysOverride = nullptr;
            JKRHeap::sCurrentHeap = prev;
        }
    } guard{prevHeap};
    drain_model_buckets(st);
}

void run_parallel_model_categories(SplitCalcAnimState& st, NameObjCategoryList* calcAnimList, const s32* categories,
                                   std::size_t categoryCount, bool prepareNextFrame) {
    const auto& probes = vtable_probes();
    st.modelItems.clear();
    st.ufParent.clear();
    st.keyTable.clear();
    st.actorTable.clear();
    st.minAnmMtx = ~std::uintptr_t{0};
    st.maxAnmMtx = 0;
    st.liveModelCount = 0;
    st.collisionPostActors.clear();
    st.serialPostObjs.clear();

    for (std::size_t c = 0; c < categoryCount; ++c) {
        const s32 idx = categories[c];
        if (idx < 0 || idx >= calcAnimList->mCategoryInfo.size()) continue;
        auto& info = calcAnimList->mCategoryInfo[idx];
        const s32 count = info.mNameObjArr.size();
        if (count == 0) continue;
        if (info.mExecuteBeforeFunction != nullptr) {
            (*info.mExecuteBeforeFunction)();
        }
        for (s32 i = 0; i < count; ++i) {
            if (i + 2 < count) {
                __builtin_prefetch(info.mNameObjArr[i + 2], 0, 1);
            }
            NameObj* obj = info.mNameObjArr[i];
            const void* calcAnimVfn = VtableProbes::vfn_at(obj, probes.calcAnimSlot);
            if (calcAnimVfn == probes.liveActorCalcAnim) {
                LiveActor* actor = static_cast<LiveActor*>(obj);
                if (actor->mFlag.mIsNoCalcAnim) continue;
                ModelManager* mgr = actor->mModelManager;
                if (mgr == nullptr) {
                    if (actor->mCollisionParts != nullptr) {
                        MR::setCollisionMtx(actor);
                    }
                    continue;
                }
                J3DModel* mdl = mgr->getJ3DModel();
                if (mdl == nullptr) {
                    if (actor->mCollisionParts != nullptr) {
                        MR::setCollisionMtx(actor);
                    }
                    continue;
                }

                // If a ModelObj / ModelObjNpc reads an earlier deferred actor's joint matrix, drain that owner first.
                const void* baseMtxVfn = VtableProbes::vfn_at(actor, probes.calcBaseMtxSlot);
                if (baseMtxVfn == probes.modelObjCalcBaseMtx) {
                    drain_deferred_owning_anm_mtx(st, static_cast<ModelObj*>(actor)->mMtx, prepareNextFrame);
                } else if (baseMtxVfn == probes.modelObjNpcCalcBaseMtx) {
                    drain_deferred_owning_anm_mtx(st, static_cast<ModelObjNpc*>(actor)->mMtx, prepareNextFrame);
                }

                mdl->setBaseScale(actor->mScale);
                actor->calcAndSetBaseMtx();

                const void* keys[5];
                fill_model_keys(mgr, keys);
                if (is_model_manager_parallel_safe(mgr, prepareNextFrame)) {
                    u32 weight = static_cast<u32>(mdl->mModelData->getJointNum()) +
                                 static_cast<u32>(mdl->mModelData->getMaterialNum()) * (prepareNextFrame ? 2u : 0u) + 1u;
                    ModelCalcItem item;
                    item.actor = actor;
                    item.mgr = mgr;
                    for (int k = 0; k < 5; ++k) item.keys[k] = keys[k];
                    if (mdl->mMtxBuffer != nullptr && mdl->mMtxBuffer->mpAnmMtx != nullptr) {
                        item.anmMtxBegin = reinterpret_cast<std::uintptr_t>(mdl->mMtxBuffer->mpAnmMtx);
                        item.anmMtxEnd = reinterpret_cast<std::uintptr_t>(mdl->mMtxBuffer->mpAnmMtx +
                                                                          mdl->mModelData->getJointNum());
                    }
                    item.weight = weight;
                    item.nextInBucket = ~0u;
                    const u32 itemIdx = static_cast<u32>(st.modelItems.size());
                    host_push_back(st.modelItems, item);
                    host_push_back(st.ufParent, itemIdx);
                    ++st.liveModelCount;
                    for (int k = 0; k < 5; ++k) {
                        if (keys[k] != nullptr) {
                            const u32 prev = st.keyTable.insert_or_find(keys[k], itemIdx);
                            if (prev != ~0u) {
                                uf_unite(st.ufParent, prev, itemIdx);
                            }
                        }
                    }
                    st.actorTable.insert_or_find(actor, itemIdx);
                    if (item.anmMtxBegin < item.anmMtxEnd) {
                        if (item.anmMtxBegin < st.minAnmMtx) st.minAnmMtx = item.anmMtxBegin;
                        if (item.anmMtxEnd > st.maxAnmMtx) st.maxAnmMtx = item.anmMtxEnd;
                    }
                    if (actor->mCollisionParts != nullptr) {
                        host_push_back(st.collisionPostActors, actor);
                    }
                } else {
                    // Save and clear any joint callbacks registered by actor->calcAndSetBaseMtx()
                    // on shared J3DModelData before draining earlier deferred items.
                    st.savedJointCbs.clear();
                    J3DModelData* modelData = mdl->mModelData;
                    if (modelData != nullptr) {
                        const u16 jointNum = modelData->getJointNum();
                        for (u16 j = 0; j < jointNum; ++j) {
                            J3DJoint* jnt = modelData->getJointNodePointer(j);
                            if (jnt->getCallBack() != nullptr || jnt->mCallBackUserData != nullptr) {
                                host_push_back(st.savedJointCbs, SavedJointCallback{j, jnt->getCallBack(), jnt->mCallBackUserData});
                                jnt->setCallBack(nullptr);
                                jnt->mCallBackUserData = nullptr;
                            }
                        }
                    }

                    drain_conflicting_deferred(st, keys, prepareNextFrame);

                    for (const auto& entry : st.savedJointCbs) {
                        J3DJoint* jnt = modelData->getJointNodePointer(entry.jointIdx);
                        jnt->setCallBack(entry.cb);
                        jnt->mCallBackUserData = entry.userData;
                    }

                    if (prepareNextFrame) {
                        mgr->calcAnim();
                    } else {
                        mgr->calc();
                    }
                    if (actor->mCollisionParts != nullptr) {
                        MR::setCollisionMtx(actor);
                    }
                }
                continue;
            }
            if (calcAnimVfn == probes.partsModelCalcAnim) {
                PartsModel* pm = static_cast<PartsModel*>(obj);
                if (is_actor_deferred(st, pm->mHost)) {
                    host_push_back(st.serialPostObjs, obj);
                    continue;
                }
                if (pm->mModelManager != nullptr) {
                    const void* keys[5];
                    fill_model_keys(pm->mModelManager, keys);
                    drain_conflicting_deferred(st, keys, prepareNextFrame);
                }
                pm->calcAnim();
                continue;
            }
            // Custom calcAnim() overrides (e.g. HoneyQueen, HipDropSwitch, Plant, Sky, ItemBlock)
            // execute in-place so child ModelObjs / LOD models immediately after them observe up-to-date matrices.
            obj->calcAnim();
        }
    }

    if (st.liveModelCount > 0) {
        const u32 n = static_cast<u32>(st.modelItems.size());
        u32 totalWeight = 0;
        {
            galaxy::compat::HostAllocationScope host;
            st.rootToBucket.assign(n, ~0u);
            st.buckets.clear();
            for (u32 i = 0; i < n; ++i) {
                if (st.modelItems[i].mgr == nullptr) continue;
                const u32 root = uf_find(st.ufParent, i);
                u32 bIdx = st.rootToBucket[root];
                if (bIdx == ~0u) {
                    bIdx = static_cast<u32>(st.buckets.size());
                    st.rootToBucket[root] = bIdx;
                    st.buckets.push_back(ModelCalcBucket{i, i, st.modelItems[i].weight});
                } else {
                    auto& bucket = st.buckets[bIdx];
                    st.modelItems[bucket.tail].nextInBucket = i;
                    bucket.tail = i;
                    bucket.weight += st.modelItems[i].weight;
                }
                totalWeight += st.modelItems[i].weight;
            }
            if (st.buckets.size() >= 2 && totalWeight >= 16) {
                std::sort(st.buckets.begin(), st.buckets.end(),
                          [](const ModelCalcBucket& a, const ModelCalcBucket& b) { return a.weight > b.weight; });
            }
        }

        if (st.buckets.size() >= 2 && totalWeight >= 16) {
            st.helperJ3DSys = gMainJ3DSys;
            std::memcpy(st.preTexCoordScaleTable, J3DSys::sTexCoordScaleTable, sizeof(st.preTexCoordScaleTable));
            st.savedHeap = JKRHeap::sCurrentHeap;
            st.gxContext = galaxy::gx::bound_gx_context();
            st.prepareNextFrame = prepareNextFrame;
            st.nextBucket.store(0, std::memory_order_relaxed);
            galaxy::platform::start_helper_task(&helper_wave1_models_entry, &st);
            J3DDisplayListObj::sSkipInterruptGuard = true;
            try {
                drain_model_buckets(st);
            } catch (...) {
                J3DDisplayListObj::sSkipInterruptGuard = false;
                galaxy::platform::join_helper_task();
                throw;
            }
            J3DDisplayListObj::sSkipInterruptGuard = false;
            galaxy::platform::join_helper_task();
        } else {
            J3DDisplayListObj::sSkipInterruptGuard = true;
            for (const auto& bucket : st.buckets) {
                for (u32 idx = bucket.head; idx != ~0u; idx = st.modelItems[idx].nextInBucket) {
                    st.modelItems[idx].mgr->calcAnimParallel(prepareNextFrame);
                }
            }
            J3DDisplayListObj::sSkipInterruptGuard = false;
        }
    }

    for (LiveActor* actor : st.collisionPostActors) {
        MR::setCollisionMtx(actor);
    }

    for (NameObj* obj : st.serialPostObjs) {
        obj->calcAnim();
    }
}

void drain_layouts(SplitCalcAnimState& st) {
    const u32 count = static_cast<u32>(st.layouts.size());
    for (;;) {
        const u32 idx = st.nextLayout.fetch_add(1, std::memory_order_relaxed);
        if (idx >= count) break;
        LayoutActor* la = st.layouts[idx];
        if (MR::isExecuteCalcAnimLayout(la)) {
            la->mLayoutManager->calcAnim();
        }
    }
}

void helper_wave1b_layouts_entry(void* ctx) {
    auto& st = *static_cast<SplitCalcAnimState*>(ctx);
    JKRHeap* prevHeap = JKRHeap::sCurrentHeap;
    JKRHeap::sCurrentHeap = st.savedHeap;
    struct Guard {
        JKRHeap* prev;
        ~Guard() { JKRHeap::sCurrentHeap = prev; }
    } guard{prevHeap};
    drain_layouts(st);
}

void drain_wave2_items(SplitCalcAnimState& st) {
    const u32 shadowCount = st.shadowCount;
    for (;;) {
        const u32 base = st.nextShadow.fetch_add(2, std::memory_order_relaxed);
        if (base >= shadowCount) break;
        const u32 end = std::min(base + 2u, shadowCount);
        for (u32 idx = base; idx < end; ++idx) {
            ShadowController* ctrl = st.shadowList[idx];
            if (st.shadowFarClipEnabled) {
                ctrl->updateFarClipping(st.shadowFarClip);
            }
            ctrl->updateParallel();
        }
    }
    const u32 viewCount = static_cast<u32>(st.viewModels.size());
    for (;;) {
        const u32 base = st.nextViewModel.fetch_add(8, std::memory_order_relaxed);
        if (base >= viewCount) break;
        const u32 end = std::min(base + 8u, viewCount);
        for (u32 idx = base; idx < end; ++idx) {
            st.viewModels[idx]->viewCalc();
        }
    }
}

void helper_wave2_entry(void* ctx) {
    auto& st = *static_cast<SplitCalcAnimState*>(ctx);
    galaxy::gx::ScopedWriteReportContext writeReport(st.gxContext);
    JKRHeap* prevHeap = JKRHeap::sCurrentHeap;
    JKRHeap::sCurrentHeap = st.savedHeap;
    gCurrentJ3DSysOverride = nullptr;
    struct Guard {
        JKRHeap* prev;
        ~Guard() { JKRHeap::sCurrentHeap = prev; }
    } guard{prevHeap};
    drain_wave2_items(st);
}

bool can_split_calc_anim(GameScene* scene) {
    if (!galaxy::platform::split_enabled()) return false;
    if (galaxy::platform::helper_task_active()) return false;
    if (!scene || !scene->isNormalActionForSplit()) return false;
    if (MR::isDemoActive()) return false;
    GameSystem* sys = SingletonHolder<GameSystem>::get();
    if (!sys || !sys->isNormalPlayForSplit()) return false;
    if (!sys->mSceneController || !sys->mSceneController->isNormalSplitReady()) return false;
    if (sys->mSceneController->mScene != scene) return false;
    if (MR::isExistSceneObj(SceneObj_StopSceneController) &&
        MR::getSceneObj<StopSceneController>(SceneObj_StopSceneController)->isSceneStopped()) return false;
    if (MR::isExistSceneObj(SceneObj_MiiFacePartsHolder)) return false;
    return vtable_probes().valid;
}

} // namespace

bool try_split_movement_calc_anim() {
    poll_finish_split_draw();
    if (!galaxy::platform::split_enabled()) return false;
    if (galaxy::platform::helper_task_active()) return false;
    GameSystem* sys = SingletonHolder<GameSystem>::get();
    if (!sys || !sys->isNormalPlayForSplit()) return false;
    if (!sys->mSceneController || !sys->mSceneController->isNormalSplitReady()) return false;
    GameScene* scene = static_cast<GameScene*>(sys->mSceneController->mScene);
    if (!can_split_calc_anim(scene)) return false;

    NameObjListExecutor* exec = sys->mSceneController->getNameObjListExecutor();
    if (!exec || !exec->mCalcAnimList) return false;

    static constexpr s32 kMoveCalcCategories[4] = {
        MR::CalcAnimType_ClippedMapParts,
        MR::CalcAnimType_Planet,
        MR::CalcAnimType_CollisionMapObj,
        MR::CalcAnimType_CollisionEnemy,
    };
    s32 totalObjs = 0;
    for (s32 cat : kMoveCalcCategories) {
        if (cat < exec->mCalcAnimList->mCategoryInfo.size()) {
            totalObjs += exec->mCalcAnimList->mCategoryInfo[cat].mNameObjArr.size();
        }
    }
    if (totalObjs < 2) return false;

    auto& st = calc_anim_state();
    const bool prepareNextFrame = galaxy::platform::main_render_pacer().prepare_next_frame();
    run_parallel_model_categories(st, exec->mCalcAnimList, kMoveCalcCategories, 4, prepareNextFrame);
    return true;
}

bool try_split_game_scene_calc_anim(GameScene* pScene) {
    if (!can_split_calc_anim(pScene)) {
        return false;
    }

    GameSystem* sys = SingletonHolder<GameSystem>::get();
    NameObjListExecutor* exec = sys->mSceneController->getNameObjListExecutor();
    if (!exec || !exec->mCalcAnimList || !exec->mBufferHolder) {
        return false;
    }

    auto& st = calc_anim_state();
    const auto& probes = vtable_probes();
    const bool prepareNextFrame = galaxy::platform::main_render_pacer().prepare_next_frame();

    MR::loadViewMtx();

    // Wave 1A: Primary independent 3D actor categories (Environment, MapObj, NPC, Ride, Enemy).
    static constexpr s32 kWave1ACategories[5] = {
        MR::CalcAnimType_Environment,
        MR::CalcAnimType_MapObj,
        MR::CalcAnimType_NPC,
        MR::CalcAnimType_Ride,
        MR::CalcAnimType_Enemy,
    };
    run_parallel_model_categories(st, exec->mCalcAnimList, kWave1ACategories, 5, prepareNextFrame);

    // Wave 1B: Player + PlayerDecoration on Game Thread in parallel with Layout + LayoutDecoration on game-helper.
    {
        galaxy::compat::HostAllocationScope host;
        st.layouts.clear();
        st.serialLayouts.clear();
        static constexpr s32 kLayoutCategories[2] = {
            MR::CalcAnimType_Layout,
            MR::CalcAnimType_LayoutDecoration,
        };
        for (s32 cat : kLayoutCategories) {
            if (cat >= exec->mCalcAnimList->mCategoryInfo.size()) continue;
            auto& info = exec->mCalcAnimList->mCategoryInfo[cat];
            if (info.mNameObjArr.size() == 0) continue;
            if (info.mExecuteBeforeFunction != nullptr) {
                (*info.mExecuteBeforeFunction)();
            }
            for (s32 i = 0; i < info.mNameObjArr.size(); ++i) {
                NameObj* obj = info.mNameObjArr[i];
                if (VtableProbes::vfn_at(obj, probes.calcAnimSlot) == probes.layoutActorCalcAnim) {
                    st.layouts.push_back(static_cast<LayoutActor*>(obj));
                } else {
                    st.serialLayouts.push_back(obj);
                }
            }
        }
    }

    if (!st.layouts.empty()) {
        st.savedHeap = JKRHeap::sCurrentHeap;
        st.nextLayout.store(0, std::memory_order_relaxed);
        galaxy::platform::start_helper_task(&helper_wave1b_layouts_entry, &st);
        try {
            CategoryList::execute(MR::CalcAnimType_Player);
            CategoryList::execute(MR::CalcAnimType_PlayerDecoration);
            drain_layouts(st);
        } catch (...) {
            galaxy::platform::join_helper_task();
            throw;
        }
        galaxy::platform::join_helper_task();
    } else {
        CategoryList::execute(MR::CalcAnimType_Player);
        CategoryList::execute(MR::CalcAnimType_PlayerDecoration);
    }
    for (NameObj* obj : st.serialLayouts) {
        obj->calcAnim();
    }

    // Wave 1C: Secondary 3D actor categories (MapObjDecoration + Item merged, then UNK_0x12, MirrorMapObj).
    static constexpr s32 kWave1CCategories[2] = {
        MR::CalcAnimType_MapObjDecoration,
        MR::CalcAnimType_Item,
    };
    run_parallel_model_categories(st, exec->mCalcAnimList, kWave1CCategories, 2, prepareNextFrame);

    CategoryList::execute(MR::CalcAnimType_UNK_0x12);
    CategoryList::execute(MR::CalcAnimType_MirrorMapObj);

    // Wave 2: entryDrawBuffer2D sequentially (tiny), then ShadowControllerHolder + 3D viewCalc in parallel with Particles.
    TMtx34f idMtx;
    idMtx.identity();
    PSMTXCopy(idMtx, j3dSys.mViewMtx);
    CategoryList::entryDrawBuffer2D();
    MR::loadViewMtx();

    st.shadowHolder = nullptr;
    st.shadowList = nullptr;
    st.shadowCount = 0;
    st.shadowFarClipEnabled = false;
    st.shadowFarClip = 4000.0f;
    bool shadowHandled = false;
    if (MR::isExistSceneObj(SceneObj_ShadowControllerHolder) && exec->mMovementList != nullptr &&
        static_cast<s32>(MR::MovementType_ShadowControllerHolder) < exec->mMovementList->mCategoryInfo.size()) {
        ShadowControllerHolder* sh = MR::getSceneObj<ShadowControllerHolder>(SceneObj_ShadowControllerHolder);
        const auto& shArr = exec->mMovementList->mCategoryInfo[MR::MovementType_ShadowControllerHolder].mNameObjArr;
        if (shArr.size() == 1 && shArr[0] == sh) {
            shadowHandled = true;
            if ((sh->getFlag() & 1u) == 0 && sh->_18.size() > 0) {
                st.shadowHolder = sh;
                st.shadowList = sh->_18.begin();
                st.shadowCount = static_cast<u32>(sh->_18.size());
                st.shadowFarClipEnabled = sh->_24;
                st.shadowFarClip = sh->mFarClip;
            }
        }
    }
    if (!shadowHandled) {
        CategoryList::execute(MR::MovementType_ShadowControllerHolder);
    }

    {
        galaxy::compat::HostAllocationScope host;
        st.viewModels.clear();
        st.specialViewActors.clear();
        const auto& groups = exec->mBufferHolder->mExecuteLists[MR::CameraType_3D];
        for (s32 g = 0; g < groups.size(); ++g) {
            const DrawBufferGroup* group = groups[g];
            for (u32 e = 0; e < group->mActiveExecutors.size(); ++e) {
                const DrawBufferExecuter* dbExec = group->mActiveExecutors[e];
                for (s32 a = 0; a < dbExec->mNumActors; ++a) {
                    if (a + 2 < dbExec->mNumActors) {
                        __builtin_prefetch(dbExec->mActors[a + 2], 0, 1);
                    }
                    LiveActor* actor = dbExec->mActors[a];
                    if (VtableProbes::vfn_at(actor, probes.calcViewSlot) == probes.liveActorCalcView) {
                        if (prepareNextFrame && !actor->mFlag.mIsNoCalcView && actor->mModelManager != nullptr) {
                            J3DModel* mdl = actor->mModelManager->getJ3DModel();
                            if (mdl != nullptr && mdl->mMtxBuffer != nullptr &&
                                mdl->mMtxBuffer->mpDrawMtxArr[0] != mdl->mMtxBuffer->mpDrawMtxArr[1]) {
                                st.viewModels.push_back(mdl);
                            } else {
                                st.specialViewActors.push_back(actor);
                            }
                        }
                    } else {
                        st.specialViewActors.push_back(actor);
                    }
                }
            }
        }
    }

    const u32 totalWave2 = st.shadowCount + static_cast<u32>(st.viewModels.size());
    if (totalWave2 > 0) {
        st.savedHeap = JKRHeap::sCurrentHeap;
        st.gxContext = galaxy::gx::bound_gx_context();
        st.nextShadow.store(0, std::memory_order_relaxed);
        st.nextViewModel.store(0, std::memory_order_relaxed);
        galaxy::platform::start_helper_task(&helper_wave2_entry, &st);
        try {
            CategoryList::execute(MR::CalcAnimType_AnimParticle);
            CategoryList::execute(MR::CalcAnimType_AnimParticleIgnorePause);
            drain_wave2_items(st);
        } catch (...) {
            galaxy::platform::join_helper_task();
            throw;
        }
        galaxy::platform::join_helper_task();
    } else {
        CategoryList::execute(MR::CalcAnimType_AnimParticle);
        CategoryList::execute(MR::CalcAnimType_AnimParticleIgnorePause);
    }

    if (st.shadowHolder != nullptr) {
        st.shadowHolder->_18.clear();
    }

    for (LiveActor* actor : st.specialViewActors) {
        actor->calcViewAndEntry();
    }

    return true;
}

} // namespace galaxy::game
