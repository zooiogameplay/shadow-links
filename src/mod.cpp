#include "mods/service.hpp"
#include "mods/svc/actor.h"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DAnimation.h"
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphBase/J3DDrawBuffer.h"
#include "JSystem/J3DGraphBase/J3DPacket.h"
#include "JSystem/J3DGraphBase/J3DSys.h"
#include "d/actor/d_a_alink.h"
#include "d/d_bg_s.h"
#include "d/d_bg_s_gnd_chk.h"
#include "d/d_cc_d.h"
#include "d/d_com_inf_game.h"
#include "d/d_kankyo.h"
#include "f_op/f_op_actor_mng.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_ext.h"
#include "m_Do/m_Do_mtx.h"

#include <dolphin/gx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(ActorService, svc_actor);

static constexpr const char* CUSTOM_ARC_NAME = "D_Lnk";

static constexpr int MAX_CLONES = 7;
static constexpr int MAX_TARGETS = 64;
static constexpr int CLONE_HEARTS = 16;
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4;
static constexpr float CLONE_SCALE = 1.0f;
static constexpr float CLONE_RUN_SPEED = 18.0f;
static constexpr float CLONE_ROLL_SPEED = 26.5f;
static constexpr float CLONE_ROLL_DIST = 310.0f;
static constexpr float CLONE_ATTACK_RANGE = 165.0f;
static constexpr float CLONE_STOP_DIST = 128.0f;
static constexpr int CLONE_ATTACK_COOLDOWN = 30;
static constexpr int CLONE_ROLL_DURATION = 16;
static constexpr int CLONE_GUARD_DURATION = 22;

static constexpr u16 JOINT_HEAD   = 4;
static constexpr u16 JOINT_L_HAND = 15;
static constexpr u16 JOINT_R_ARM  = 21;

enum CloneMoveType {
    MOVE_BASIC_SLASH = 0,
    MOVE_SHIELD_BASH,
    MOVE_HELM_SPLITTER,
    MOVE_JUMP_STRIKE,
    MOVE_MORTAL_DRAW,
    MOVE_GREAT_SPIN
};

enum CloneAnimState {
    ANIM_IDLE = 0,
    ANIM_RUN,
    ANIM_ATTACK,
    ANIM_GUARD,
    ANIM_JUMP,
    ANIM_COUNT
};

struct TargetList {
    fopAc_ac_c* items[MAX_TARGETS];
    int count;
};

struct DarkCloneActor : public fopAc_ac_c {
    request_of_phase_process_class res_phase;
    J3DModel* body_model;
    J3DModel* head_model;
    J3DModel* face_model;
    J3DModel* hands_model;
    J3DModel* sword_model;
    J3DModel* shield_model;
    mDoExt_bckAnm bck_anm;
    J3DAnmTransform* cached_bcks[ANIM_COUNT];
    CloneAnimState current_anim;
    bool bck_ready;
    bool models_initialized;
    dCcD_Stts cc_stts;
    dCcD_Sph at_sph;
    dCcD_Sph tg_sph;
    int slot_index;
    int hp;
    int attack_timer;
    int roll_timer;
    int roll_cooldown;
    int guard_timer;
    int hurt_cooldown;
    int anim_tick;
    float walk_cycle;
    float render_jump_y;
    float render_lunge;
    s16 render_pitch_x;
    s16 render_yaw;
    bool is_guarding;
    bool is_moving;
    CloneMoveType current_move;
};

class CloneBatchDrawPacket : public J3DPacket {
public:
    void draw() override;
};

static ProfileName g_clone_profile = 0;
static ActorHandle g_clone_actor_handle = 0;
static ActorId g_clone_ids[MAX_CLONES] = {0};
static daAlink_c* g_last_link_instance = nullptr;
static bool g_summon_btn_was_pressed = false;

static CloneBatchDrawPacket g_batch_packet;
static int g_batch_drawn_tick = -1;

static const dCcD_SrcSph s_at_sph_src = {
    {
        {0x0, {{AT_TYPE_NORMAL_SWORD, 0x2, 0x1F}, {0x0, 0x0}, 0x0}},
        {dCcD_SE_SWORD, 0x0, 0x0, 0x0, 0x0},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {0x0},
    },
    {
        {{0.0f, 0.0f, 0.0f}, 115.0f}
    }
};

static const dCcD_SrcSph s_tg_sph_src = {
    {
        {0x0, {{0x0, 0x0, 0x0}, {0xD8FBFDFF, 0x3}, 0x71}},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {0x0},
    },
    {
        {{0.0f, 0.0f, 0.0f}, 42.0f}
    }
};
static void clear_all_active_clones() {
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clone_ids[i] != 0) {
            fopAc_ac_c* existing = fopAcM_SearchByID(g_clone_ids[i]);
            if (existing) {
                fopAcM_delete(existing);
            }
            g_clone_ids[i] = 0;
        }
    }
}

static bool is_actor_one_of_our_clones(fopAc_ac_c* actor) {
    if (!actor) return false;
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clone_ids[i] != 0 && fopAcM_SearchByID(g_clone_ids[i]) == actor) {
            return true;
        }
    }
    return false;
}

static float smooth_step(float t) {
    t = std::max(0.0f, std::min(1.0f, t));
    return t * t * (3.0f - 2.0f * t);
}

static u8 clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (u8)v;
}

static float resolve_ground_height(const cXyz& pos, float fallback_y) {
    dBgS_GndChk gnd_chk;
    cXyz check_pos(pos.x, pos.y + 180.0f, pos.z);
    gnd_chk.SetPos(&check_pos);
    float ground_y = dComIfG_Bgsp().GroundCross(&gnd_chk);
    if (ground_y > -100000.0f && std::abs(ground_y - pos.y) < 350.0f) {
        return ground_y;
    }
    return fallback_y;
}

static J3DModelData* find_bmd_in_arc(const char* arc_name, const char* name_a, const char* name_b, const char* name_c) {
    const char* candidates[3] = {name_a, name_b, name_c};
    for (int i = 0; i < 3; ++i) {
        if (!candidates[i]) continue;
        void* res = dComIfG_getObjectRes(arc_name, candidates[i]);
        if (res) {
            return (J3DModelData*)res;
        }
    }
    return nullptr;
}

static J3DAnmTransform* find_official_link_bck(const char* name_a, const char* name_b) {
    const char* arcs[3] = {"Al_Anm", "Alink", CUSTOM_ARC_NAME};
    const char* names[2] = {name_a, name_b};
    for (int a = 0; a < 3; ++a) {
        for (int n = 0; n < 2; ++n) {
            if (!names[n]) continue;
            void* res = dComIfG_getObjectRes(arcs[a], names[n]);
            if (res) {
                J3DAnmTransform* anm = (J3DAnmTransform*)res;
                if (anm->getFrameMax() > 0 && anm->getFrameMax() < 10000) {
                    return anm;
                }
            }
        }
    }
    return nullptr;
}

static void init_clone_bck_animations(DarkCloneActor* self) {
    self->bck_ready = false;
    for (int i = 0; i < ANIM_COUNT; ++i) self->cached_bcks[i] = nullptr;

    self->cached_bcks[ANIM_IDLE] = find_official_link_bck("bck/waits.bck", "waits.bck");
    if (!self->cached_bcks[ANIM_IDLE]) {
        self->cached_bcks[ANIM_IDLE] = find_official_link_bck("bck/wait.bck", "wait.bck");
    }

    self->cached_bcks[ANIM_RUN] = find_official_link_bck("bck/dashs.bck", "dashs.bck");
    if (!self->cached_bcks[ANIM_RUN]) {
        self->cached_bcks[ANIM_RUN] = find_official_link_bck("bck/runs.bck", "runs.bck");
    }

    self->cached_bcks[ANIM_ATTACK] = find_official_link_bck("bck/cuts1.bck", "cuts1.bck");
    if (!self->cached_bcks[ANIM_ATTACK]) {
        self->cached_bcks[ANIM_ATTACK] = find_official_link_bck("bck/cuta1.bck", "cuta1.bck");
    }

    self->cached_bcks[ANIM_GUARD] = find_official_link_bck("bck/atnws.bck", "atnws.bck");
    if (!self->cached_bcks[ANIM_GUARD]) {
        self->cached_bcks[ANIM_GUARD] = self->cached_bcks[ANIM_IDLE];
    }

    self->cached_bcks[ANIM_JUMP] = find_official_link_bck("bck/jumpa.bck", "jumpa.bck");
    if (!self->cached_bcks[ANIM_JUMP]) {
        self->cached_bcks[ANIM_JUMP] = self->cached_bcks[ANIM_ATTACK];
    }

    J3DAnmTransform* any_valid = nullptr;
    for (int i = 0; i < ANIM_COUNT; ++i) {
        if (self->cached_bcks[i]) {
            any_valid = self->cached_bcks[i];
            break;
        }
    }
    if (!any_valid) {
        const char* scan_arcs[2] = {"Al_Anm", "Alink"};
        for (int a = 0; a < 2 && !any_valid; ++a) {
            for (u16 idx = 0; idx < 120; ++idx) {
                void* r = dComIfG_getObjectRes(scan_arcs[a], idx);
                if (r) {
                    const u8* hdr = (const u8*)r;
                    if (hdr[0] == 'J' && hdr[1] == '3' && hdr[2] == 'D' && hdr[3] == '1') {
                        J3DAnmTransform* anm = (J3DAnmTransform*)r;
                        if (anm->getFrameMax() > 0 && anm->getFrameMax() < 10000) {
                            any_valid = anm;
                            break;
                        }
                    }
                }
            }
        }
    }
    if (!any_valid) return;

    for (int i = 0; i < ANIM_COUNT; ++i) {
        if (!self->cached_bcks[i]) self->cached_bcks[i] = any_valid;
    }

    if (self->body_model && self->cached_bcks[ANIM_IDLE]) {
        if (self->bck_anm.init(self->cached_bcks[ANIM_IDLE], 1, J3DFrameCtrl::EMode_LOOP, 1.0f, 0, -1, false)) {
            self->current_anim = ANIM_IDLE;
            self->bck_ready = true;
        }
    }
}

static void set_clone_anim_state(DarkCloneActor* self, CloneAnimState next_state, float speed, int loop_mode) {
    if (!self->body_model || !self->bck_ready) return;
    J3DAnmTransform* target_bck = self->cached_bcks[next_state];
    if (!target_bck) return;

    if (self->current_anim != next_state) {
        self->current_anim = next_state;
        self->bck_anm.init(target_bck, 0, loop_mode, speed, 0, -1, true);
    } else {
        self->bck_anm.setPlaySpeed(speed);
    }
}
static int clone_create_heap(fopAc_ac_c* actor_ptr) {
    DarkCloneActor* self = (DarkCloneActor*)actor_ptr;
    self->body_model = nullptr;
    self->head_model = nullptr;
    self->face_model = nullptr;
    self->hands_model = nullptr;
    self->sword_model = nullptr;
    self->shield_model = nullptr;
    self->bck_ready = false;

    J3DModelData* body_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/body.bmd", "body.bmd", "bmdv/body.bmd");
    if (!body_md) {
        for (u16 idx = 0; idx < 12; ++idx) {
            void* r = dComIfG_getObjectRes(CUSTOM_ARC_NAME, idx);
            if (r) {
                J3DModelData* cand = (J3DModelData*)r;
                if (cand->getJointNum() >= 15 && cand->getJointNum() < 200) {
                    body_md = cand;
                    break;
                }
            }
        }
    }

    if (!body_md) return 0;

    self->body_model = mDoExt_J3DModel__create(body_md, 0x80000, 0x11000084);
    if (!self->body_model) return 0;

    J3DModelData* head_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/head.bmd", "head.bmd", "bmdv/head.bmd");
    if (head_md) {
        self->head_model = mDoExt_J3DModel__create(head_md, 0x80000, 0x11000084);
    }

    J3DModelData* face_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/face.bmd", "face.bmd", "bmdv/face.bmd");
    if (face_md) {
        self->face_model = mDoExt_J3DModel__create(face_md, 0x80000, 0x11000084);
    }

    J3DModelData* hands_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/hands.bmd", "hands.bmd", "bmdv/hands.bmd");
    if (hands_md) {
        self->hands_model = mDoExt_J3DModel__create(hands_md, 0x80000, 0x11000084);
    }

    J3DModelData* sw_md = find_bmd_in_arc("Alink", "bmdr/al_swm.bmd", "bmdv/al_swm.bmd", "bmdr/al_sw.bmd");
    if (!sw_md) sw_md = find_bmd_in_arc("Alink", "bmdv/al_sw.bmd", "al_swm.bmd", "al_sw.bmd");
    if (sw_md) self->sword_model = mDoExt_J3DModel__create(sw_md, 0x80000, 0x11000084);

    J3DModelData* shd_md = find_bmd_in_arc("Alink", "bmdr/al_shd.bmd", "bmdv/al_shd.bmd", "bmdr/al_shb.bmd");
    if (!shd_md) shd_md = find_bmd_in_arc("Alink", "bmdv/al_shb.bmd", "al_shd.bmd", "al_shb.bmd");
    if (shd_md) self->shield_model = mDoExt_J3DModel__create(shd_md, 0x80000, 0x11000084);

    init_clone_bck_animations(self);
    return 1;
}

static void gx_draw_tapered_part(
    MtxP parent_mtx,
    float ox, float oy, float oz,
    s16 rx, s16 ry, s16 rz,
    float top_hx, float top_hz,
    float bot_hx, float bot_hz,
    float hy,
    u8 r, u8 g, u8 b
) {
    if (!parent_mtx) return;
    mDoMtx_stack_c::copy(parent_mtx);
    mDoMtx_stack_c::transM(ox, oy, oz);
    if (rx != 0 || ry != 0 || rz != 0) {
        mDoMtx_stack_c::ZXYrotM(rx, ry, rz);
    }
    Mtx mv;
    cMtx_concat(j3dSys.getViewMtx(), mDoMtx_stack_c::get(), mv);
    GXLoadPosMtxImm(mv, GX_PNMTX0);

    GXColor fcol{clamp_u8(r + 8), clamp_u8(g + 8), clamp_u8(b + 12), 255};
    GXColor bcol{clamp_u8(r - 6), clamp_u8(g - 6), clamp_u8(b - 8), 255};
    GXColor scol{clamp_u8(r + 3), clamp_u8(g + 3), clamp_u8(b + 6), 255};

    GXSetChanMatColor(GX_COLOR0A0, fcol);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32(-top_hx,  hy,  top_hz); GXPosition3f32( top_hx,  hy,  top_hz);
    GXPosition3f32( bot_hx, -hy,  bot_hz); GXPosition3f32(-bot_hx, -hy,  bot_hz);
    GXEnd();

    GXSetChanMatColor(GX_COLOR0A0, bcol);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32( top_hx,  hy, -top_hz); GXPosition3f32(-top_hx,  hy, -top_hz);
    GXPosition3f32(-bot_hx, -hy, -bot_hz); GXPosition3f32( bot_hx, -hy, -bot_hz);
    GXEnd();

    GXSetChanMatColor(GX_COLOR0A0, scol);
    GXBegin(GX_QUADS, GX_VTXFMT0, 16);
    GXPosition3f32(-top_hx,  hy, -top_hz); GXPosition3f32(-top_hx,  hy,  top_hz);
    GXPosition3f32(-bot_hx, -hy,  bot_hz); GXPosition3f32(-bot_hx, -hy, -bot_hz);
    GXPosition3f32( top_hx,  hy,  top_hz); GXPosition3f32( top_hx,  hy, -top_hz);
    GXPosition3f32( bot_hx, -hy, -bot_hz); GXPosition3f32( bot_hx, -hy,  bot_hz);
    GXPosition3f32(-top_hx,  hy, -top_hz); GXPosition3f32( top_hx,  hy, -top_hz);
    GXPosition3f32( top_hx,  hy,  top_hz); GXPosition3f32(-top_hx,  hy,  top_hz);
    GXPosition3f32(-bot_hx, -hy,  bot_hz); GXPosition3f32( bot_hx, -hy,  bot_hz);
    GXPosition3f32( bot_hx, -hy, -bot_hz); GXPosition3f32(-bot_hx, -hy, -bot_hz);
    GXEnd();
}

static void draw_clone_weapons_and_fallback(DarkCloneActor* self) {
    if (self->body_model && self->body_model->getModelData()) {
        u16 jnum = self->body_model->getModelData()->getJointNum();
        u16 lh = (JOINT_L_HAND < jnum) ? JOINT_L_HAND : 0;
        u16 ra = (JOINT_R_ARM < jnum) ? JOINT_R_ARM : 0;

        if (!self->sword_model) {
            MtxP l_hand = self->body_model->getAnmMtx(lh);
            if (l_hand) {
                gx_draw_tapered_part(l_hand, 0.0f, 0.0f, -6.0f, 0, 0, 0, 1.7f, 6.5f, 1.7f, 6.5f, 1.7f, 24, 20, 42);
                gx_draw_tapered_part(l_hand, 0.0f, 0.0f,  2.0f, 0, 0, 0, 10.2f, 2.1f, 10.2f, 2.1f, 2.3f, 48, 44, 76);
                gx_draw_tapered_part(l_hand, 0.0f, 0.0f, 33.0f, 0, 0, 0, 2.5f, 29.0f, 2.5f, 29.0f, 1.3f, 135, 45, 210);
                gx_draw_tapered_part(l_hand, 0.0f, 0.0f, 67.0f, 0, 0, 0, 0.2f, 5.5f, 2.5f, 5.5f, 1.1f, 175, 70, 245);
            }
        }

        if (!self->shield_model) {
            MtxP r_arm = self->body_model->getAnmMtx(ra);
            if (r_arm) {
                gx_draw_tapered_part(r_arm, -4.0f, 4.0f, 2.0f, 0, 6200, 0, 13.5f, 1.8f, 15.2f, 1.8f, 12.0f, 22, 28, 48);
                gx_draw_tapered_part(r_arm, -4.0f, -14.0f, 2.0f, 0, 6200, 0, 15.2f, 1.8f, 3.5f, 1.8f, 11.0f, 22, 28, 48);
                gx_draw_tapered_part(r_arm, -4.0f, -3.0f, 4.0f, 0, 6200, 0, 4.6f, 0.6f, 4.6f, 0.6f, 5.6f, 120, 35, 55);
            }
        }
        return;
    }

    cXyz draw_pos{
        self->current.pos.x + self->render_lunge * cM_ssin(self->shape_angle.y),
        self->current.pos.y + self->render_jump_y,
        self->current.pos.z + self->render_lunge * cM_scos(self->shape_angle.y)
    };

    mDoMtx_stack_c::transS(draw_pos.x, draw_pos.y + 45.0f, draw_pos.z);
    mDoMtx_stack_c::ZXYrotM(self->render_pitch_x, self->render_yaw, 0);
    mDoMtx_stack_c::transM(0.0f, -45.0f, 0.0f);
    mDoMtx_stack_c::scaleM(1.18f, 1.18f, 1.18f);
    Mtx root;
    cMtx_copy(mDoMtx_stack_c::get(), root);

    gx_draw_tapered_part(root, -7.2f, 42.0f, 0.0f, 0, 0, 0, 5.2f, 5.5f, 4.2f, 4.5f, 38.0f, 14, 14, 20);
    gx_draw_tapered_part(root,  7.2f, 42.0f, 0.0f, 0, 0, 0, 5.2f, 5.5f, 4.2f, 4.5f, 38.0f, 14, 14, 20);
    gx_draw_tapered_part(root,  0.0f, 98.0f, 0.0f, 0, 0, 0, 14.8f, 9.2f, 11.4f, 7.6f, 24.0f, 18, 16, 32);
    gx_draw_tapered_part(root,  0.0f, 138.0f, 0.0f, 0, 0, 0, 9.8f, 10.2f, 8.2f, 8.8f, 11.0f, 32, 30, 42);
}
void CloneBatchDrawPacket::draw() {
    bool has_any = false;
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clone_ids[i] != 0 && fopAcM_SearchByID(g_clone_ids[i]) != nullptr) {
            has_any = true;
            break;
        }
    }
    if (!has_any) return;

    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_FALSE, GX_SRC_REG, GX_SRC_REG, 0, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(0);
    GXSetNumTevStages(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GXSetCullMode(GX_CULL_NONE);
    GXSetCurrentMtx(GX_PNMTX0);

    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clone_ids[i] != 0) {
            DarkCloneActor* clone = (DarkCloneActor*)fopAcM_SearchByID(g_clone_ids[i]);
            if (clone) {
                draw_clone_weapons_and_fallback(clone);
            }
        }
    }

    j3dSys.reinitGX();
    GXSetNumIndStages(0);
}

static int clone_actor_create(void* ptr) {
    DarkCloneActor* self = (DarkCloneActor*)ptr;
    fopAcM_ct(self, DarkCloneActor);

    std::memset(&self->res_phase, 0, sizeof(self->res_phase));
    self->body_model = nullptr;
    self->head_model = nullptr;
    self->face_model = nullptr;
    self->hands_model = nullptr;
    self->sword_model = nullptr;
    self->shield_model = nullptr;
    for (int i = 0; i < ANIM_COUNT; ++i) self->cached_bcks[i] = nullptr;
    self->current_anim = ANIM_IDLE;
    self->bck_ready = false;
    self->models_initialized = false;

    self->slot_index = (int)(fopAcM_GetParam(self) & 0xFF);
    self->hp = CLONE_MAX_HP;
    self->attack_timer = 0;
    self->roll_timer = 0;
    self->roll_cooldown = 0;
    self->guard_timer = 0;
    self->hurt_cooldown = 0;
    self->anim_tick = 0;
    self->walk_cycle = (float)self->slot_index * 1.15f;
    self->render_jump_y = 0.0f;
    self->render_lunge = 0.0f;
    self->render_pitch_x = 0;
    self->render_yaw = self->shape_angle.y;
    self->is_guarding = false;
    self->is_moving = false;
    self->current_move = MOVE_BASIC_SLASH;

    self->current.pos.y = resolve_ground_height(self->current.pos, self->current.pos.y);

    self->cc_stts.Init(100, 0xFF, self);
    self->at_sph.Set(s_at_sph_src);
    self->at_sph.SetStts(&self->cc_stts);
    self->tg_sph.Set(s_tg_sph_src);
    self->tg_sph.SetStts(&self->cc_stts);

    fopAcM_OffStatus(self, fopAcStts_CULL_e | fopAcStts_UNK_0x4000_e);
    fopAcM_setCullSizeBox(self, -500.0f, -200.0f, -500.0f, 500.0f, 500.0f, 500.0f);
    fopAcM_setCullSizeFar(self, 10000.0f);

    return cPhs_COMPLEATE_e;
}

static int clone_actor_is_delete(void*) {
    return 1;
}

static int clone_actor_delete(void* ptr) {
    DarkCloneActor* self = (DarkCloneActor*)ptr;
    dComIfG_resDelete(&self->res_phase, CUSTOM_ARC_NAME);
    return 1;
}

static int get_link_exact_sword_damage() {
    u16 sword = dComIfGs_getSelectEquipSword();
    if (sword == dItemNo_LIGHT_SWORD_e) return 4;
    if (sword == dItemNo_MASTER_SWORD_e) return 2;
    return 1;
}

static bool is_summon_button_pressed() {
    u32 trig = mDoCPd_c::getTrig(0);
    u32 hold = mDoCPd_c::getHold(0);
    return ((trig | hold) & PAD_BUTTON_LEFT) != 0;
}

static int get_unlocked_hidden_skills_count() {
    int count = 0;
    static const u16 skill_bits[7] = {0x2904, 0x2908, 0x2910, 0x2920, 0x2940, 0x2980, 0x2A01};
    for (int i = 0; i < 7; ++i) {
        if (dComIfGs_isEventBit(skill_bits[i])) count++;
    }
    return count;
}

static CloneMoveType choose_clone_technique(int unlocked_skills) {
    if (unlocked_skills <= 0) {
        int r = std::rand() % 10;
        if (r < 6) return MOVE_BASIC_SLASH;
        if (r < 8) return MOVE_JUMP_STRIKE;
        return MOVE_SHIELD_BASH;
    }
    int roll = std::rand() % 100;
    if (roll < 30) return MOVE_BASIC_SLASH;
    if (roll < 48) return MOVE_JUMP_STRIKE;
    if (roll < 64 && unlocked_skills >= 2) return MOVE_SHIELD_BASH;
    if (roll < 80 && unlocked_skills >= 3) return MOVE_HELM_SPLITTER;
    if (roll < 92 && unlocked_skills >= 4) return MOVE_MORTAL_DRAW;
    if (unlocked_skills >= 7) return MOVE_GREAT_SPIN;
    return MOVE_JUMP_STRIKE;
}

static void* collect_targets_cb(void* actor_ptr, void* data) {
    fopAc_ac_c* actor = (fopAc_ac_c*)actor_ptr;
    if (!actor) return nullptr;

    daAlink_c* local_link = daAlink_getAlinkActorClass();
    if (!local_link || actor == local_link) return nullptr;
    if (is_actor_one_of_our_clones(actor)) return nullptr;

    float dy = std::abs(actor->current.pos.y - local_link->current.pos.y);
    if (dy > 450.0f) return nullptr;

    TargetList* list = (TargetList*)data;
    if (list->count >= MAX_TARGETS) return nullptr;

    if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
        fopEn_enemy_c* enemy = (fopEn_enemy_c*)actor;
        if (enemy->health > 0 && !enemy->checkDeadFlg()) {
            list->items[list->count++] = actor;
        }
    }
    return nullptr;
}

static void process_clone_incoming_hits(DarkCloneActor* self, daAlink_c* local_link) {
    if (!self->tg_sph.ChkTgHit()) return;

    fopAc_ac_c* attacker = self->tg_sph.GetTgHitAc();
    self->tg_sph.ClrTgHit();

    if (!attacker || attacker == local_link || is_actor_one_of_our_clones(attacker)) {
        return;
    }

    if (self->hurt_cooldown > 0) return;

    if (self->is_guarding) {
        self->hurt_cooldown = 12;
        if (local_link) local_link->seStartSystem(Z2SE_HIT_SHIELD_ATTACK);
        return;
    }

    int incoming_dmg = 4;
    cCcD_Obj* hit_obj = self->tg_sph.GetTgHitObj();
    if (hit_obj && hit_obj->GetAtAtp() > 0) {
        incoming_dmg = hit_obj->GetAtAtp();
    }

    self->hp = std::max(0, self->hp - incoming_dmg);
    self->hurt_cooldown = 38;
    self->attack_timer = 0;

    cXyz hit_pos(self->current.pos.x, self->current.pos.y + 85.0f, self->current.pos.z);
    dComIfGp_setHitMark(1, self, &hit_pos, &self->shape_angle, nullptr, 0);
    if (local_link) local_link->seStartSystem(Z2SE_HIT_SWORD);
}
static int clone_actor_execute(void* ptr) {
    DarkCloneActor* self = (DarkCloneActor*)ptr;
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || link != g_last_link_instance || fopAcM_GetRoomNo(link) != fopAcM_GetRoomNo(self) || self->hp <= 0) {
        if (self->slot_index >= 0 && self->slot_index < MAX_CLONES) {
            g_clone_ids[self->slot_index] = 0;
        }
        fopAcM_delete(self);
        return 1;
    }

    if (!self->models_initialized) {
        int res_state = dComIfG_resLoad(&self->res_phase, CUSTOM_ARC_NAME);
        if (res_state == cPhs_COMPLEATE_e) {
            self->models_initialized = true;
            if (fopAcM_entrySolidHeap(self, clone_create_heap, 0x400000) && self->body_model) {
                fopAcM_SetMtx(self, self->body_model->getBaseTRMtx());
            }
        } else if (res_state == cPhs_ERROR_e || res_state == cPhs_UNK3_e) {
            self->models_initialized = true;
        }
    }

    self->anim_tick++;
    if (self->attack_timer > 0) self->attack_timer--;
    if (self->roll_timer > 0) self->roll_timer--;
    if (self->roll_cooldown > 0) self->roll_cooldown--;
    if (self->hurt_cooldown > 0) self->hurt_cooldown--;
    if (self->guard_timer > 0) {
        self->guard_timer--;
        if (self->guard_timer == 0) self->is_guarding = false;
    }

    process_clone_incoming_hits(self, link);
    self->is_moving = false;

    TargetList targets{};
    targets.count = 0;
    fopAcM_Search(collect_targets_cb, &targets);

    fopAc_ac_c* locked_actor = dComIfGp_getAttention()->LockonTarget(0);
    if (locked_actor && locked_actor != link && !is_actor_one_of_our_clones(locked_actor) && fopAcM_GetGroup(locked_actor) == fopAc_ENEMY_e) {
        fopEn_enemy_c* locked_enemy = (fopEn_enemy_c*)locked_actor;
        if (!locked_enemy->checkDeadFlg() && targets.count < MAX_TARGETS) {
            bool already = false;
            for (int i = 0; i < targets.count; ++i) {
                if (targets.items[i] == locked_actor) { already = true; break; }
            }
            if (!already) targets.items[targets.count++] = locked_actor;
        }
    }

    if (targets.count > 1) {
        std::sort(targets.items, targets.items + targets.count, [link](fopAc_ac_c* a, fopAc_ac_c* b) {
            return fopAcM_searchActorDistanceXZ(link, a) < fopAcM_searchActorDistanceXZ(link, b);
        });
    }

    int unlocked_skills = get_unlocked_hidden_skills_count();
    int exact_player_damage = get_link_exact_sword_damage();
    bool is_slashing = (self->attack_timer > CLONE_ATTACK_COOLDOWN - 22);

    if (targets.count > 0) {
        fopAc_ac_c* target = targets.items[self->slot_index % targets.count];
        float dx = target->current.pos.x - self->current.pos.x;
        float dz = target->current.pos.z - self->current.pos.z;
        float dist = std::sqrt(dx * dx + dz * dz);

        s16 desired_yaw = cM_atan2s(dx, dz);
        cLib_addCalcAngleS(&self->shape_angle.y, desired_yaw, 3, 0x1800, 0x200);
        self->current.angle.y = self->shape_angle.y;

        if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
            fopEn_enemy_c* enemy = (fopEn_enemy_c*)target;
            if (dist < fopAcM_searchActorDistanceXZ(link, target)) {
                enemy->attention_info.position = self->current.pos;
                enemy->shape_angle.y = cM_atan2s(-dx, -dz);
                enemy->current.angle.y = enemy->shape_angle.y;
            }
        }

        if (dist > CLONE_ATTACK_RANGE) {
            self->is_guarding = false;
            self->is_moving = true;
            if (dist > CLONE_ROLL_DIST && self->roll_timer == 0 && self->roll_cooldown == 0) {
                self->roll_timer = CLONE_ROLL_DURATION;
                self->roll_cooldown = 28;
                link->seStartSystem(Z2SE_AL_V_SOTOMO_ROLL);
            }
            float current_speed = (self->roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
            self->current.pos.x += (dx / dist) * current_speed;
            self->current.pos.z += (dz / dist) * current_speed;
        } else {
            if (dist > CLONE_STOP_DIST) {
                self->is_moving = true;
                self->current.pos.x += (dx / dist) * (CLONE_RUN_SPEED * 0.45f);
                self->current.pos.z += (dz / dist) * (CLONE_RUN_SPEED * 0.45f);
            }
            if (self->attack_timer > 0 && !self->is_guarding && (std::rand() % 100) < 20) {
                self->is_guarding = true;
                self->guard_timer = CLONE_GUARD_DURATION;
            }
            if (self->attack_timer == CLONE_ATTACK_COOLDOWN - 12 && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
                fopEn_enemy_c* enemy = (fopEn_enemy_c*)target;
                if (!enemy->checkDeadFlg()) {
                    cXyz hit_pos(target->current.pos.x, target->current.pos.y + 65.0f, target->current.pos.z);
                    if (self->current_move == MOVE_SHIELD_BASH) {
                        enemy->onDownFlg();
                        enemy->speedF = -24.0f;
                        enemy->speed.y = 14.0f;
                        dComIfGp_setHitMark(2, target, &hit_pos, &self->shape_angle, nullptr, 0);
                        link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
                    } else {
                        int dmg = exact_player_damage;
                        if (self->current_move == MOVE_HELM_SPLITTER || self->current_move == MOVE_JUMP_STRIKE) dmg *= 2;
                        if (enemy->health > 0) enemy->health = std::max(0, enemy->health - dmg);
                        enemy->speedF = -18.0f;
                        enemy->speed.y = 12.0f;
                        dComIfGp_setHitMark(1, target, &hit_pos, &self->shape_angle, nullptr, 0);
                        link->seStartSystem(Z2SE_HIT_SWORD);
                        if (enemy->health == 0) enemy->onDownFlg();
                    }
                }
            }
            if (self->attack_timer == 0 && !self->is_guarding) {
                self->current_move = choose_clone_technique(unlocked_skills);
                link->seStartSystem(Z2SE_AL_SWORD_SWING_S);
                self->attack_timer = CLONE_ATTACK_COOLDOWN;
            }
        }
    } else {
        self->is_guarding = false;
        float follow_dist = 110.0f + 40.0f * (float)self->slot_index;
        float dx = link->current.pos.x - self->current.pos.x;
        float dz = link->current.pos.z - self->current.pos.z;
        float dist = std::sqrt(dx * dx + dz * dz);

        s16 desired_yaw = cM_atan2s(dx, dz);
        cLib_addCalcAngleS(&self->shape_angle.y, desired_yaw, 3, 0x1600, 0x200);
        self->current.angle.y = self->shape_angle.y;

        if (dist > follow_dist) {
            self->is_moving = true;
            if (dist > CLONE_ROLL_DIST && self->roll_timer == 0 && self->roll_cooldown == 0) {
                self->roll_timer = CLONE_ROLL_DURATION;
                self->roll_cooldown = 28;
            }
            float current_speed = (self->roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
            self->current.pos.x += (dx / dist) * current_speed;
            self->current.pos.z += (dz / dist) * current_speed;
        }
    }

    float target_ground_y = resolve_ground_height(self->current.pos, link->current.pos.y);
    self->current.pos.y += (target_ground_y - self->current.pos.y) * 0.45f;
    if (self->is_moving) self->walk_cycle += 0.34f;

    s16 render_yaw = self->shape_angle.y;
    s16 pitch_x = 0;
    float jump_y = 0.0f;
    float lunge = 0.0f;

    if (self->roll_timer > 0) {
        float prog = 1.0f - ((float)self->roll_timer / (float)CLONE_ROLL_DURATION);
        pitch_x = (s16)(prog * 65535.0f);
    } else if (is_slashing) {
        float slash_t = (float)(CLONE_ATTACK_COOLDOWN - self->attack_timer) / 22.0f;
        if (self->current_move == MOVE_HELM_SPLITTER) {
            jump_y = 115.0f * std::sin(slash_t * 3.14159f);
            lunge = 68.0f * smooth_step(slash_t);
            if (slash_t < 0.72f) pitch_x = (s16)(smooth_step(slash_t / 0.72f) * 65535.0f);
        } else if (self->current_move == MOVE_JUMP_STRIKE) {
            jump_y = 88.0f * std::sin(slash_t * 3.14159f);
            lunge = 75.0f * smooth_step(slash_t);
            pitch_x = (s16)(-2800.0f + slash_t * 5400.0f);
        } else if (self->current_move == MOVE_GREAT_SPIN) {
            render_yaw += (s16)(smooth_step(slash_t) * 65535.0f);
        } else {
            lunge = 42.0f * std::sin(slash_t * 3.14159f);
            render_yaw += (s16)(std::sin(slash_t * 3.14159f) * 7500.0f);
        }
    }

    self->render_yaw = render_yaw;
    self->render_pitch_x = pitch_x;
    self->render_jump_y = jump_y;
    self->render_lunge = lunge;

    if (self->body_model) {
        if (self->bck_ready) {
            if (is_slashing) {
                if (self->current_move == MOVE_HELM_SPLITTER || self->current_move == MOVE_JUMP_STRIKE) {
                    set_clone_anim_state(self, ANIM_JUMP, 1.35f, J3DFrameCtrl::EMode_NONE);
                } else {
                    set_clone_anim_state(self, ANIM_ATTACK, 1.45f, J3DFrameCtrl::EMode_NONE);
                }
            } else if (self->is_guarding) {
                set_clone_anim_state(self, ANIM_GUARD, 1.0f, J3DFrameCtrl::EMode_LOOP);
            } else if (self->is_moving) {
                set_clone_anim_state(self, ANIM_RUN, 1.25f, J3DFrameCtrl::EMode_LOOP);
            } else {
                set_clone_anim_state(self, ANIM_IDLE, 1.0f, J3DFrameCtrl::EMode_LOOP);
            }
            self->bck_anm.play();
        }

        cXyz draw_pos{
            self->current.pos.x + lunge * cM_ssin(self->shape_angle.y),
            self->current.pos.y + jump_y,
            self->current.pos.z + lunge * cM_scos(self->shape_angle.y)
        };

        mDoMtx_stack_c::transS(draw_pos.x, draw_pos.y + 45.0f, draw_pos.z);
        mDoMtx_stack_c::ZXYrotM(pitch_x, render_yaw, 0);
mDoMtx_stack_c::transM(0.0f, -45.0f, 0.0f);
mDoMtx_stack_c::scaleM(CLONE_SCALE, CLONE_SCALE, CLONE_SCALE);
self->body_model->setBaseTRMtx(mDoMtx_stack_c::get());
if (self->bck_ready) self->bck_anm.entry(self->body_model->getModelData());
self->body_model->calc();
if (self->bck_ready) self->bck_anm.remove(self->body_model->getModelData());
}
cXyz body_center{self->current.pos.x, self->current.pos.y + 70.0f, self->current.pos.z};
self->tg_sph.SetC(body_center);
dComIfG_Ccsp()->Set(&self->tg_sph);
if (is_slashing) {
cXyz sword_hit_pos{
self->current.pos.x + cM_ssin(self->shape_angle.y) * 95.0f,
self->current.pos.y + 75.0f,
self->current.pos.z + cM_scos(self->shape_angle.y) * 95.0f
};
self->at_sph.SetAtAtp(exact_player_damage);
self->at_sph.SetAtType(self->current_move == MOVE_SHIELD_BASH ? AT_TYPE_SHIELD_ATTACK : AT_TYPE_NORMAL_SWORD);
self->at_sph.SetC(sword_hit_pos);
self->at_sph.OnAtSetBit();
dComIfG_Ccsp()->Set(&self->at_sph);
} else {
self->at_sph.OffAtSetBit();
}
self->home.pos = self->current.pos;
self->eyePos = self->current.pos;
self->attention_info.position = self->current.pos;
return 1;
}
static int clone_actor_draw(void* ptr) {
DarkCloneActor* self = (DarkCloneActor*)ptr;
if (self->body_model && self->body_model->getModelData()) {
g_env_light.settingTevStruct(0, &self->current.pos, &self->tevStr);
g_env_light.setLightTevColorType_MAJI(self->body_model, &self->tevStr);
mDoExt_modelEntryDL(self->body_model);
u16 body_jnum = self->body_model->getModelData()->getJointNum();
u16 head_idx = (JOINT_HEAD < body_jnum) ? JOINT_HEAD : 0;
u16 lh_idx = (JOINT_L_HAND < body_jnum) ? JOINT_L_HAND : 0;
u16 ra_idx = (JOINT_R_ARM < body_jnum) ? JOINT_R_ARM : 0;
MtxP head_mtx = self->body_model->getAnmMtx(head_idx);
if (self->head_model && head_mtx) {
self->head_model->setBaseTRMtx(head_mtx);
self->head_model->calc();
g_env_light.setLightTevColorType_MAJI(self->head_model, &self->tevStr);
mDoExt_modelEntryDL(self->head_model);
}
if (self->face_model && head_mtx) {
self->face_model->setBaseTRMtx(head_mtx);
self->face_model->calc();
g_env_light.setLightTevColorType_MAJI(self->face_model, &self->tevStr);
mDoExt_modelEntryDL(self->face_model);
}
if (self->hands_model && self->hands_model->getModelData()) {
u16 hj = self->hands_model->getModelData()->getJointNum();
u16 cj = (hj < body_jnum) ? hj : body_jnum;
self->hands_model->setBaseTRMtx(self->body_model->getBaseTRMtx());
for (u16 j = 0; j < cj; ++j) {
if (self->body_model->getAnmMtx(j) && self->hands_model->getAnmMtx(j)) {
cMtx_copy(self->body_model->getAnmMtx(j), self->hands_model->getAnmMtx(j));
}
}
g_env_light.setLightTevColorType_MAJI(self->hands_model, &self->tevStr);
mDoExt_modelEntryDL(self->hands_model);
}
dKy_tevstr_c w_tev = self->tevStr;
w_tev.AmbCol.r = 14; w_tev.AmbCol.g = 14; w_tev.AmbCol.b = 22;
w_tev.TevColor.r = -80; w_tev.TevColor.g = -80; w_tev.TevColor.b = -65;
if (self->sword_model && self->body_model->getAnmMtx(lh_idx)) {
self->sword_model->setBaseTRMtx(self->body_model->getAnmMtx(lh_idx));
self->sword_model->calc();
g_env_light.setLightTevColorType_MAJI(self->sword_model, &w_tev);
mDoExt_modelEntryDL(self->sword_model);
}
if (self->shield_model && self->body_model->getAnmMtx(ra_idx)) {
self->shield_model->setBaseTRMtx(self->body_model->getAnmMtx(ra_idx));
self->shield_model->calc();
g_env_light.setLightTevColorType_MAJI(self->shield_model, &w_tev);
mDoExt_modelEntryDL(self->shield_model);
}
}
if ((!self->body_model || !self->sword_model || !self->shield_model) && g_batch_drawn_tick != self->anim_tick) {
g_batch_drawn_tick = self->anim_tick;
j3dSys.getDrawBuffer(1)->entryImm(&g_batch_packet, 0x7F);
}
return 1;
}
static void spawn_real_clone_actor(daAlink_c* link) {
if (!svc_actor || g_clone_profile == 0) return;
int slot = -1;
for (int i = 0; i < MAX_CLONES; ++i) {
if (g_clone_ids[i] == 0 || fopAcM_SearchByID(g_clone_ids[i]) == nullptr) {
g_clone_ids[i] = 0;
slot = i;
break;
}
}
if (slot == -1) return;
float side_sign = (slot % 2 == 0) ? 1.0f : -1.0f;
float side_dist = 110.0f + 55.0f * (float)(slot / 2);
float back_dist = -45.0f * (float)(slot / 2);
s16 side_angle = link->shape_angle.y + 0x4000;
cXyz spawn_pos{
link->current.pos.x + (side_sign * side_dist * cM_ssin(side_angle)) + (back_dist * cM_ssin(link->shape_angle.y)),
link->current.pos.y,
link->current.pos.z + (side_sign * side_dist * cM_scos(side_angle)) + (back_dist * cM_scos(link->shape_angle.y))
};
spawn_pos.y = resolve_ground_height(spawn_pos, link->current.pos.y);
ActorSpawnParams params{};
params.parameters = (uint32_t)slot;
params.argument = 0;
params.room_num = fopAcM_GetRoomNo(link);
params.position.x = spawn_pos.x;
params.position.y = spawn_pos.y;
params.position.z = spawn_pos.z;
params.angle.x = 0;
params.angle.y = link->shape_angle.y;
params.angle.z = 0;
params.scale.x = CLONE_SCALE;
params.scale.y = CLONE_SCALE;
params.scale.z = CLONE_SCALE;
ActorId new_id = 0;
if (svc_actor->create_actor(mod_ctx, g_clone_profile, &params, &new_id) == MOD_OK && new_id != 0) {
g_clone_ids[slot] = new_id;
link->seStartSystem(Z2SE_SY_CURSOR_OK);
}
}
extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
if (svc_actor) {
ActorProfileDesc desc{};
std::memcpy((char*)desc.name, "DkClone", 8);
desc.priority_group = 7;
desc.process_size = sizeof(DarkCloneActor);
desc.draw_priority = fpcDwPi_ALINK_e;
desc.status = fopAcStts_UNK_0x40000_e;
desc.group = fopAc_ACTOR_e;
desc.cull_type = 0;
desc.create_function = clone_actor_create;
desc.delete_function = clone_actor_delete;
desc.execute_function = clone_actor_execute;
desc.is_delete_function = clone_actor_is_delete;
desc.draw_function = clone_actor_draw;
if (svc_actor->register_actor(mod_ctx, &desc, &g_clone_profile, &g_clone_actor_handle) != MOD_OK) {
return MOD_ERROR;
}
}
return MOD_OK;
}
MOD_EXPORT ModResult mod_update(ModError*) {
daAlink_c* link = daAlink_getAlinkActorClass();
if (!link) {
if (g_last_link_instance != nullptr) {
clear_all_active_clones();
g_last_link_instance = nullptr;
}
return MOD_OK;
}
if (link != g_last_link_instance) {
clear_all_active_clones();
g_last_link_instance = link;
}
bool pressed_now = is_summon_button_pressed();
if (pressed_now && !g_summon_btn_was_pressed) {
spawn_real_clone_actor(link);
}
g_summon_btn_was_pressed = pressed_now;
return MOD_OK;
}
MOD_EXPORT ModResult mod_shutdown(ModError*) {
clear_all_active_clones();
if (svc_actor && g_clone_actor_handle != 0) {
svc_actor->unregister_actor(mod_ctx, g_clone_actor_handle);
g_clone_actor_handle = 0;
}
return MOD_OK;
}
}
