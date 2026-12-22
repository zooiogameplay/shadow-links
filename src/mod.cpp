#include "mods/service.hpp"
#include "mods/svc/actor.h"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphBase/J3DDrawBuffer.h"
#include "JSystem/J3DGraphBase/J3DPacket.h"
#include "JSystem/J3DGraphBase/J3DSys.h"
#include "d/actor/d_a_alink.h"
#include "d/d_cc_d.h"
#include "d/d_com_inf_game.h"
#include "f_op/f_op_actor_mng.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_mtx.h"

#include <dolphin/gx.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(ActorService, svc_actor);

static constexpr int MAX_CLONES = 7;
static constexpr int CLONE_HEARTS = 16;
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4;
static constexpr float CLONE_SCALE = 1.0f;
static constexpr float CLONE_RUN_SPEED = 18.0f;
static constexpr float CLONE_ROLL_SPEED = 26.5f;
static constexpr float CLONE_ROLL_DIST = 310.0f;
static constexpr float CLONE_ATTACK_RANGE = 165.0f;
static constexpr float CLONE_STOP_DIST = 128.0f;
static constexpr int CLONE_ATTACK_COOLDOWN = 28;
static constexpr int CLONE_ROLL_DURATION = 15;
static constexpr int CLONE_GUARD_DURATION = 22;
static constexpr int CLONE_STUN_DURATION = 40;

enum CloneMoveType {
    MOVE_BASIC_SLASH = 0,
    MOVE_SHIELD_BASH,
    MOVE_HELM_SPLITTER,
    MOVE_MORTAL_DRAW,
    MOVE_GREAT_SPIN
};

struct DarkCloneActor;

class DarkClonePacket : public J3DPacket {
public:
    DarkCloneActor* owner = nullptr;
    void draw() override;
};

struct DarkCloneActor : public fopAc_ac_c {
    dCcD_Stts cc_stts;
    dCcD_Sph at_sph;
    dCcD_Sph tg_sph;
    DarkClonePacket render_packet;
    int slot_index;
    int hp;
    int attack_timer;
    int roll_timer;
    int roll_cooldown;
    int guard_timer;
    int hurt_cooldown;
    int stunned_timer;
    int anim_tick;
    bool is_guarding;
    bool is_moving;
    CloneMoveType current_move;
};

static ProfileName g_clone_profile = 0;
static ActorHandle g_clone_actor_handle = 0;
static ActorId g_clone_ids[MAX_CLONES] = {0};
static daAlink_c* g_last_link_instance = nullptr;
static bool g_summon_btn_was_pressed = false;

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
        {0x0, {{0x0, 0x0, 0x0}, {0xD8FBFDFF, 0x3}, 0x75}},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {dCcD_SE_METAL, 0x0, 0x0, 0x0, 0x0},
        {0x0},
    },
    {
        {{0.0f, 0.0f, 0.0f}, 45.0f}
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

static void gx_draw_box(float hx, float hy, float hz, u8 r, u8 g, u8 b, u8 a) {
    GXSetChanMatColor(GX_COLOR0A0, GXColor{r, g, b, a});
    GXBegin(GX_QUADS, GX_VTXFMT0, 24);
    GXPosition3f32(-hx,  hy,  hz); GXPosition3f32( hx,  hy,  hz);
    GXPosition3f32( hx, -hy,  hz); GXPosition3f32(-hx, -hy,  hz);

    GXPosition3f32( hx,  hy, -hz); GXPosition3f32(-hx,  hy, -hz);
    GXPosition3f32(-hx, -hy, -hz); GXPosition3f32( hx, -hy, -hz);

    GXPosition3f32(-hx,  hy, -hz); GXPosition3f32(-hx,  hy,  hz);
    GXPosition3f32(-hx, -hy,  hz); GXPosition3f32(-hx, -hy, -hz);

    GXPosition3f32( hx,  hy,  hz); GXPosition3f32( hx,  hy, -hz);
    GXPosition3f32( hx, -hy, -hz); GXPosition3f32( hx, -hy,  hz);

    GXPosition3f32(-hx,  hy, -hz); GXPosition3f32( hx,  hy, -hz);
    GXPosition3f32( hx,  hy,  hz); GXPosition3f32(-hx,  hy,  hz);

    GXPosition3f32(-hx, -hy,  hz); GXPosition3f32( hx, -hy,  hz);
    GXPosition3f32( hx, -hy, -hz); GXPosition3f32(-hx, -hy, -hz);
    GXEnd();
}

static void gx_draw_part(MtxP root_mtx, float ox, float oy, float oz, s16 rx, s16 ry, s16 rz, float hx, float hy, float hz, u8 r, u8 g, u8 b, u8 a) {
    mDoMtx_stack_c::copy(root_mtx);
    mDoMtx_stack_c::transM(ox, oy, oz);
    if (rx != 0 || ry != 0 || rz != 0) {
        mDoMtx_stack_c::ZXYrotM(rx, ry, rz);
    }
    Mtx mv;
    cMtx_concat(j3dSys.getViewMtx(), mDoMtx_stack_c::get(), mv);
    GXLoadPosMtxImm(mv, GX_PNMTX0);
    gx_draw_box(hx, hy, hz, r, g, b, a);
}

void DarkClonePacket::draw() {
    DarkCloneActor* self = owner;
    if (!self) return;

    s16 render_angle = self->shape_angle.y;
    s16 pitch_x = 0;
    s16 wobble_z = 0;
    float y_offset = 0.0f;
    float forward_lunge = 0.0f;

    bool is_hurt_flash = (self->hurt_cooldown > 18);
    bool is_slashing = (self->attack_timer > CLONE_ATTACK_COOLDOWN - 14);
    float slash_progress = is_slashing ? ((float)(CLONE_ATTACK_COOLDOWN - self->attack_timer) / 14.0f) : 0.0f;

    if (is_hurt_flash) {
        float hurt_prog = (float)(38 - self->hurt_cooldown) / 20.0f;
        pitch_x = -3800;
        wobble_z = 2400;
        y_offset = 22.0f * std::sin(std::min(1.0f, hurt_prog) * 3.14159f);
        forward_lunge = -32.0f;
    } else if (self->stunned_timer > 0) {
        wobble_z = (s16)(std::sin(self->anim_tick * 0.65f) * 3000.0f);
        render_angle += (s16)(std::cos(self->anim_tick * 0.45f) * 2000.0f);
    } else if (self->roll_timer > 0) {
        float progress = 1.0f - ((float)self->roll_timer / (float)CLONE_ROLL_DURATION);
        y_offset = 24.0f * std::sin(progress * 3.14159f);
        render_angle += (s16)(progress * 65535.0f);
    } else if (is_slashing) {
        forward_lunge = 42.0f * std::sin(slash_progress * 3.14159f);
        if (self->current_move == MOVE_GREAT_SPIN) {
            render_angle += (s16)(slash_progress * 65535.0f);
        } else if (self->current_move == MOVE_HELM_SPLITTER) {
            y_offset = 55.0f * std::sin(slash_progress * 3.14159f);
        }
    }

    cXyz clone_pos{
        self->current.pos.x + forward_lunge * cM_ssin(self->shape_angle.y),
        self->current.pos.y + y_offset,
        self->current.pos.z + forward_lunge * cM_scos(self->shape_angle.y)
    };

    mDoMtx_stack_c::transS(clone_pos.x, clone_pos.y, clone_pos.z);
    mDoMtx_stack_c::ZXYrotM(pitch_x, render_angle, wobble_z);
    Mtx root_mtx;
    cMtx_copy(mDoMtx_stack_c::get(), root_mtx);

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

    u8 r = is_hurt_flash ? 160 : 18;
    u8 g = 16;
    u8 b = is_hurt_flash ? 24 : 28;
    u8 a = 255;

    float leg_swing = self->is_moving ? std::sin(self->anim_tick * 0.42f) * 5200.0f : 0.0f;
    s16 sword_pitch = is_slashing ? (s16)(-12000 + slash_progress * 26000.0f) : -4500;
    s16 sword_yaw = is_slashing ? (s16)(-9000 + slash_progress * 18000.0f) : 0;

    // Tronco e túnica sombria
    gx_draw_part(root_mtx, 0.0f, 96.0f, 0.0f, 0, 0, 0, 14.0f, 24.0f, 9.0f, r, g, b, a);
    gx_draw_part(root_mtx, 0.0f, 68.0f, 0.0f, 0, 0, 0, 15.5f, 10.0f, 10.5f, 12, 12, 18, a);

    // Cabeça, olhos vermelhos e gorro pontudo do Dark Link
    gx_draw_part(root_mtx, 0.0f, 134.0f, 0.0f, 0, 0, 0, 11.5f, 12.0f, 11.5f, 26, 24, 34, a);
    gx_draw_part(root_mtx, -4.5f, 136.0f, 11.8f, 0, 0, 0, 2.2f, 1.5f, 0.6f, 255, 20, 20, 255);
    gx_draw_part(root_mtx,  4.5f, 136.0f, 11.8f, 0, 0, 0, 2.2f, 1.5f, 0.6f, 255, 20, 20, 255);
    gx_draw_part(root_mtx, 0.0f, 146.0f, -6.0f, -3500, 0, 0, 12.5f, 7.0f, 15.0f, r, g, b, a);
    gx_draw_part(root_mtx, 0.0f, 149.0f, -24.0f, -6500, 0, 0, 8.0f, 5.5f, 14.0f, r, g, b, a);

    // Pernas animadas
    gx_draw_part(root_mtx, -7.5f, 34.0f, 0.0f, (s16)leg_swing, 0, 0, 5.5f, 32.0f, 6.0f, 14, 14, 20, a);
    gx_draw_part(root_mtx,  7.5f, 34.0f, 0.0f, (s16)-leg_swing, 0, 0, 5.5f, 32.0f, 6.0f, 14, 14, 20, a);

    // Braço esquerdo + Master Sword sombria
    gx_draw_part(root_mtx, 19.0f, 100.0f, 6.0f, sword_pitch, sword_yaw, 0, 4.8f, 18.0f, 4.8f, r, g, b, a);
    gx_draw_part(root_mtx, 21.0f, 96.0f, 46.0f, sword_pitch, sword_yaw, 0, 2.2f, 3.2f, 44.0f, 135, 45, 210, 255);
    gx_draw_part(root_mtx, 21.0f, 96.0f, 14.0f, sword_pitch, sword_yaw, 0, 9.0f, 2.5f, 2.5f, 55, 55, 80, 255);

    // Braço direito + Hylian Shield sombrio
    float shield_fwd = self->is_guarding ? 18.0f : 8.0f;
    gx_draw_part(root_mtx, -19.0f, 98.0f, shield_fwd, 0, 0, 0, 4.8f, 18.0f, 4.8f, r, g, b, a);
    gx_draw_part(root_mtx, -22.0f, 96.0f, shield_fwd + 8.0f, 0, 4500, 0, 14.0f, 19.0f, 2.5f, 26, 32, 54, 255);

    j3dSys.reinitGX();
    GXSetNumIndStages(0);
}

static int clone_actor_create(void* ptr) {
    auto* self = static_cast<DarkCloneActor*>(ptr);
    fopAcM_ct(self, DarkCloneActor);

    new (&self->render_packet) DarkClonePacket();
    self->render_packet.owner = self;

    self->slot_index = static_cast<int>(fopAcM_GetParam(self) & 0xFF);
    self->hp = CLONE_MAX_HP;
    self->attack_timer = 0;
    self->roll_timer = 0;
    self->roll_cooldown = 0;
    self->guard_timer = 0;
    self->hurt_cooldown = 0;
    self->stunned_timer = 0;
    self->anim_tick = 0;
    self->is_guarding = false;
    self->is_moving = false;
    self->current_move = MOVE_BASIC_SLASH;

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
static int clone_actor_delete(void*) {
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
static const u16 skill_bits[] = {0x2904, 0x2908, 0x2910, 0x2920, 0x2940, 0x2980, 0x2A01};
for (u16 bit : skill_bits) {
if (dComIfGs_isEventBit(bit)) count++;
}
return count;
}
static CloneMoveType choose_clone_technique(int unlocked_skills) {
if (unlocked_skills <= 0) {
return (std::rand() % 4 == 0) ? MOVE_SHIELD_BASH : MOVE_BASIC_SLASH;
}
int roll = std::rand() % 100;
if (roll < 35) return MOVE_BASIC_SLASH;
if (roll < 55 && unlocked_skills >= 2) return MOVE_SHIELD_BASH;
if (roll < 73 && unlocked_skills >= 3) return MOVE_HELM_SPLITTER;
if (roll < 89 && unlocked_skills >= 4) return MOVE_MORTAL_DRAW;
if (unlocked_skills >= 7) return MOVE_GREAT_SPIN;
return MOVE_BASIC_SLASH;
}
static void* collect_targets_cb(void* actor_ptr, void* data) {
fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actor_ptr);
if (!actor) return nullptr;
daAlink_c* local_link = daAlink_getAlinkActorClass();
if (!local_link || actor == local_link) return nullptr;
for (int i = 0; i < MAX_CLONES; ++i) {
if (g_clone_ids[i] != 0 && fopAcM_SearchByID(g_clone_ids[i]) == actor) {
return nullptr;
}
}
float dy = std::abs(actor->current.pos.y - local_link->current.pos.y);
if (dy > 400.0f) return nullptr;
auto* list = static_cast<std::vector<fopAc_ac_c*>*>(data);
if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(actor);
if (enemy->health > 0 && !enemy->checkDeadFlg()) {
list->push_back(actor);
}
return nullptr;
}
return nullptr;
}
static int clone_actor_execute(void* ptr) {
auto* self = static_cast<DarkCloneActor*>(ptr);
daAlink_c* link = daAlink_getAlinkActorClass();
if (!link || link != g_last_link_instance || fopAcM_GetRoomNo(link) != fopAcM_GetRoomNo(self) || self->hp <= 0) {
if (self->slot_index >= 0 && self->slot_index < MAX_CLONES) {
g_clone_ids[self->slot_index] = 0;
}
fopAcM_delete(self);
return 1;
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
self->is_moving = false;
self->current.pos.y = link->current.pos.y;
if (self->stunned_timer > 0) {
self->stunned_timer--;
return 1;
}
std::vector<fopAc_ac_c*> targets;
fopAcM_Search(collect_targets_cb, &targets);
fopAc_ac_c* locked_actor = dComIfGp_getAttention()->LockonTarget(0);
if (locked_actor && locked_actor != link && fopAcM_GetGroup(locked_actor) == fopAc_ENEMY_e) {
fopEn_enemy_c* locked_enemy = static_cast<fopEn_enemy_c*>(locked_actor);
if (!locked_enemy->checkDeadFlg() && std::find(targets.begin(), targets.end(), locked_actor) == targets.end()) {
targets.push_back(locked_actor);
}
}
std::sort(targets.begin(), targets.end(), [link](fopAc_ac_c* a, fopAc_ac_c* b) {
return fopAcM_searchActorDistanceXZ(link, a) < fopAcM_searchActorDistanceXZ(link, b);
});
int unlocked_skills = get_unlocked_hidden_skills_count();
int exact_player_damage = get_link_exact_sword_damage();
bool is_slashing = (self->attack_timer > CLONE_ATTACK_COOLDOWN - 14);
if (!targets.empty()) {
fopAc_ac_c* target = targets[self->slot_index % targets.size()];
float dx = target->current.pos.x - self->current.pos.x;
float dz = target->current.pos.z - self->current.pos.z;
float dist = std::sqrt(dx * dx + dz * dz);
self->shape_angle.y = cM_atan2s(dx, dz);
self->current.angle.y = self->shape_angle.y;
if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
float dist_to_link = fopAcM_searchActorDistanceXZ(link, target);
if (dist < dist_to_link) {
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
if (self->attack_timer == CLONE_ATTACK_COOLDOWN - 6 && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
if (!enemy->checkDeadFlg()) {
if (self->current_move == MOVE_SHIELD_BASH) {
enemy->onDownFlg();
enemy->speedF = -24.0f;
enemy->speed.y = 14.0f;
link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
} else {
if (enemy->health > 0) {
enemy->health = std::max(0, enemy->health - exact_player_damage);
}
enemy->speedF = -16.0f;
enemy->speed.y = 10.0f;
link->seStartSystem(Z2SE_HIT_SWORD);
if (enemy->health == 0) enemy->onDownFlg();
}
}
}
if (self->attack_timer == 0 && !self->is_guarding && self->stunned_timer == 0) {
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
self->shape_angle.y = cM_atan2s(dx, dz);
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
auto* self = static_cast<DarkCloneActor*>(ptr);
// Usa o DrawBuffer 1 (lista translúcida/efeitos) com prioridade 0x7F (último item do frame),
// garantindo que o Link e todos os personagens 3D sejam desenhados ANTES dos clones
j3dSys.getDrawBuffer(1)->entryImm(&self->render_packet, 0x7F);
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
ActorSpawnParams params{};
params.parameters = static_cast<uint32_t>(slot);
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
std::memcpy(const_cast<char*>(desc.name), "DkClone", 8);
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
mods::log::error("Falha ao registrar DarkCloneActor no ActorService");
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
