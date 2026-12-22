#include "mods/service.hpp"
#include "mods/svc/actor.h"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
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
#include <cstdlib>
#include <cstring>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(ActorService, svc_actor);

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
static constexpr int CLONE_ATTACK_COOLDOWN = 28;
static constexpr int CLONE_ROLL_DURATION = 16;
static constexpr int CLONE_GUARD_DURATION = 22;
static constexpr int CLONE_STUN_DURATION = 40;

enum CloneMoveType {
    MOVE_BASIC_SLASH = 0,
    MOVE_SHIELD_BASH,
    MOVE_HELM_SPLITTER,
    MOVE_MORTAL_DRAW,
    MOVE_GREAT_SPIN
};

struct TargetList {
    fopAc_ac_c* items[MAX_TARGETS];
    int count;
};

struct DarkCloneActor : public fopAc_ac_c {
    dCcD_Stts cc_stts;
    dCcD_Sph at_sph;
    dCcD_Sph tg_sph;
    J3DModel* body_model;
    J3DModel* hat_model;
    J3DModel* sword_model;
    J3DModel* shield_model;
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

static int clone_actor_create_heap(fopAc_ac_c* actor_ptr) {
    DarkCloneActor* self = (DarkCloneActor*)actor_ptr;
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || !link->mpLinkModel) return 0;

    J3DModelData* body_data = link->mpLinkModel->getModelData();
    if (!body_data) return 0;

    // Cria instâncias J3DModel usando DisplayList compartilhada (0x80000) — NÃO chamamos calc() nelas!
    self->body_model = mDoExt_J3DModel__create(body_data, 0x80000, 0x11000284);
    if (!self->body_model) return 0;

    if (link->mpLinkHatModel && link->mpLinkHatModel->getModelData()) {
        self->hat_model = mDoExt_J3DModel__create(link->mpLinkHatModel->getModelData(), 0x80000, 0x11000084);
    }

    if (link->mpSwMModel && link->mpSwMModel->getModelData()) {
        self->sword_model = mDoExt_J3DModel__create(link->mpSwMModel->getModelData(), 0x80000, 0x11000084);
    }

    if (link->mpShHModel && link->mpShHModel->getModelData()) {
        self->shield_model = mDoExt_J3DModel__create(link->mpShHModel->getModelData(), 0x80000, 0x11000084);
    }

    return 1;
}

static int clone_actor_create(void* ptr) {
    DarkCloneActor* self = (DarkCloneActor*)ptr;
    fopAcM_ct(self, DarkCloneActor);

    self->body_model = nullptr;
    self->hat_model = nullptr;
    self->sword_model = nullptr;
    self->shield_model = nullptr;

    if (!fopAcM_entrySolidHeap(self, clone_actor_create_heap, 0x60000)) {
        mods::log::error("DkClone: Falha ao alocar SolidHeap para os modelos do Link");
        return cPhs_ERROR_e;
    }

    self->slot_index = (int)(fopAcM_GetParam(self) & 0xFF);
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

    self->current.pos.y = resolve_ground_height(self->current.pos, self->current.pos.y);

    self->cc_stts.Init(100, 0xFF, self);
    self->at_sph.Set(s_at_sph_src);
    self->at_sph.SetStts(&self->cc_stts);
    self->tg_sph.Set(s_tg_sph_src);
    self->tg_sph.SetStts(&self->cc_stts);

    fopAcM_SetMtx(self, self->body_model->getBaseTRMtx());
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

// Copia as matrizes de ossos já calculadas do modelo real do Link para o clone na sua posição/ângulo
static void sync_cloned_skeleton(J3DModel* dst_model, J3DModel* src_model, MtxP delta_mtx) {
    if (!dst_model || !src_model) return;
    J3DModelData* model_data = dst_model->getModelData();
    if (!model_data) return;

    Mtx base_mtx;
    cMtx_concat(delta_mtx, src_model->getBaseTRMtx(), base_mtx);
    dst_model->setBaseTRMtx(base_mtx);

    u16 joint_num = model_data->getJointNum();
    for (u16 j = 0; j < joint_num; ++j) {
        cMtx_concat(delta_mtx, src_model->getAnmMtx(j), dst_model->getAnmMtx(j));
    }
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
    fopAc_ac_c* actor = (fopAc_ac_c*)actor_ptr;
    if (!actor) return nullptr;

    daAlink_c* local_link = daAlink_getAlinkActorClass();
    if (!local_link || actor == local_link) return nullptr;

    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clone_ids[i] != 0 && fopAcM_SearchByID(g_clone_ids[i]) == actor) {
            return nullptr;
        }
    }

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

    if (self->stunned_timer > 0) {
        self->stunned_timer--;
        self->current.pos.y = resolve_ground_height(self->current.pos, link->current.pos.y);
        return 1;
    }

    TargetList targets{};
    targets.count = 0;
    fopAcM_Search(collect_targets_cb, &targets);

    fopAc_ac_c* locked_actor = dComIfGp_getAttention()->LockonTarget(0);
if (locked_actor && locked_actor != link && fopAcM_GetGroup(locked_actor) == fopAc_ENEMY_e) {
fopEn_enemy_c* locked_enemy = (fopEn_enemy_c*)locked_actor;
if (!locked_enemy->checkDeadFlg() && targets.count < MAX_TARGETS) {
bool already = false;
for (int i = 0; i < targets.count; ++i) {
if (targets.items[i] == locked_actor) {
already = true;
break;
}
}
if (!already) {
targets.items[targets.count++] = locked_actor;
}
}
}
if (targets.count > 1) {
std::sort(targets.items, targets.items + targets.count, [link](fopAc_ac_c* a, fopAc_ac_c* b) {
return fopAcM_searchActorDistanceXZ(link, a) < fopAcM_searchActorDistanceXZ(link, b);
});
}
int unlocked_skills = get_unlocked_hidden_skills_count();
int exact_player_damage = get_link_exact_sword_damage();
bool is_slashing = (self->attack_timer > CLONE_ATTACK_COOLDOWN - 16);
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
if (self->attack_timer == CLONE_ATTACK_COOLDOWN - 7 && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = (fopEn_enemy_c*)target;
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
daAlink_c* link = daAlink_getAlinkActorClass();
if (!self->body_model || !link || !link->mpLinkModel) return 1;
J3DModel* src_body = link->mpLinkModel->getModel();
if (!src_body) return 1;
// Calcula a matriz de transformação: (Mundo do Clone) * inversa(Mundo do Link)
Mtx inv_link_mtx;
mDoMtx_stack_c::transS(link->current.pos.x, link->current.pos.y, link->current.pos.z);
mDoMtx_stack_c::YrotM(link->shape_angle.y);
cMtx_inverse(mDoMtx_stack_c::get(), inv_link_mtx);
s16 render_angle = self->shape_angle.y;
s16 pitch_x = 0;
float y_offset = 0.0f;
float forward_lunge = 0.0f;
bool is_slashing = (self->attack_timer > CLONE_ATTACK_COOLDOWN - 16);
float slash_t = is_slashing ? ((float)(CLONE_ATTACK_COOLDOWN - self->attack_timer) / 16.0f) : 0.0f;
if (self->roll_timer > 0) {
float progress = 1.0f - ((float)self->roll_timer / (float)CLONE_ROLL_DURATION);
y_offset = 24.0f * std::sin(progress * 3.14159f);
pitch_x = (s16)(progress * 65535.0f);
} else if (is_slashing) {
forward_lunge = 40.0f * std::sin(slash_t * 3.14159f);
if (self->current_move == MOVE_GREAT_SPIN) {
render_angle += (s16)(slash_t * 65535.0f);
} else if (self->current_move == MOVE_HELM_SPLITTER) {
y_offset = 60.0f * std::sin(slash_t * 3.14159f);
pitch_x = (s16)(slash_t * 65535.0f);
} else {
render_angle += (s16)(std::sin(slash_t * 3.14159f) * 8500.0f);
}
}
cXyz clone_pos{
self->current.pos.x + forward_lunge * cM_ssin(self->shape_angle.y),
self->current.pos.y + y_offset,
self->current.pos.z + forward_lunge * cM_scos(self->shape_angle.y)
};
mDoMtx_stack_c::transS(clone_pos.x, clone_pos.y, clone_pos.z);
mDoMtx_stack_c::ZXYrotM(pitch_x, render_angle, 0);
mDoMtx_stack_c::concat(inv_link_mtx);
Mtx delta_mtx;
cMtx_copy(mDoMtx_stack_c::get(), delta_mtx);
// Sincroniza todas as juntas do modelo real do Link sem rodar calc()
sync_cloned_skeleton(self->body_model, src_body, delta_mtx);
if (self->hat_model && link->mpLinkHatModel) {
sync_cloned_skeleton(self->hat_model, link->mpLinkHatModel, delta_mtx);
}
if (self->sword_model && link->mpSwMModel) {
sync_cloned_skeleton(self->sword_model, link->mpSwMModel, delta_mtx);
}
if (self->shield_model && link->mpShHModel) {
sync_cloned_skeleton(self->shield_model, link->mpShHModel, delta_mtx);
}
// Aplica a coloração escura do Dark Link apenas no tevStr exclusivo deste clone
g_env_light.settingTevStruct(0, &self->current.pos, &self->tevStr);
self->tevStr.AmbCol.r = 10;
self->tevStr.AmbCol.g = 10;
self->tevStr.AmbCol.b = 16;
self->tevStr.TevColor.r = -92;
self->tevStr.TevColor.g = -92;
self->tevStr.TevColor.b = -80;
dComIfGd_setList();
g_env_light.setLightTevColorType_MAJI(self->body_model, &self->tevStr);
mDoExt_modelEntryDL(self->body_model);
if (self->hat_model && link->mpLinkHatModel) {
g_env_light.setLightTevColorType_MAJI(self->hat_model, &self->tevStr);
mDoExt_modelEntryDL(self->hat_model);
}
if (self->sword_model && link->mpSwMModel) {
g_env_light.setLightTevColorType_MAJI(self->sword_model, &self->tevStr);
mDoExt_modelEntryDL(self->sword_model);
}
if (self->shield_model && link->mpShHModel) {
g_env_light.setLightTevColorType_MAJI(self->shield_model, &self->tevStr);
mDoExt_modelEntryDL(self->shield_model);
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
