#include "mods/service.hpp"
#include "mods/svc/actor.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"
#include "mods/svc/resource.h"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphLoader/J3DModelLoader.h"
#include "d/actor/d_a_alink.h"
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
#include <vector>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(ActorService, svc_actor);
IMPORT_SERVICE(ResourceService, svc_resource);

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

struct DarkCloneActor : public fopAc_ac_c {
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
    Mtx actor_mtx;

    J3DModel* body_mdl;
    J3DModel* head_mdl;
    J3DModel* face_mdl;
    J3DModel* hand_mdl;
    J3DModel* sword_mdl;
    J3DModel* sheath_mdl;
    J3DModel* shield_mdl;
};

static ProfileName g_clone_profile = 0;
static ActorHandle g_clone_actor_handle = 0;
static ActorId g_clone_ids[MAX_CLONES] = {0};
static daAlink_c* g_last_link_instance = nullptr;
static bool g_c_left_was_pressed = false;

static J3DModelData* g_dark_body_data = nullptr;
static J3DModelData* g_dark_head_data = nullptr;
static J3DModelData* g_dark_face_data = nullptr;
static J3DModelData* g_dark_hand_data = nullptr;
static bool g_dark_models_probed = false;

DEFINE_HOOK(&daAlink_c::execute, LinkExecute);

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

static J3DModelData* load_bmd_from_mod_res(const char* name_a, const char* name_b) {
    if (!svc_resource) return nullptr;
    const char* chosen = nullptr;
    if (svc_resource->file_exists(mod_ctx, name_a)) {
        chosen = name_a;
    } else if (svc_resource->file_exists(mod_ctx, name_b)) {
        chosen = name_b;
    } else {
        return nullptr;
    }

    ResourceBuffer buf = RESOURCE_BUFFER_INIT;
    if (svc_resource->load(mod_ctx, chosen, &buf) != MOD_OK || !buf.data || buf.size == 0) {
        return nullptr;
    }

    u8* raw = new u8[buf.size + 64];
    uintptr_t addr = reinterpret_cast<uintptr_t>(raw);
    void* aligned_copy = reinterpret_cast<void*>((addr + 31) & ~static_cast<uintptr_t>(31));
    std::memcpy(aligned_copy, buf.data, buf.size);
    svc_resource->free(mod_ctx, &buf);

    J3DModelData* model_data = J3DModelLoaderDataBase::load(aligned_copy, 0x240000);
    if (!model_data) {
        model_data = J3DModelLoaderDataBase::load(aligned_copy, 0x04000000);
    }
    return model_data;
}

static void ensure_dark_link_res_loaded() {
    if (g_dark_models_probed) return;
    g_dark_models_probed = true;

    g_dark_body_data = load_bmd_from_mod_res("dark_body.bmd", "resdark_body.bmd");
    g_dark_head_data = load_bmd_from_mod_res("dark_head.bmd", "resdark_head.bmd");
    g_dark_face_data = load_bmd_from_mod_res("dark_face.bmd", "resdark_face.bmd");
    g_dark_hand_data = load_bmd_from_mod_res("dark_hand.bmd", "resdark_hand.bmd");
}

static int clone_solid_heap_cb(fopAc_ac_c* base_actor) {
    auto* self = static_cast<DarkCloneActor*>(base_actor);
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link) return 0;

    J3DModelData* body_src = g_dark_body_data ? g_dark_body_data : (link->mpLinkModel ? link->mpLinkModel->getModelData() : nullptr);
    J3DModelData* head_src = g_dark_head_data ? g_dark_head_data : (link->mpHeadModel ? link->mpHeadModel->getModelData() : nullptr);

    if (body_src) self->body_mdl = mDoExt_J3DModel__create(body_src, 0x80000, 0x11000084);
    if (head_src) self->head_mdl = mDoExt_J3DModel__create(head_src, 0x80000, 0x11000084);
    if (g_dark_face_data) self->face_mdl = mDoExt_J3DModel__create(g_dark_face_data, 0x80000, 0x11000084);
    if (g_dark_hand_data) self->hand_mdl = mDoExt_J3DModel__create(g_dark_hand_data, 0x80000, 0x11000084);

    if (link->mSwordModel && link->mSwordModel->getModelData()) {
        self->sword_mdl = mDoExt_J3DModel__create(link->mSwordModel->getModelData(), 0x80000, 0x11000084);
    }
    if (link->mSheathModel && link->mSheathModel->getModelData()) {
        self->sheath_mdl = mDoExt_J3DModel__create(link->mSheathModel->getModelData(), 0x80000, 0x11000084);
    }
    if (link->mShieldModel && link->mShieldModel->getModelData()) {
        self->shield_mdl = mDoExt_J3DModel__create(link->mShieldModel->getModelData(), 0x80000, 0x11000084);
    }

    return 1;
}

static int clone_actor_create(void* ptr) {
    auto* self = static_cast<DarkCloneActor*>(ptr);
    fopAcM_ct(self, DarkCloneActor);

    ensure_dark_link_res_loaded();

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

    self->body_mdl = nullptr;
    self->head_mdl = nullptr;
    self->face_mdl = nullptr;
    self->hand_mdl = nullptr;
    self->sword_mdl = nullptr;
    self->sheath_mdl = nullptr;
    self->shield_mdl = nullptr;

    if (!fopAcM_entrySolidHeap(self, clone_solid_heap_cb, 0x180000)) {
        return cPhs_ERROR_e;
    }

    fopAcM_OffStatus(self, fopAcStts_CULL_e | fopAcStts_UNK_0x4000_e);
    fopAcM_setCullSizeBox(self, -500.0f, -200.0f, -500.0f, 500.0f, 500.0f, 500.0f);
    fopAcM_setCullSizeFar(self, 50.0f);

    mDoMtx_stack_c::transS(self->current.pos.x, self->current.pos.y, self->current.pos.z);
    mDoMtx_stack_c::YrotM(self->shape_angle.y);
    MTXCopy(mDoMtx_stack_c::get(), self->actor_mtx);
    fopAcM_SetMtx(self, self->actor_mtx);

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

static bool is_c_left_pressed() {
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

    if (fopAcM_GetName(actor) == fpcNm_ALINK_e) {
        list->push_back(actor);
    }

    return nullptr;
}
static int clone_actor_execute(void* ptr) {
    auto* self = static_cast<DarkCloneActor*>(ptr);
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || link != g_last_link_instance || self->hp <= 0) {
        if (self->slot_index >= 0 && self->slot_index < MAX_CLONES) {
            g_clone_ids[self->slot_index] = 0;
        }
        fopAcM_delete(self);
        return 1;
    }

    fopAcM_OffStatus(self, fopAcStts_CULL_e | fopAcStts_UNK_0x4000_e);

    self->anim_tick++;
    if (self->attack_timer > 0)  self->attack_timer--;
    if (self->roll_timer > 0)    self->roll_timer--;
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
        self->eyePos = self->current.pos;
        self->attention_info.position = self->current.pos;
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
                self->current.pos.x += (dx / dist) * (CLONE_RUN_SPEED * 0.45f);
                self->current.pos.z += (dz / dist) * (CLONE_RUN_SPEED * 0.45f);
            }

            if (self->attack_timer > 0 && !self->is_guarding && (std::rand() % 100) < 20) {
                self->is_guarding = true;
                self->guard_timer = CLONE_GUARD_DURATION;
            }

            if (dist < 145.0f && self->hurt_cooldown == 0 && self->roll_timer == 0) {
                float nx = (dist > 1.0f) ? (dx / dist) : cM_ssin(self->shape_angle.y);
                float nz = (dist > 1.0f) ? (dz / dist) : cM_scos(self->shape_angle.y);

                if (self->is_guarding && dComIfGs_getSelectEquipShield() != dItemNo_NONE_e) {
                    link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
                    self->hurt_cooldown = 32;
                    self->current.pos.x -= nx * 22.0f;
                    self->current.pos.z -= nz * 22.0f;
                } else {
                    self->hp -= 4;
                    self->hurt_cooldown = 38;
                    self->current.pos.x -= nx * 42.0f;
                    self->current.pos.z -= nz * 42.0f;
                    link->seStartSystem(Z2SE_AL_DAMAGE_NORMAL);

                    if ((std::rand() % 100) < 25) {
                        self->stunned_timer = CLONE_STUN_DURATION;
                        self->is_guarding = false;
                        link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
                    }
                }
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

    self->home.pos = self->current.pos;
    self->eyePos = self->current.pos;
    self->attention_info.position = self->current.pos;
    return 1;
}

static void draw_skinned_piece(J3DModel* mdl, MtxP mtx, dKy_tevstr_c* tev) {
    if (!mdl) return;
    mdl->setBaseTRMtx(mtx);
    mdl->calc();
    g_env_light.setLightTevColorType_MAJI(mdl, tev);
    mDoExt_modelUpdateDL(mdl);
}

static int clone_actor_draw(void* ptr) {
    auto* self = static_cast<DarkCloneActor*>(ptr);
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || link != g_last_link_instance || self->hp <= 0) return 1;

    bool is_hurt_flash = (self->hurt_cooldown > 18);
    if (is_hurt_flash && (self->hurt_cooldown % 2 == 0)) {
        return 1;
    }

    g_env_light.settingTevStruct(0, &self->current.pos, &self->tevStr);

    s16 render_angle = self->shape_angle.y;
    s16 wobble_z = 0;
    s16 pitch_x = 0;
    float y_offset = 0.0f;
    float forward_lunge = 0.0f;
    bool is_slashing = (self->attack_timer > CLONE_ATTACK_COOLDOWN - 14);
    float slash_progress = 0.0f;

    if (is_slashing) {
        slash_progress = (float)(CLONE_ATTACK_COOLDOWN - self->attack_timer) / 14.0f;
    }

    if (is_hurt_flash) {
        float hurt_prog = (float)(38 - self->hurt_cooldown) / 20.0f;
        pitch_x = -4500;
        wobble_z = 2600;
        y_offset = 24.0f * std::sin(std::min(1.0f, hurt_prog) * 3.14159f);
        forward_lunge = -35.0f;
    } else if (self->stunned_timer > 0) {
        wobble_z = (s16)(std::sin(self->anim_tick * 0.65f) * 3200.0f);
        render_angle += (s16)(std::cos(self->anim_tick * 0.45f) * 2200.0f);
    } else if (self->roll_timer > 0) {
        float progress = 1.0f - ((float)self->roll_timer / (float)CLONE_ROLL_DURATION);
        y_offset = 22.0f * std::sin(progress * 3.14159f);
        render_angle += (s16)(progress * 65535.0f);
    } else if (is_slashing) {
        forward_lunge = 35.0f * std::sin(slash_progress * 3.14159f);
        if (self->current_move == MOVE_GREAT_SPIN) {
            render_angle += (s16)(slash_progress * 65535.0f);
        } else if (self->current_move == MOVE_HELM_SPLITTER) {
            y_offset = 55.0f * std::sin(slash_progress * 3.14159f);
        }
    } else if (self->is_moving) {
        y_offset = std::abs(std::sin(self->anim_tick * 0.35f)) * 9.0f;
    }

    float rx = self->current.pos.x + forward_lunge * cM_ssin(self->shape_angle.y);
    float rz = self->current.pos.z + forward_lunge * cM_scos(self->shape_angle.y);

    mDoMtx_stack_c::transS(rx, self->current.pos.y + y_offset, rz);
    mDoMtx_stack_c::YrotM(render_angle);
    if (pitch_x != 0) mDoMtx_stack_c::XrotM(pitch_x);
if (wobble_z != 0) mDoMtx_stack_c::ZrotM(wobble_z);
MTXCopy(mDoMtx_stack_c::get(), self->actor_mtx);
draw_skinned_piece(self->body_mdl, self->actor_mtx, &self->tevStr);
draw_skinned_piece(self->face_mdl, self->actor_mtx, &self->tevStr);
draw_skinned_piece(self->hand_mdl, self->actor_mtx, &self->tevStr);
if (self->head_mdl) {
mDoMtx_stack_c::copy(self->actor_mtx);
if (!g_dark_head_data) {
mDoMtx_stack_c::transM(0.0f, 118.0f, 0.0f);
}
draw_skinned_piece(self->head_mdl, mDoMtx_stack_c::get(), &self->tevStr);
}
if (self->sword_mdl) {
mDoMtx_stack_c::copy(self->actor_mtx);
if (is_slashing && self->current_move != MOVE_SHIELD_BASH) {
s16 swing_yaw = (s16)((0.5f - slash_progress) * 24000.0f);
mDoMtx_stack_c::YrotM(swing_yaw);
mDoMtx_stack_c::transM(-10.0f, 75.0f, 55.0f);
mDoMtx_stack_c::XrotM(0x4000);
} else {
mDoMtx_stack_c::transM(-28.0f, 75.0f, 35.0f);
}
self->sword_mdl->setBaseTRMtx(mDoMtx_stack_c::get());
g_env_light.setLightTevColorType_MAJI(self->sword_mdl, &self->tevStr);
mDoExt_modelUpdateDL(self->sword_mdl);
}
if (self->sheath_mdl) {
mDoMtx_stack_c::copy(self->actor_mtx);
mDoMtx_stack_c::transM(0.0f, 95.0f, -18.0f);
self->sheath_mdl->setBaseTRMtx(mDoMtx_stack_c::get());
g_env_light.setLightTevColorType_MAJI(self->sheath_mdl, &self->tevStr);
mDoExt_modelUpdateDL(self->sheath_mdl);
}
if (self->shield_mdl) {
mDoMtx_stack_c::copy(self->actor_mtx);
if (is_slashing && self->current_move == MOVE_SHIELD_BASH) {
mDoMtx_stack_c::transM(0.0f, 85.0f, 65.0f);
mDoMtx_stack_c::XrotM(-0x1800);
} else if (self->is_guarding) {
mDoMtx_stack_c::transM(0.0f, 85.0f, 44.0f);
} else {
mDoMtx_stack_c::transM(28.0f, 80.0f, 25.0f);
}
self->shield_mdl->setBaseTRMtx(mDoMtx_stack_c::get());
g_env_light.setLightTevColorType_MAJI(self->shield_mdl, &self->tevStr);
mDoExt_modelUpdateDL(self->shield_mdl);
}
return 1;
}
static void on_link_execute_post(ModContext*, void*, void*, void*) {
daAlink_c* link = daAlink_getAlinkActorClass();
if (!link || link != g_last_link_instance) return;
int exact_player_damage = get_link_exact_sword_damage();
for (int i = 0; i < MAX_CLONES; ++i) {
if (g_clone_ids[i] == 0) continue;
auto* clone = static_cast<DarkCloneActor*>(fopAcM_SearchByID(g_clone_ids[i]));
if (!clone || clone->hp <= 0 || clone->stunned_timer > 0) continue;
if (clone->attack_timer == CLONE_ATTACK_COOLDOWN - 6 && clone->current_move != MOVE_SHIELD_BASH) {
float nx = cM_ssin(clone->shape_angle.y);
float nz = cM_scos(clone->shape_angle.y);
cXyz start_pos = clone->current.pos;
start_pos.y += 65.0f;
cXyz end_pos = start_pos;
end_pos.x += 165.0f * nx;
end_pos.z += 165.0f * nz;
link->mAtCps[0].OnAtSPrmBit(1);
link->mAtCps[0].SetAtAtp(exact_player_damage);
link->mAtCps[0].SetAtType(daAlink_c::getSwordAtType());
link->mAtCps[0].SetAtSpl(dCcG_At_Spl_UNK_0);
link->mAtCps[0].SetR(75.0f);
link->mAtCps[0].SetStartEnd(start_pos, end_pos);
dComIfG_Ccsp()->Set(&link->mAtCps[0]);
break;
}
}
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
ActorSpawnParams params{};
params.parameters = static_cast<uint32_t>(slot);
params.argument = 0;
params.room_num = fopAcM_GetRoomNo(link);
params.position.x = link->current.pos.x + (side_sign * side_dist * cM_ssin(side_angle)) + (back_dist * cM_ssin(link->shape_angle.y));
params.position.y = link->current.pos.y;
params.position.z = link->current.pos.z + (side_sign * side_dist * cM_scos(side_angle)) + (back_dist * cM_scos(link->shape_angle.y));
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
if (mods::hook::add_post(LinkExecute::entry, on_link_execute_post) != MOD_OK) {
mods::log::error("Falha ao registrar hook post em daAlink_c::execute");
return MOD_ERROR;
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
bool pressed_now = is_c_left_pressed();
if (pressed_now && !g_c_left_was_pressed) {
spawn_real_clone_actor(link);
}
g_c_left_was_pressed = pressed_now;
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
