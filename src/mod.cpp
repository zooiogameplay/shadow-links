#include "mods/service.hpp"
#include "mods/svc/actor.h"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DAnimation.h"
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphBase/J3DMaterial.h"
#include "JSystem/J3DGraphBase/J3DShape.h"
#include "JSystem/J3DGraphBase/J3DSys.h"
#include "JSystem/JUtility/JUTNameTab.h"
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
static constexpr float CLONE_WALK_SPEED = 6.5f;
static constexpr float CLONE_RUN_SPEED = 18.0f;
static constexpr float CLONE_ROLL_SPEED = 26.0f;
static constexpr float CLONE_ROLL_DIST = 360.0f;
static constexpr float CLONE_ATTACK_RANGE = 185.0f;
static constexpr float CLONE_STOP_DIST = 128.0f;
static constexpr int CLONE_ATTACK_COOLDOWN = 52;
static constexpr int CLONE_ROLL_DURATION = 28;
static constexpr int CLONE_GUARD_DURATION = 30;

static Mtx g_sheathed_sw_rel_mtx;
static Mtx g_sheathed_sh_rel_mtx;
static bool g_has_captured_sheathe_pose = false;

enum CloneMoveType {
    MOVE_BASIC_SLASH = 0,
    MOVE_ENDING_BLOW,
    MOVE_SHIELD_BASH,
    MOVE_BACK_SLICE,
    MOVE_HELM_SPLITTER,
    MOVE_MORTAL_DRAW,
    MOVE_JUMP_STRIKE,
    MOVE_GREAT_SPIN
};

enum CloneAnimState {
    ANIM_IDLE_UNARMED = 0,
    ANIM_IDLE_ARMED,
    ANIM_WALK_UNARMED,
    ANIM_WALK_ARMED,
    ANIM_RUN_UNARMED,
    ANIM_RUN_ARMED,
    ANIM_ROLL,
    ANIM_GUARD,
    ANIM_GUARD_HIT,
    ANIM_SLASH_1,
    ANIM_SLASH_2,
    ANIM_ENDING_BLOW,
    ANIM_SHIELD_BASH,
    ANIM_BACK_SLICE,
    ANIM_HELM_SPLITTER,
    ANIM_MORTAL_DRAW,
    ANIM_JUMP_STRIKE,
    ANIM_SPIN_ATTACK,
    ANIM_HURT_ARMED,
    ANIM_HURT_UNARMED,
    ANIM_KNOCKDOWN_FRONT,
    ANIM_KNOCKDOWN_BACK,
    ANIM_GETUP_FRONT,
    ANIM_GETUP_BACK,
    ANIM_DRAW_WEAPON,
    ANIM_SHEATHE_WEAPON,
    ANIM_COUNT
};

struct TargetList {
    fopAc_ac_c* items[MAX_TARGETS];
    int count;
};

struct DarkCloneActor : public fopAc_ac_c {
    J3DModel* skel_model;
    J3DModel* body_model;
    J3DModel* head_model;
    J3DModel* face_model;
    J3DModel* hands_model;
    J3DModel* sword_model;
    J3DModel* shield_model;
    J3DModel* sheath_model;
    mDoExt_bckAnm bck_anm;
    J3DAnmTransform* cached_bcks[ANIM_COUNT];
    CloneAnimState current_anim;
    u16 jnt_back;
    u16 jnt_head;
    u16 jnt_pod;
    u16 jnt_weapon_l;
    u16 jnt_shield_arm;
    u16 jnt_shield_back;
    bool has_dedicated_pod;
    bool has_dedicated_weapon_l;
    bool has_dedicated_shield_arm;
    bool has_dedicated_shield_back;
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
    int guard_hit_timer;
    int hurt_timer;
    int knockdown_timer;
    int getup_timer;
    int hurt_cooldown;
    int anim_tick;
    int sheathe_countdown;
    int equip_transition_timer;
    int slash_variant;
    float knockback_speed;
    s16 knockback_yaw;
    float cached_ground_y;
    bool weapons_drawn;
    bool is_guarding;
    bool is_moving;
    bool is_walking;
    bool hit_from_back;
    bool playing_attack_anim;
    bool playing_equip_anim;
    CloneMoveType current_move;
};

static ProfileName g_clone_profile = 0;
static ActorHandle g_clone_actor_handle = 0;
static ActorId g_clone_ids[MAX_CLONES] = {0};
static daAlink_c* g_last_link_instance = nullptr;
static bool g_summon_btn_was_pressed = false;
static request_of_phase_process_class g_global_res_phase{};
static bool g_global_arc_loaded = false;

static const dCcD_SrcSph s_at_sph_src = {
    {
        {0x0, {{AT_TYPE_NORMAL_SWORD | AT_TYPE_UNK, 0x2, 0x1F}, {0x0, 0x0}, 0x0}},
        {dCcD_SE_SWORD, 0x0, 0x0, 0x0, 0x0},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {0x0},
    },
    {
        {{0.0f, 0.0f, 0.0f}, 125.0f}
    }
};

static const dCcD_SrcSph s_tg_sph_src = {
    {
        {0x0, {{0x0, 0x0, 0x0}, {0xFFFFFFFF, 0x3}, 0x0}},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {0x0},
    },
    {
        {{0.0f, 0.0f, 0.0f}, 48.0f}
    }
};

static int find_joint_index_by_name(J3DModelData* md, const char* target_name) {
    if (!md || !target_name) return -1;
    JUTNameTab* jnt_names = md->getJointName();
    if (!jnt_names) return -1;
    u16 jnum = md->getJointNum();
    for (u16 i = 0; i < jnum; ++i) {
        const char* name = jnt_names->getName(i);
        if (name && std::strcmp(name, target_name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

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

static int random_sheathe_frames() {
    return 180 + (std::rand() % 151);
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

static void resolve_clone_skeleton_joints(DarkCloneActor* self) {
    J3DModel* master = self->skel_model ? self->skel_model : self->body_model;
    self->jnt_back = 3;
    self->jnt_head = 4;
    self->jnt_pod = 3;
    self->jnt_weapon_l = 15;
    self->jnt_shield_arm = 20;
    self->jnt_shield_back = 3;
    self->has_dedicated_pod = false;
    self->has_dedicated_weapon_l = false;
    self->has_dedicated_shield_arm = false;
    self->has_dedicated_shield_back = false;

    if (!master || !master->getModelData()) return;
    J3DModelData* md = master->getModelData();
    u16 jnum = md->getJointNum();

    int idx_back = find_joint_index_by_name(md, "backbone2");
    if (idx_back < 0) idx_back = find_joint_index_by_name(md, "backbone1");
    if (idx_back >= 0 && idx_back < jnum) self->jnt_back = (u16)idx_back;

    int idx_head = find_joint_index_by_name(md, "head");
    if (idx_head >= 0 && idx_head < jnum) self->jnt_head = (u16)idx_head;

    int idx_pod = find_joint_index_by_name(md, "saya");
    if (idx_pod < 0) idx_pod = find_joint_index_by_name(md, "Saya");
    if (idx_pod < 0) idx_pod = find_joint_index_by_name(md, "pod");
    if (idx_pod < 0) idx_pod = find_joint_index_by_name(md, "Pod");
    if (idx_pod >= 0 && idx_pod < jnum) {
        self->jnt_pod = (u16)idx_pod;
        self->has_dedicated_pod = true;
    } else {
        self->jnt_pod = self->jnt_back;
    }

    int idx_wl = find_joint_index_by_name(md, "weaponL");
    if (idx_wl >= 0 && idx_wl < jnum) {
        self->jnt_weapon_l = (u16)idx_wl;
        self->has_dedicated_weapon_l = true;
    } else {
        int idx_hl = find_joint_index_by_name(md, "handL");
        if (idx_hl >= 0 && idx_hl < jnum) self->jnt_weapon_l = (u16)idx_hl;
    }

    int idx_shd_arm = find_joint_index_by_name(md, "shield");
    if (idx_shd_arm < 0) idx_shd_arm = find_joint_index_by_name(md, "weaponR");
    if (idx_shd_arm >= 0 && idx_shd_arm < jnum) {
        self->jnt_shield_arm = (u16)idx_shd_arm;
        self->has_dedicated_shield_arm = true;
    } else {
        int idx_ar2 = find_joint_index_by_name(md, "armR2");
        if (idx_ar2 < 0) idx_ar2 = find_joint_index_by_name(md, "handR");
        if (idx_ar2 >= 0 && idx_ar2 < jnum) self->jnt_shield_arm = (u16)idx_ar2;
    }

    int idx_shd_back = find_joint_index_by_name(md, "back");
    if (idx_shd_back < 0) idx_shd_back = find_joint_index_by_name(md, "shieldBack");
    if (idx_shd_back >= 0 && idx_shd_back < jnum) {
        self->jnt_shield_back = (u16)idx_shd_back;
        self->has_dedicated_shield_back = true;
    } else {
        self->jnt_shield_back = self->jnt_back;
    }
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

static J3DAnmTransform* get_rarc_bck_direct(const char* name_a, const char* name_b = nullptr, const char* name_c = nullptr) {
    char buf_low[64];
    char buf_up[64];
    const char* raw_names[3] = {name_a, name_b, name_c};
    for (int n = 0; n < 3; ++n) {
        if (!raw_names[n]) continue;
        std::snprintf(buf_low, sizeof(buf_low), "bck/%s", raw_names[n]);
        std::snprintf(buf_up, sizeof(buf_up), "BCK/%s", raw_names[n]);
        const char* candidates[3] = {raw_names[n], buf_low, buf_up};
        for (int c = 0; c < 3; ++c) {
            void* res = dComIfG_getObjectRes(CUSTOM_ARC_NAME, candidates[c]);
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
self->cached_bcks[ANIM_IDLE_ARMED]      = get_rarc_bck_direct("waits.bck", "waitst.bck");
self->cached_bcks[ANIM_IDLE_UNARMED]    = get_rarc_bck_direct("waitb.bck", "waitf.bck", "waitd.bck");
self->cached_bcks[ANIM_WALK_UNARMED]    = get_rarc_bck_direct("walks.bck", "dashb.bck");
self->cached_bcks[ANIM_WALK_ARMED]      = get_rarc_bck_direct("walks.bck", "dashs.bck");
self->cached_bcks[ANIM_RUN_ARMED]       = get_rarc_bck_direct("dashs.bck", "dashb.bck", "walks.bck");
self->cached_bcks[ANIM_RUN_UNARMED]     = get_rarc_bck_direct("dashb.bck", "dashs.bck", "walks.bck");
self->cached_bcks[ANIM_ROLL]            = get_rarc_bck_direct("rollf.bck", "rollfgood.bck");
self->cached_bcks[ANIM_GUARD]           = get_rarc_bck_direct("at.bck", "atb.bck");
self->cached_bcks[ANIM_GUARD_HIT]       = get_rarc_bck_direct("atdefs.bck", "atdefl.bck", "atdefr.bck");
self->cached_bcks[ANIM_SLASH_1]         = get_rarc_bck_direct("cuta.bck", "cutfl.bck");
self->cached_bcks[ANIM_SLASH_2]         = get_rarc_bck_direct("cutfr.bck", "cutdl.bck");
self->cached_bcks[ANIM_ENDING_BLOW]     = get_rarc_bck_direct("cutjst.bck", "cutjed.bck");
self->cached_bcks[ANIM_SHIELD_BASH]     = get_rarc_bck_direct("atgpush.bck", "atgpushre.bck");
self->cached_bcks[ANIM_BACK_SLICE]      = get_rarc_bck_direct("cutr.bck", "cutl.bck");
self->cached_bcks[ANIM_HELM_SPLITTER]   = get_rarc_bck_direct("cuthtp.bck", "cuthtb.bck");
self->cached_bcks[ANIM_MORTAL_DRAW]     = get_rarc_bck_direct("cuttp.bck", "cuttpwfb.bck");
self->cached_bcks[ANIM_JUMP_STRIKE]     = get_rarc_bck_direct("cuttj.bck", "jumpst.bck");
self->cached_bcks[ANIM_SPIN_ATTACK]     = get_rarc_bck_direct("cutu.bck", "cutued.bck");
self->cached_bcks[ANIM_HURT_ARMED]      = get_rarc_bck_direct("damsw.bck", "damswf.bck");
self->cached_bcks[ANIM_HURT_UNARMED]    = get_rarc_bck_direct("dam.bck", "damf.bck");
self->cached_bcks[ANIM_KNOCKDOWN_FRONT] = get_rarc_bck_direct("damff.bck", "damf.bck");
self->cached_bcks[ANIM_KNOCKDOWN_BACK]  = get_rarc_bck_direct("damfb.bck", "damb.bck");
self->cached_bcks[ANIM_GETUP_FRONT]     = get_rarc_bck_direct("damffup.bck", "damfbup.bck");
self->cached_bcks[ANIM_GETUP_BACK]      = get_rarc_bck_direct("damfbup.bck", "damffup.bck");
self->cached_bcks[ANIM_DRAW_WEAPON]     = get_rarc_bck_direct("takeboth.bck", "takesw.bck", "take.bck");
self->cached_bcks[ANIM_SHEATHE_WEAPON]  = get_rarc_bck_direct("putboth.bck", "putsw.bck", "takeboth.bck");
J3DAnmTransform* fallback = nullptr;
for (int i = 0; i < ANIM_COUNT; ++i) {
if (self->cached_bcks[i]) {
fallback = self->cached_bcks[i];
break;
}
}
if (!fallback) return;
for (int i = 0; i < ANIM_COUNT; ++i) {
if (!self->cached_bcks[i]) self->cached_bcks[i] = fallback;
}
J3DModel* target_skel = self->skel_model ? self->skel_model : self->body_model;
if (target_skel && self->cached_bcks[ANIM_IDLE_UNARMED]) {
if (self->bck_anm.init(self->cached_bcks[ANIM_IDLE_UNARMED], 1, J3DFrameCtrl::EMode_LOOP, 1.0f, 0, -1, false)) {
self->current_anim = ANIM_IDLE_UNARMED;
self->bck_ready = true;
}
}
}
static void set_clone_anim_state(DarkCloneActor* self, CloneAnimState next_state, float speed, int loop_mode, bool force_restart = false, bool play_reverse = false) {
if (!self->bck_ready) return;
J3DAnmTransform* target_bck = self->cached_bcks[next_state];
if (!target_bck) return;
if (self->current_anim != next_state || force_restart) {
self->current_anim = next_state;
s16 end_frame = target_bck->getFrameMax();
s16 start_frame = play_reverse ? (end_frame > 1 ? end_frame - 1 : 0) : 0;
float final_speed = play_reverse ? -std::abs(speed) : speed;
self->bck_anm.init(target_bck, 1, loop_mode, final_speed, start_frame, -1, false);
} else {
float final_speed = play_reverse ? -std::abs(speed) : speed;
self->bck_anm.setPlaySpeed(final_speed);
}
}
static void capture_sheathed_pose_from_putboth(DarkCloneActor* self) {
if (g_has_captured_sheathe_pose || !self->bck_ready) return;
J3DModel* master = self->skel_model ? self->skel_model : self->body_model;
J3DAnmTransform* put_bck = self->cached_bcks[ANIM_SHEATHE_WEAPON];
if (!master || !master->getModelData() || !put_bck) return;
u16 jnum = master->getModelData()->getJointNum();
if (self->jnt_pod >= jnum || self->jnt_back >= jnum || self->jnt_weapon_l >= jnum || self->jnt_shield_arm >= jnum) return;
mDoExt_bckAnm probe_anm;
s16 last_frame = put_bck->getFrameMax() > 1 ? (s16)(put_bck->getFrameMax() - 1) : 0;
if (!probe_anm.init(put_bck, 1, J3DFrameCtrl::EMode_NONE, 0.0f, last_frame, -1, false)) return;
Mtx id_mtx;
MTXIdentity(id_mtx);
master->setBaseTRMtx(id_mtx);
probe_anm.entry(master->getModelData());
master->calc();
probe_anm.remove(master->getModelData());
MtxP pod_mtx = master->getAnmMtx(self->jnt_pod);
MtxP back_mtx = master->getAnmMtx(self->jnt_back);
MtxP wl_mtx = master->getAnmMtx(self->jnt_weapon_l);
MtxP shd_mtx = master->getAnmMtx(self->jnt_shield_arm);
if (pod_mtx && back_mtx && wl_mtx && shd_mtx) {
Mtx inv_pod, inv_back, sw_world, sh_world;
mDoMtx_stack_c::copy(wl_mtx);
if (!self->has_dedicated_weapon_l) mDoMtx_stack_c::ZXYrotM(0, 16384, 0);
cMtx_copy(mDoMtx_stack_c::get(), sw_world);
mDoMtx_stack_c::copy(shd_mtx);
if (!self->has_dedicated_shield_arm) {
mDoMtx_stack_c::transM(8.0f, 0.0f, -6.0f);
mDoMtx_stack_c::ZXYrotM(16384, 32768, 0);
}
cMtx_copy(mDoMtx_stack_c::get(), sh_world);
if (C_MTXInverse(pod_mtx, inv_pod) && C_MTXInverse(back_mtx, inv_back)) {
C_MTXConcat(inv_pod, sw_world, g_sheathed_sw_rel_mtx);
C_MTXConcat(inv_back, sh_world, g_sheathed_sh_rel_mtx);
g_has_captured_sheathe_pose = true;
}
}
}static int clone_create_heap(fopAc_ac_c* actor_ptr) {
    DarkCloneActor* self = (DarkCloneActor*)actor_ptr;
    self->skel_model = nullptr;
    self->body_model = nullptr;
    self->head_model = nullptr;
    self->face_model = nullptr;
    self->hands_model = nullptr;
    self->sword_model = nullptr;
    self->shield_model = nullptr;
    self->sheath_model = nullptr;
    self->bck_ready = false;

    J3DModelData* skel_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/al.bmd", "bmdv/al.bmd", "al.bmd");
    if (skel_md) {
        self->skel_model = mDoExt_J3DModel__create(skel_md, 0x0, 0x11000084);
    }

    J3DModelData* body_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/body.bmd", "body.bmd", "bmdv/body.bmd");
    if (body_md && body_md != skel_md) {
        self->body_model = mDoExt_J3DModel__create(body_md, 0x0, 0x11000084);
    }

    if (!self->skel_model && !self->body_model) return 0;

    J3DModelData* head_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/head.bmd", "head.bmd", "bmdv/head.bmd");
    if (head_md) self->head_model = mDoExt_J3DModel__create(head_md, 0x0, 0x11000084);

    J3DModelData* face_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/face.bmd", "face.bmd", "bmdv/face.bmd");
    if (face_md) self->face_model = mDoExt_J3DModel__create(face_md, 0x0, 0x11000084);

    J3DModelData* hands_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/hands.bmd", "hands.bmd", "bmdv/hands.bmd");
    if (hands_md) self->hands_model = mDoExt_J3DModel__create(hands_md, 0x0, 0x11000084);

    J3DModelData* sw_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/al_swm.bmd", "bmwe/al_swm.bmd", "al_swm.bmd");
    if (!sw_md) sw_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/al_sw.bmd", "bmwe/al_sw.bmd", "al_sw.bmd");
    if (sw_md) self->sword_model = mDoExt_J3DModel__create(sw_md, 0x0, 0x11000084);

    J3DModelData* shd_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/al_sha.bmd", "bmwe/al_sha.bmd", "al_sha.bmd");
    if (!shd_md) shd_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/al_shb.bmd", "bmwe/al_shb.bmd", "al_shb.bmd");
    if (shd_md) self->shield_model = mDoExt_J3DModel__create(shd_md, 0x0, 0x11000084);

    J3DModelData* sheath_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/al_podm.bmd", "bmwe/al_podm.bmd", "al_podm.bmd");
    if (!sheath_md) sheath_md = find_bmd_in_arc(CUSTOM_ARC_NAME, "bmdr/al_pod.bmd", "bmwe/al_pod.bmd", "al_pod.bmd");
    if (sheath_md) self->sheath_model = mDoExt_J3DModel__create(sheath_md, 0x0, 0x11000084);

    resolve_clone_skeleton_joints(self);
    init_clone_bck_animations(self);
    capture_sheathed_pose_from_putboth(self);
    return 1;
}

static int clone_actor_create(void* ptr) {
    DarkCloneActor* self = (DarkCloneActor*)ptr;
    fopAcM_ct(self, DarkCloneActor);

    self->skel_model = nullptr;
    self->body_model = nullptr;
    self->head_model = nullptr;
    self->face_model = nullptr;
    self->hands_model = nullptr;
    self->sword_model = nullptr;
    self->shield_model = nullptr;
    self->sheath_model = nullptr;
    for (int i = 0; i < ANIM_COUNT; ++i) self->cached_bcks[i] = nullptr;
    self->current_anim = ANIM_IDLE_UNARMED;
    self->jnt_back = 3;
    self->jnt_head = 4;
    self->jnt_pod = 3;
    self->jnt_weapon_l = 15;
    self->jnt_shield_arm = 20;
    self->jnt_shield_back = 3;
    self->has_dedicated_pod = false;
    self->has_dedicated_weapon_l = false;
    self->has_dedicated_shield_arm = false;
    self->has_dedicated_shield_back = false;
    self->bck_ready = false;
    self->models_initialized = false;

    self->slot_index = (int)(fopAcM_GetParam(self) & 0xFF);
    self->hp = CLONE_MAX_HP;
    self->attack_timer = 0;
    self->roll_timer = 0;
    self->roll_cooldown = 0;
    self->guard_timer = 0;
    self->guard_hit_timer = 0;
    self->hurt_timer = 0;
    self->knockdown_timer = 0;
    self->getup_timer = 0;
    self->hurt_cooldown = 0;
    self->anim_tick = 0;
    self->sheathe_countdown = 0;
    self->equip_transition_timer = 0;
    self->slash_variant = 0;
    self->knockback_speed = 0.0f;
    self->knockback_yaw = 0;
    self->weapons_drawn = false;
    self->is_guarding = false;
    self->is_moving = false;
    self->is_walking = false;
    self->hit_from_back = false;
    self->playing_attack_anim = false;
    self->playing_equip_anim = false;
    self->current_move = MOVE_BASIC_SLASH;

    self->current.pos.y = resolve_ground_height(self->current.pos, self->current.pos.y);
    self->cached_ground_y = self->current.pos.y;

    self->cc_stts.Init(100, 0, self);
    self->at_sph.Set(s_at_sph_src);
    self->at_sph.SetStts(&self->cc_stts);
    self->tg_sph.Set(s_tg_sph_src);
    self->tg_sph.SetStts(&self->cc_stts);

    fopAcM_OffStatus(self, fopAcStts_CULL_e | fopAcStts_UNK_0x4000_e | fopAcStts_NOEXEC_e | fopAcStts_NODRAW_e);
    fopAcM_setCullSizeBox(self, -8000.0f, -3000.0f, -8000.0f, 8000.0f, 6000.0f, 8000.0f);
    fopAcM_setCullSizeFar(self, 100000.0f);

    if (!g_global_arc_loaded) {
        int res_state = dComIfG_resLoad(&g_global_res_phase, CUSTOM_ARC_NAME);
        if (res_state == cPhs_COMPLEATE_e) {
            g_global_arc_loaded = true;
        }
    }

    if (g_global_arc_loaded) {
        if (fopAcM_entrySolidHeap(self, clone_create_heap, 0xC0000)) {
            self->models_initialized = (self->skel_model != nullptr || self->body_model != nullptr);
        }
    }

    if (!self->models_initialized) {
        return cPhs_ERROR_e;
    }

    return cPhs_COMPLEATE_e;
}

static int clone_actor_is_delete(void*) {
    return 1;
}

static int clone_actor_delete(void*) {
    return 1;
}

static int get_link_exact_sword_damage() {
    u16 sword = dComIfGs_getSelectEquipSword();
    if (sword == dItemNo_LIGHT_SWORD_e) return 4;
    if (sword == dItemNo_MASTER_SWORD_e) return 2;
    return 1;
}

static int calculate_clone_move_damage(CloneMoveType move, int base_sword_damage) {
    switch (move) {
        case MOVE_ENDING_BLOW:
        case MOVE_BACK_SLICE:
            return base_sword_damage * 2;
        case MOVE_HELM_SPLITTER:
        case MOVE_MORTAL_DRAW:
        case MOVE_JUMP_STRIKE:
        case MOVE_GREAT_SPIN:
            return base_sword_damage * 4;
        case MOVE_SHIELD_BASH:
            return 2;
        case MOVE_BASIC_SLASH:
        default:
            return base_sword_damage;
    }
}

static bool is_summon_button_pressed() {
    if (dComIfGp_event_runCheck() || dComIfGp_isPauseFlag()) {
        return false;
    }
    u32 trig = mDoCPd_c::getTrig(0);
    return (trig & PAD_BUTTON_LEFT) != 0;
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
    if (roll < 24) return MOVE_BASIC_SLASH;
    if (roll < 36 && unlocked_skills >= 1) return MOVE_ENDING_BLOW;
    if (roll < 48 && unlocked_skills >= 2) return MOVE_SHIELD_BASH;
    if (roll < 62 && unlocked_skills >= 3) return MOVE_BACK_SLICE;
    if (roll < 76 && unlocked_skills >= 4) return MOVE_HELM_SPLITTER;
    if (roll < 88 && unlocked_skills >= 5) return MOVE_MORTAL_DRAW;
    if (roll < 95 && unlocked_skills >= 6) return MOVE_JUMP_STRIKE;
    if (unlocked_skills >= 7) return MOVE_GREAT_SPIN;
    return MOVE_JUMP_STRIKE;
}

// Identifica jogadores remotos do Twilight Essentials / multiplayer no mapa
static bool is_twilight_essentials_remote_player(fopAc_ac_c* actor, daAlink_c* local_link) {
    if (!actor || !local_link || actor == local_link) return false;
    if (is_actor_one_of_our_clones(actor)) return false;

    // 1. Mesmo profile de jogador (daAlink_c)
    if (fopAcM_GetName(actor) == fopAcM_GetName(local_link)) return true;

    // 2. Atores de jogador remoto registrados pelo Twilight Essentials (fopAc_ACTOR_e com colisao/attention ativa ou nome de player)
    if (fopAcM_GetGroup(actor) == fopAc_ACTOR_e && fopAcM_GetRoomNo(actor) == fopAcM_GetRoomNo(local_link)) {
        // Verifica se possui flag de dano/alvo ou attention habilitada como personagem jogavel remoto
        if (actor->attention_info.flags != 0 || actor->health > 0) {
            // Filtra objetos estaticos/NPCs comuns: jogadores remotos tem velocidade/angulo dinamico e altura de personagem
            float height_diff = std::abs(actor->eyePos.y - actor->current.pos.y);
            if (height_diff > 60.0f && height_diff < 220.0f) {
                return true;
            }
        }
    }
    return false;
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
        return nullptr;
    }

    if (is_twilight_essentials_remote_player(actor, local_link)) {
        list->items[list->count++] = actor;
    }
    return nullptr;
}

static void process_clone_incoming_hits(DarkCloneActor* self, daAlink_c* local_link) {if (!self->tg_sph.ChkTgHit()) return;
fopAc_ac_c* attacker = self->tg_sph.GetTgHitAc();
cCcD_Obj* hit_obj = self->tg_sph.GetTgHitObj();
self->tg_sph.ClrTgHit();
if (attacker == local_link || is_actor_one_of_our_clones(attacker)) {
return;
}
fopAc_ac_c* hit_owner = attacker ? attacker : (hit_obj ? hit_obj->GetAc() : nullptr);
if (!hit_owner || hit_owner == local_link || is_actor_one_of_our_clones(hit_owner)) {
return;
}
if (self->hurt_cooldown > 0 || self->knockdown_timer > 0 || self->getup_timer > 0) return;
s16 hit_dir = cM_atan2s(self->current.pos.x - hit_owner->current.pos.x, self->current.pos.z - hit_owner->current.pos.z);
s16 angle_diff = (s16)(hit_dir - self->shape_angle.y);
bool from_back = (std::abs((int)angle_diff) < 0x4000);
if (self->is_guarding && self->weapons_drawn && !from_back) {
self->hurt_cooldown = 14;
self->guard_hit_timer = 14;
self->knockback_speed = 9.0f;
self->knockback_yaw = hit_dir;
if (local_link) local_link->seStartSystem(Z2SE_HIT_SHIELD_ATTACK);
return;
}
int incoming_dmg = 4;
if (hit_obj && hit_obj->GetAtAtp() > 0) {
incoming_dmg = hit_obj->GetAtAtp() * 2;
}
self->hp = std::max(0, self->hp - incoming_dmg);
self->attack_timer = 0;
self->playing_attack_anim = false;
self->playing_equip_anim = false;
self->is_guarding = false;
self->hit_from_back = from_back;
self->knockback_yaw = hit_dir;
if (incoming_dmg >= 6 || self->hp == 0) {
self->knockdown_timer = 32;
self->getup_timer = 18;
self->hurt_timer = 0;
self->hurt_cooldown = 54;
self->knockback_speed = 20.0f;
} else {
self->hurt_timer = 22;
self->hurt_cooldown = 30;
self->knockback_speed = 13.0f;
}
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
fopAcM_OffStatus(self, fopAcStts_CULL_e | fopAcStts_UNK_0x4000_e | fopAcStts_NOEXEC_e | fopAcStts_NODRAW_e);
if (!self->models_initialized && g_global_arc_loaded) {
if (fopAcM_entrySolidHeap(self, clone_create_heap, 0xC0000)) {
self->models_initialized = (self->skel_model != nullptr || self->body_model != nullptr);
}
}
self->anim_tick++;
if (self->attack_timer > 0) self->attack_timer--;
if (self->roll_timer > 0) self->roll_timer--;
if (self->roll_cooldown > 0) self->roll_cooldown--;
if (self->hurt_cooldown > 0) self->hurt_cooldown--;
if (self->guard_hit_timer > 0) self->guard_hit_timer--;
if (self->hurt_timer > 0) self->hurt_timer--;
if (self->knockdown_timer > 0) {
self->knockdown_timer--;
} else if (self->getup_timer > 0) {
self->getup_timer--;
}
if (self->equip_transition_timer > 0) self->equip_transition_timer--;
if (self->guard_timer > 0) {
self->guard_timer--;
if (self->guard_timer == 0) self->is_guarding = false;
}
process_clone_incoming_hits(self, link);
self->is_moving = false;
self->is_walking = false;
if (self->knockback_speed > 0.2f) {
self->current.pos.x += cM_ssin(self->knockback_yaw) * self->knockback_speed;
self->current.pos.z += cM_scos(self->knockback_yaw) * self->knockback_speed;
self->knockback_speed *= 0.80f;
} else {
self->knockback_speed = 0.0f;
}
bool is_stunned = (self->hurt_timer > 0 || self->knockdown_timer > 0 || self->getup_timer > 0);
if (is_stunned) {
self->playing_attack_anim = false;
self->playing_equip_anim = false;
}
TargetList targets{};
targets.count = 0;
fopAcM_Search(collect_targets_cb, &targets);
fopAc_ac_c* locked_actor = dComIfGp_getAttention()->LockonTarget(0);
if (locked_actor && locked_actor != link && !is_actor_one_of_our_clones(locked_actor)) {
bool valid_lock = false;
if (fopAcM_GetGroup(locked_actor) == fopAc_ENEMY_e) {
fopEn_enemy_c* locked_enemy = (fopEn_enemy_c*)locked_actor;
if (!locked_enemy->checkDeadFlg()) valid_lock = true;
} else if (is_twilight_essentials_remote_player(locked_actor, link)) {
valid_lock = true;
}
if (valid_lock && targets.count < MAX_TARGETS) {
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
int move_damage = calculate_clone_move_damage(self->current_move, exact_player_damage);
if (!is_stunned && targets.count > 0) {
if (!self->weapons_drawn) {
self->weapons_drawn = true;
self->equip_transition_timer = 26;
self->playing_equip_anim = true;
link->seStartSystem(Z2SE_AL_SWORD_SWING_S);
}
self->sheathe_countdown = random_sheathe_frames();
fopAc_ac_c* target = targets.items[self->slot_index % targets.count];
float dx = target->current.pos.x - self->current.pos.x;
float dz = target->current.pos.z - self->current.pos.z;
float dist = std::sqrt(dx * dx + dz * dz);
s16 desired_yaw = cM_atan2s(dx, dz);
cLib_addCalcAngleS(&self->shape_angle.y, desired_yaw, 4, 0x1600, 0x180);
self->current.angle.y = self->shape_angle.y;
if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = (fopEn_enemy_c*)target;
if (dist < fopAcM_searchActorDistanceXZ(link, target)) {
enemy->attention_info.position = self->current.pos;
enemy->shape_angle.y = cM_atan2s(-dx, -dz);
enemy->current.angle.y = enemy->shape_angle.y;
}
}
if (dist > CLONE_ATTACK_RANGE && !self->playing_attack_anim) {
self->is_guarding = false;
self->is_moving = true;
if (dist > CLONE_ROLL_DIST && self->roll_timer == 0 && self->roll_cooldown == 0 && !self->playing_equip_anim) {
self->roll_timer = CLONE_ROLL_DURATION;
self->roll_cooldown = 34;
link->seStartSystem(Z2SE_AL_V_SOTOMO_ROLL);
}
float current_speed = (self->roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
self->current.pos.x += (dx / dist) * current_speed;
self->current.pos.z += (dz / dist) * current_speed;
} else {
if (dist > CLONE_STOP_DIST && !self->playing_attack_anim) {
self->is_moving = true;
self->is_walking = true;
self->current.pos.x += (dx / dist) * CLONE_WALK_SPEED;
self->current.pos.z += (dz / dist) * CLONE_WALK_SPEED;
}
if (!self->playing_attack_anim && !self->playing_equip_anim && self->attack_timer > 0 && !self->is_guarding && (std::rand() % 100) < 28) {
self->is_guarding = true;
self->guard_timer = CLONE_GUARD_DURATION;
}
if (self->attack_timer == CLONE_ATTACK_COOLDOWN - 14) {
cXyz hit_pos(target->current.pos.x, target->current.pos.y + 65.0f, target->current.pos.z);
if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = (fopEn_enemy_c*)target;
if (!enemy->checkDeadFlg()) {
if (self->current_move == MOVE_SHIELD_BASH) {
enemy->onDownFlg();
enemy->speedF = -24.0f;
enemy->speed.y = 14.0f;
dComIfGp_setHitMark(2, target, &hit_pos, &self->shape_angle, nullptr, 0);
link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
} else {
if (enemy->health > 0) enemy->health = std::max(0, enemy->health - move_damage);
enemy->speedF = -20.0f;
enemy->speed.y = 13.0f;
if (self->current_move != MOVE_BASIC_SLASH) enemy->onDownFlg();
dComIfGp_setHitMark(1, target, &hit_pos, &self->shape_angle, nullptr, 0);
link->seStartSystem(Z2SE_HIT_SWORD);
if (enemy->health == 0) enemy->onDownFlg();
}
}
} else if (is_twilight_essentials_remote_player(target, link)) {
// Aplica dano, knockback e hit-mark compatíveis com o Twilight Essentials PvP
if (target->health > 0) {
target->health = std::max(0, (int)target->health - move_damage);
}
target->speedF = (self->current_move == MOVE_SHIELD_BASH) ? -22.0f : -18.0f;
target->speed.y = 13.0f;
dComIfGp_setHitMark(self->current_move == MOVE_SHIELD_BASH ? 2 : 1, target, &hit_pos, &self->shape_angle, nullptr, 0);
link->seStartSystem(self->current_move == MOVE_SHIELD_BASH ? Z2SE_HIT_METAL_WEAPON : Z2SE_HIT_SWORD);
}
}
if (self->attack_timer == 0 && !self->playing_attack_anim && !self->playing_equip_anim && !self->is_guarding) {
self->current_move = choose_clone_technique(unlocked_skills);
self->slash_variant = std::rand() % 2;
self->playing_attack_anim = true;
link->seStartSystem(Z2SE_AL_SWORD_SWING_S);
self->attack_timer = CLONE_ATTACK_COOLDOWN;
}
}
} else if (!is_stunned) {
self->is_guarding = false;
if (self->weapons_drawn && !self->playing_attack_anim && !self->playing_equip_anim) {
if (self->sheathe_countdown > 0) {
self->sheathe_countdown--;
} else {
self->weapons_drawn = false;
self->equip_transition_timer = 26;
self->playing_equip_anim = true;
link->seStartSystem(Z2SE_SY_CURSOR_OK);
}
}
if (!self->playing_attack_anim) {
float follow_dist = 145.0f + 45.0f * (float)self->slot_index;
float dx = link->current.pos.x - self->current.pos.x;
float dz = link->current.pos.z - self->current.pos.z;
float dist = std::sqrt(dx * dx + dz * dz);
s16 desired_yaw = cM_atan2s(dx, dz);
cLib_addCalcAngleS(&self->shape_angle.y, desired_yaw, 4, 0x1500, 0x180);
self->current.angle.y = self->shape_angle.y;
if (dist > follow_dist) {
self->is_moving = true;
if (dist < follow_dist + 190.0f) {
self->is_walking = true;
self->current.pos.x += (dx / dist) * CLONE_WALK_SPEED;
self->current.pos.z += (dz / dist) * CLONE_WALK_SPEED;
} else {
if (dist > CLONE_ROLL_DIST && self->roll_timer == 0 && self->roll_cooldown == 0 && !self->playing_equip_anim) {
self->roll_timer = CLONE_ROLL_DURATION;
self->roll_cooldown = 34;
}
float current_speed = (self->roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
self->current.pos.x += (dx / dist) * current_speed;
self->current.pos.z += (dz / dist) * current_speed;
}
}
}
}
if ((self->anim_tick + self->slot_index) % 3 == 0) {
self->cached_ground_y = resolve_ground_height(self->current.pos, link->current.pos.y);
}
self->current.pos.y += (self->cached_ground_y - self->current.pos.y) * 0.45f;
s16 render_yaw = self->shape_angle.y;
s16 pitch_x = 0;
float jump_y = 0.0f;
float lunge = 0.0f;
if (self->roll_timer > 0 && !self->bck_ready) {
float prog = 1.0f - ((float)self->roll_timer / (float)CLONE_ROLL_DURATION);
pitch_x = (s16)(prog * 65535.0f);
} else if (self->playing_attack_anim) {
float slash_t = std::min(1.0f, (float)(CLONE_ATTACK_COOLDOWN - self->attack_timer) / 28.0f);
if (self->current_move == MOVE_JUMP_STRIKE || self->current_move == MOVE_HELM_SPLITTER) {
jump_y = std::sin(slash_t * 3.14159f) * 65.0f;
lunge = std::sin(slash_t * 3.14159f) * 28.0f;
} else if (self->current_move == MOVE_ENDING_BLOW || self->current_move == MOVE_MORTAL_DRAW) {
lunge = std::sin(slash_t * 3.14159f) * 35.0f;
}
}
if (self->bck_ready) {
if (self->knockdown_timer > 0) {
set_clone_anim_state(self, self->hit_from_back ? ANIM_KNOCKDOWN_BACK : ANIM_KNOCKDOWN_FRONT, 1.0f, J3DFrameCtrl::EMode_NONE);
} else if (self->getup_timer > 0) {
set_clone_anim_state(self, self->hit_from_back ? ANIM_GETUP_BACK : ANIM_GETUP_FRONT, 1.0f, J3DFrameCtrl::EMode_NONE);
} else if (self->hurt_timer > 0) {
set_clone_anim_state(self, self->weapons_drawn ? ANIM_HURT_ARMED : ANIM_HURT_UNARMED, 1.0f, J3DFrameCtrl::EMode_NONE);
} else if (self->guard_hit_timer > 0) {
set_clone_anim_state(self, ANIM_GUARD_HIT, 1.0f, J3DFrameCtrl::EMode_NONE);
} else if (self->roll_timer > 0) {
bool starting_roll = (self->roll_timer == CLONE_ROLL_DURATION);
set_clone_anim_state(self, ANIM_ROLL, 1.0f, J3DFrameCtrl::EMode_NONE, starting_roll);
if (!starting_roll && self->bck_anm.isStop()) {
self->roll_timer = 0;
}
} else if (self->playing_equip_anim) {
bool starting_equip = (self->equip_transition_timer == 26);
bool is_sheathing = !self->weapons_drawn;
set_clone_anim_state(self, is_sheathing ? ANIM_SHEATHE_WEAPON : ANIM_DRAW_WEAPON, 1.0f, J3DFrameCtrl::EMode_NONE, starting_equip, false);
if (!starting_equip && (self->bck_anm.isStop() || self->equip_transition_timer == 0)) {
self->playing_equip_anim = false;
self->equip_transition_timer = 0;
}
} else if (self->playing_attack_anim) {
CloneAnimState atk_anim = (self->slash_variant == 0) ? ANIM_SLASH_1 : ANIM_SLASH_2;
if (self->current_move == MOVE_ENDING_BLOW) atk_anim = ANIM_ENDING_BLOW;
else if (self->current_move == MOVE_SHIELD_BASH) atk_anim = ANIM_SHIELD_BASH;
else if (self->current_move == MOVE_BACK_SLICE) atk_anim = ANIM_BACK_SLICE;
else if (self->current_move == MOVE_HELM_SPLITTER) atk_anim = ANIM_HELM_SPLITTER;
else if (self->current_move == MOVE_MORTAL_DRAW) atk_anim = ANIM_MORTAL_DRAW;
else if (self->current_move == MOVE_JUMP_STRIKE) atk_anim = ANIM_JUMP_STRIKE;
else if (self->current_move == MOVE_GREAT_SPIN) atk_anim = ANIM_SPIN_ATTACK;
bool starting_now = (self->attack_timer == CLONE_ATTACK_COOLDOWN);
set_clone_anim_state(self, atk_anim, 1.0f, J3DFrameCtrl::EMode_NONE, starting_now);
if (!starting_now && (self->bck_anm.isStop() || self->attack_timer == 0)) {
self->playing_attack_anim = false;
}
} else if (self->is_guarding) {
set_clone_anim_state(self, ANIM_GUARD, 1.0f, J3DFrameCtrl::EMode_LOOP);
} else if (self->is_moving) {
if (self->is_walking) {
set_clone_anim_state(self, self->weapons_drawn ? ANIM_WALK_ARMED : ANIM_WALK_UNARMED, 0.85f, J3DFrameCtrl::EMode_LOOP);
} else {
set_clone_anim_state(self, self->weapons_drawn ? ANIM_RUN_ARMED : ANIM_RUN_UNARMED, 1.05f, J3DFrameCtrl::EMode_LOOP);
}
} else {
set_clone_anim_state(self, self->weapons_drawn ? ANIM_IDLE_ARMED : ANIM_IDLE_UNARMED, 1.0f, J3DFrameCtrl::EMode_LOOP);
}
self->bck_anm.play();
} else {
if (self->attack_timer <= 12) self->playing_attack_anim = false;
if (self->equip_transition_timer == 0) self->playing_equip_anim = false;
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
Mtx base_mtx;
cMtx_copy(mDoMtx_stack_c::get(), base_mtx);
J3DModel* primary_body = self->skel_model ? self->skel_model : self->body_model;
if (primary_body && primary_body->getModelData()) {
primary_body->setBaseTRMtx(base_mtx);
if (self->bck_ready) self->bck_anm.entry(primary_body->getModelData());
primary_body->calc();
if (self->bck_ready) self->bck_anm.remove(primary_body->getModelData());
}
if (self->body_model && self->body_model != primary_body && self->body_model->getModelData()) {
self->body_model->setBaseTRMtx(base_mtx);
if (self->bck_ready && primary_body && self->body_model->getModelData()->getJointNum() == primary_body->getModelData()->getJointNum()) {
self->bck_anm.entry(self->body_model->getModelData());
self->body_model->calc();
self->bck_anm.remove(self->body_model->getModelData());
} else {
self->body_model->calc();
}
}
cXyz body_center{self->current.pos.x, self->current.pos.y + 70.0f, self->current.pos.z};
self->tg_sph.SetC(body_center);
dComIfG_Ccsp()->Set(&self->tg_sph);
// Esfera de colisao fisica AT para acionar reacoes de golpe/animacao de dano no Twilight Essentials e inimigos
// Nunca ativa se o dono local estiver no alcance frontal do golpe
float dist_to_owner = fopAcM_searchActorDistanceXZ(self, link);
if (self->playing_attack_anim && self->attack_timer > CLONE_ATTACK_COOLDOWN - 26 && dist_to_owner > 140.0f) {
cXyz sword_hit_pos{
self->current.pos.x + cM_ssin(self->shape_angle.y) * 95.0f,
self->current.pos.y + 75.0f,
self->current.pos.z + cM_scos(self->shape_angle.y) * 95.0f
};
self->at_sph.SetAtAtp(move_damage);
self->at_sph.SetAtType(self->current_move == MOVE_SHIELD_BASH ? AT_TYPE_SHIELD_ATTACK : (AT_TYPE_NORMAL_SWORD | AT_TYPE_UNK));
self->at_sph.SetAtSpl(self->current_move != MOVE_BASIC_SLASH ? dCcG_At_Spl_UNK_1 : dCcG_At_Spl_UNK_0);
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
fopAcM_OffStatus(self, fopAcStts_CULL_e | fopAcStts_NOEXEC_e | fopAcStts_NODRAW_e);
J3DModel* master = self->skel_model ? self->skel_model : self->body_model;
if (!master || !master->getModelData()) return 1;
g_env_light.settingTevStruct(0, &self->current.pos, &self->tevStr);
u16 master_jnum = master->getModelData()->getJointNum();
MtxP head_mtx = (self->jnt_head < master_jnum) ? master->getAnmMtx(self->jnt_head) : nullptr;
MtxP pod_mtx  = (self->jnt_pod < master_jnum) ? master->getAnmMtx(self->jnt_pod) : nullptr;
MtxP back_mtx = (self->jnt_back < master_jnum) ? master->getAnmMtx(self->jnt_back) : nullptr;
MtxP wl_mtx   = (self->jnt_weapon_l < master_jnum) ? master->getAnmMtx(self->jnt_weapon_l) : nullptr;
MtxP shd_mtx  = (self->jnt_shield_arm < master_jnum) ? master->getAnmMtx(self->jnt_shield_arm) : nullptr;
g_env_light.setLightTevColorType_MAJI(master, &self->tevStr);
mDoExt_modelUpdateDL(master);
if (self->body_model && self->body_model != master && self->body_model->getModelData()) {
if (self->body_model->getModelData()->getJointNum() == master_jnum) {
g_env_light.setLightTevColorType_MAJI(self->body_model, &self->tevStr);
mDoExt_modelUpdateDL(self->body_model);
}
}
if (self->head_model && head_mtx) {
self->head_model->setBaseTRMtx(head_mtx);
g_env_light.setLightTevColorType_MAJI(self->head_model, &self->tevStr);
mDoExt_modelUpdateDL(self->head_model);
}
if (self->face_model && head_mtx) {
self->face_model->setBaseTRMtx(head_mtx);
g_env_light.setLightTevColorType_MAJI(self->face_model, &self->tevStr);
mDoExt_modelUpdateDL(self->face_model);
}
dKy_tevstr_c w_tev = self->tevStr;
w_tev.AmbCol.r = 14; w_tev.AmbCol.g = 14; w_tev.AmbCol.b = 22;
w_tev.TevColor.r = -80; w_tev.TevColor.g = -80; w_tev.TevColor.b = -65;
if (self->sheath_model && pod_mtx) {
mDoMtx_stack_c::copy(pod_mtx);
if (!self->has_dedicated_pod) {
mDoMtx_stack_c::transM(6.0f, 18.0f, -11.0f);
mDoMtx_stack_c::ZXYrotM(0, -16384, -22500);
}
self->sheath_model->setBaseTRMtx(mDoMtx_stack_c::get());
g_env_light.setLightTevColorType_MAJI(self->sheath_model, &w_tev);
mDoExt_modelUpdateDL(self->sheath_model);
}
bool show_in_hand = self->weapons_drawn;
if (self->playing_equip_anim && self->equip_transition_timer > 13) {
show_in_hand = !self->weapons_drawn;
}
if (show_in_hand) {
if (self->sword_model && wl_mtx) {
mDoMtx_stack_c::copy(wl_mtx);
if (!self->has_dedicated_weapon_l) {
mDoMtx_stack_c::ZXYrotM(0, 16384, 0);
}
self->sword_model->setBaseTRMtx(mDoMtx_stack_c::get());
g_env_light.setLightTevColorType_MAJI(self->sword_model, &w_tev);
mDoExt_modelUpdateDL(self->sword_model);
}
if (self->shield_model && shd_mtx) {
mDoMtx_stack_c::copy(shd_mtx);
if (!self->has_dedicated_shield_arm) {
mDoMtx_stack_c::transM(8.0f, 0.0f, -6.0f);
mDoMtx_stack_c::ZXYrotM(16384, 32768, 0);
}
self->shield_model->setBaseTRMtx(mDoMtx_stack_c::get());
g_env_light.setLightTevColorType_MAJI(self->shield_model, &w_tev);
mDoExt_modelUpdateDL(self->shield_model);
}
} else {
if (self->sword_model && pod_mtx) {
if (g_has_captured_sheathe_pose) {
Mtx final_sw_mtx;
C_MTXConcat(pod_mtx, g_sheathed_sw_rel_mtx, final_sw_mtx);
self->sword_model->setBaseTRMtx(final_sw_mtx);
} else {
mDoMtx_stack_c::copy(pod_mtx);
self->sword_model->setBaseTRMtx(mDoMtx_stack_c::get());
}
g_env_light.setLightTevColorType_MAJI(self->sword_model, &w_tev);
mDoExt_modelUpdateDL(self->sword_model);
}
if (self->shield_model && back_mtx) {
if (g_has_captured_sheathe_pose) {
Mtx final_sh_mtx;
C_MTXConcat(back_mtx, g_sheathed_sh_rel_mtx, final_sh_mtx);
self->shield_model->setBaseTRMtx(final_sh_mtx);
} else {
mDoMtx_stack_c::copy(back_mtx);
mDoMtx_stack_c::transM(0.0f, 12.0f, -12.0f);
mDoMtx_stack_c::ZXYrotM(0, 32768, 0);
self->shield_model->setBaseTRMtx(mDoMtx_stack_c::get());
}
g_env_light.setLightTevColorType_MAJI(self->shield_model, &w_tev);
mDoExt_modelUpdateDL(self->shield_model);
}
}
return 1;
}
static void spawn_real_clone_actor(daAlink_c* link) {
if (!svc_actor || g_clone_profile == 0) return;
if (!g_global_arc_loaded) {
int res_state = dComIfG_resLoad(&g_global_res_phase, CUSTOM_ARC_NAME);
if (res_state == cPhs_COMPLEATE_e) {
g_global_arc_loaded = true;
} else {
return;
}
}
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
float side_dist = 145.0f + 55.0f * (float)(slot / 2);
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
desc.priority_group = 8;
desc.process_size = sizeof(DarkCloneActor);
desc.draw_priority = 0x3F0;
desc.status = 0;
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
if (!g_global_arc_loaded) {
int res_state = dComIfG_resLoad(&g_global_res_phase, CUSTOM_ARC_NAME);
if (res_state == cPhs_COMPLEATE_e) {
g_global_arc_loaded = true;
}
}
if (link != g_last_link_instance) {
clear_all_active_clones();
g_last_link_instance = link;
g_has_captured_sheathe_pose = false;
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
if (g_global_arc_loaded) {
dComIfG_resDelete(&g_global_res_phase, CUSTOM_ARC_NAME);
g_global_arc_loaded = false;
}
if (svc_actor && g_clone_actor_handle != 0) {
svc_actor->unregister_actor(mod_ctx, g_clone_actor_handle);
g_clone_actor_handle = 0;
}
return MOD_OK;
}
}
