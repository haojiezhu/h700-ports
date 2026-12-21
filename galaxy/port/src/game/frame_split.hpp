#pragma once

#include <JSystem/JGeometry/TVec.hpp>
#include <revolution/types.h>

class BloomEffect;
class CameraContext;
class CaptureScreenDirector;
class DrawBufferHolder;
class FootPrint;
class FurDrawManager;
class GameScene;
class GameSystem;
class LensFlareDirector;
class LightDirector;
class MarioActor;
class MirrorCamera;
class NameObjCategoryList;
class ShadowController;
class TalkPeekZ;
class JUTTexture;
class FootPrintInfo;
class NameObj;
class Trapeze;
struct J3DTexMtxInfo;

namespace galaxy::game {

// Entry point called from GameSystem::frameLoop().
// Returns true if the entire frame was executed via the split pipeline,
// or false to fall back to the original sequential frameLoop().
bool try_split_frame_loop(GameSystem* pGameSystem);

// Entry point called from GameScene::calcAnim().
// Returns true if GameScene::calcAnim() was executed via the Stage 2 parallel fan-out,
// or false to fall back to the original sequential calcAnim().
bool try_split_game_scene_calc_anim(GameScene* pScene);

// Entry point called from SceneFunction::executeMovementList() for movement-time
// CalcAnim categories (ClippedMapParts, Planet, CollisionMapObj, CollisionEnemy).
bool try_split_movement_calc_anim();

// Non-blocking check: if the in-flight split draw3D task has already finished on
// game-helper, complete it immediately so draw2D + copyXfb reach the GX thread earlier.
void poll_finish_split_draw();

// Joins any in-flight split draw3D task, replays the recorded draw2D stream,
// and flushes deferred particle deletes before an unexpected mid-update GX call
// (such as CameraCover::movement()'s screen capture or an exhausted particle emitter pool).
void finish_split_draw_early();

// Read-only snapshots consulted on the helper thread during split draw3D.
const CameraContext* split_camera_context() noexcept;
const MirrorCamera* split_mirror_camera() noexcept;
bool split_is_draw_mirror(bool& out) noexcept;
bool split_execute_draw_category(NameObjCategoryList* pList, int idx);
bool split_draw_buffer_opa(const DrawBufferHolder* pHolder, s32 drawBufferType);
bool split_draw_buffer_xlu(const DrawBufferHolder* pHolder, s32 drawBufferType);
const J3DTexMtxInfo* split_get_post_tex_mtx_info(u32 slot) noexcept;
bool split_load_light_player(const LightDirector* pDirector);

struct ShadowSnapshot {
    bool isDraw;
    bool isProjected;
    bool isFollowHostScale;
    bool hasMtx18;
    f32 dropLength;
    f32 projLength;
    f32 drawerRadius;
    TVec3f dropPos;
    TVec3f dropDir;
    TVec3f projPos;
    TVec3f projNorm;
    TVec3f hostScale;
    TVec3f drawerSize;
    f32 mtx18[3][4];
};
const ShadowSnapshot* split_find_shadow(const ShadowController* pController) noexcept;

struct TrapezeSnapshot {
    bool validDraw;
    bool hasRider;
    f32 grabCoord;
    f32 ropeLength;
    TVec3f pos;
    TVec3f side;
    TVec3f hangPos;
    TVec3f hangSide;
    TVec3f hangFront;
    TVec3f stickPos;
    TVec3f stickSide;
    TVec3f stickFront;
};
const TrapezeSnapshot* split_find_trapeze(const Trapeze* pTrapeze) noexcept;

struct BrightSnapshot {
    bool visible;
    TVec3f pos;
};
const BrightSnapshot* split_find_bright(const NameObj* pObj) noexcept;

bool split_draw_fur(const FurDrawManager* pManager);
bool split_lens_flare_draw_sync(const LensFlareDirector* pDirector);
bool split_star_pointer_draw_sync_should_run(bool& out) noexcept;
bool split_talk_peek_z_draw_sync(TalkPeekZ* pPeek);
bool split_bloom_state(bool& isOn, bool& forEachModel) noexcept;

struct BloomDrawSnapshot {
    bool visible;
    u8 _14;
    f32 _18;
    f32 _1C;
    u8 _20;
    f32 fadeIntensity;
};
const BloomDrawSnapshot* split_bloom_snapshot(const BloomEffect* pEffect) noexcept;

struct MarioDrawSnapshot {
    bool valid;
    bool is481or482;
    bool isAllHidden;
    bool isHiddenModel;
    bool isA61;
    bool is1C3;
    bool isA58;
    bool isEA4;
    bool is934;
    bool isFaceHidden;
    bool isHandHidden;
    bool isIndirectHandHidden;
    bool isTornadoHidden;
    bool isShadowVisible;
    bool isSilhouetteVisible;
    bool isRecoveryWarpBubble;
    bool isSpinEffectVisible;
    u8 currModel;
    u16 playerMode;
    u32 frameCounter;
    u32 dlSize;
    u8* dlPtr;
    f32 spinRadius;
    f32 spinHeight;
    TVec3f center2A0;
    TVec3f headVec;
    TVec3f frontVec;
    f32 spinRand[130];
    // FootPrint snapshot (MarioActor::_B48)
    bool hasFootPrint;
    JUTTexture* footPrintTex;
    f32 footPrint2C;
    f32 footPrint30;
    f32 footPrint34;
    s32 footPrintNum;
    const FootPrintInfo* footPrints;
};
const MarioDrawSnapshot* split_mario_snapshot(const MarioActor* pActor) noexcept;

bool split_capture_screen_if_allow(CaptureScreenDirector* pDirector, const char* pName);

} // namespace galaxy::game
