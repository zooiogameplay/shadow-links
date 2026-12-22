#include "mods/service.hpp"
#include "mods/svc/actor.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_e_dn.h"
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
    ActorId visual_dn_id;
};

static ProfileName g_clone_profile = 0;
static ActorHandle g_clone_actor_handle = 0;
static ActorId g_clone_ids[ MAX_CLONES ] = {0};
static daAlink_c* g_last_link_instance = nullptr;
static bool g_c_left_was_pressed = false;

static void clear_all_active_clones() {
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clone_ids[ i ] != 0) {
            fopAc_ac_c* existing = fopAcM_SearchByID(g_clone_ids[ i ]);
            if (existing) {
                auto* clone = static_cast<DarkCloneActor*>(existing);
                if (svc_actor && clone->visual_dn_id != 0) {
                    svc_actor->delete_actor(mod_ctx, clone->visual_dn_id);
                    clone->visual_dn_id = 0;
                }
                fopAcM_delete(existing);
            }
            g_clone_ids[ i ] = 0;
        }
    }
}

static int clone_actor_create(void* ptr) {
    auto* self = static_cast<DarkCloneActor*>(ptr);
    fopAcM_ct(self, DarkCloneActor);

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
    self->visual_dn_id = 0;

    fopAcM_OffStatus(self, fopAcStts_CULL_e | fopAcStts_UNK_0x4000_e);
    fopAcM_setCullSizeBox(self, -500.0f, -200.0f, -500.0f, 500.0f, 500.0f, 500.0f);
    fopAcM_setCullSizeFar(self, 10000.0f);

    if (svc_actor) {
        ActorSpawnParams dn_params{};
        dn_params.parameters = 0xFFFFFF00;
        dn_params.argument = 0;
        dn_params.room_num = fopAcM_GetRoomNo(self);
        dn_params.position.x = self->current.pos.x;
        dn_params.position.y = self->current.pos.y;
        dn_params.position.z = self->current.pos.z;
        dn_params.angle.x = 0;
        dn_params.angle.y = self->shape_angle.y;
        dn_params.angle.z = 0;
        dn_params.scale.x = 0.85f;
        dn_params.scale.y = 0.85f;
        dn_params.scale.z = 0.85f;
        svc_actor->create_actor(mod_ctx, fpcNm_E_DN_e, &dn_params, &self->visual_dn_id);
    }

    return cPhs_COMPLEATE_e;
}

static int clone_actor_is_delete(void*) {
    return 1;
}

static int clone_actor_delete(void* ptr) {
    auto* self = static_cast<DarkCloneActor*>(ptr);
    if (svc_actor && self->visual_dn_id != 0) {
        svc_actor->delete_actor(mod_ctx, self->visual_dn_id);
        self->visual_dn_id = 0;
    }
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

    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clone_ids[ i ] == 0) continue;
        auto* c = static_cast<DarkCloneActor*>(fopAcM_SearchByID(g_clone_ids[ i ]));
        if (c && c->visual_dn_id != 0 && fopAcM_SearchByID(c->visual_dn_id) == actor) {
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

    if (fopAcM_GetName(actor) == fpcNm_ALINK_e) {
        list->push_back(actor);
    }

    return nullptr;
}
static void sync_warrior_visual_body(DarkCloneActor* self) {
    if (self->visual_dn_id == 0) return;

    fopAc_ac_c* raw_vis = fopAcM_SearchByID(self->visual_dn_id);
    if (!raw_vis) {
        self->visual_dn_id = 0;
        return;
    }

    auto* dn = reinterpret_cast<e_dn_class*>(raw_vis);

    fopAcM_SetGroup(&dn->actor, fopAc_ACTOR_e);
    dn->actor.attention_info.flags = 0;
    dn->stts.Init(0, 0, &dn->actor);
    for (int j = 0; j < 3; ++j) {
        dn->cc_sph[ j ].OffAtSetBit();
        dn->cc_sph[ j ].OffTgSetBit();
        dn->cc_sph[ j ].OffCoSetBit();
    }
    dn->at_sph.OffAtSetBit();
    dn->at_sph.OffTgSetBit();
    dn->at_sph.OffCoSetBit();
    dn->tate_sph.OffAtSetBit();
    dn->tate_sph.OffTgSetBit();
    dn->tate_sph.OffCoSetBit();

    s16 render_angle = self->shape_angle.y;
    s16 pitch_x = 0;
    s16 wobble_z = 0;
    float y_offset = 0.0f;
    float forward_lunge = 0.0f;
    bool is_hurt_flash = (self->hurt_cooldown > 18);
    bool is_slashing = (self->attack_timer > CLONE_ATTACK_COOLDOWN - 14);
    float slash_progress = is_slashing ? ((float)(CLONE_ATTACK_COOLDOWN - self->attack_timer) / 14.0f) : 0.0f;

    dn->guard_flag = (self->is_guarding || (is_slashing && self->current_move == MOVE_SHIELD_BASH)) ? 1 : 0;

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
        y_offset = 22.0f * std::sin(progress * 3.14159f);
        render_angle += (s16)(progress * 65535.0f);
    } else if (is_slashing) {
        forward_lunge = 38.0f * std::sin(slash_progress * 3.14159f);
        if (self->current_move == MOVE_GREAT_SPIN) {
            render_angle += (s16)(slash_progress * 65535.0f);
        } else if (self->current_move == MOVE_HELM_SPLITTER) {
            y_offset = 55.0f * std::sin(slash_progress * 3.14159f);
        }
    }

    cXyz synced_pos;
    synced_pos.x = self->current.pos.x + forward_lunge * cM_ssin(self->shape_angle.y);
    synced_pos.y = self->current.pos.y + y_offset;
    synced_pos.z = self->current.pos.z + forward_lunge * cM_scos(self->shape_angle.y);

    dn->actor.current.pos = synced_pos;
    dn->actor.home.pos = synced_pos;
    dn->actor.old.pos = synced_pos;
    dn->actor.eyePos = synced_pos;
    dn->actor.shape_angle.x = pitch_x;
    dn->actor.shape_angle.y = render_angle;
    dn->actor.shape_angle.z = wobble_z;
    dn->actor.current.angle.y = render_angle;
    dn->actor.health = 9999;
    dn->invulnerability_timer = 10;
    dn->actor.scale.x = 0.85f;
    dn->actor.scale.y = 0.85f;
    dn->actor.scale.z = 0.85f;

    // Cor preta de sombra + brilho vermelho nos olhos
    dn->actor.tevStr.AmbCol.r = 8;
    dn->actor.tevStr.AmbCol.g = 8;
    dn->actor.tevStr.AmbCol.b = 12;
    dn->actor.tevStr.TevColor.r = -95;
    dn->actor.tevStr.TevColor.g = -95;
    dn->actor.tevStr.TevColor.b = -85;

    if (self->anim_tick % 2 == 0) {
        float fwd_x = cM_ssin(render_angle);
        float fwd_z = cM_scos(render_angle);
        float right_x = cM_scos(render_angle);
        float right_z = -cM_ssin(render_angle);

        cXyz left_eye;
        left_eye.x = synced_pos.x + fwd_x * 22.0f - right_x * 5.0f;
        left_eye.y = synced_pos.y + 125.0f;
        left_eye.z = synced_pos.z + fwd_z * 22.0f - right_z * 5.0f;

        cXyz right_eye;
        right_eye.x = synced_pos.x + fwd_x * 22.0f + right_x * 5.0f;
        right_eye.y = synced_pos.y + 125.0f;
        right_eye.z = synced_pos.z + fwd_z * 22.0f + right_z * 5.0f;

        csXyz eye_ang(0, render_angle, 0);
        cXyz eye_scale(0.18f, 0.18f, 0.18f);
        dComIfGp_particle_set(0x0024, &left_eye, &eye_ang, &eye_scale);
        dComIfGp_particle_set(0x0024, &right_eye, &eye_ang, &eye_scale);
    }

    fopAcM_OffStatus(&dn->actor, fopAcStts_CULL_e | fopAcStts_UNK_0x4000_e);
    fopAcM_setCullSizeFar(&dn->actor, 10000.0f);
}

static int clone_actor_execute(void* ptr) {
    auto* self = static_cast<DarkCloneActor*>(ptr);
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || link != g_last_link_instance || fopAcM_GetRoomNo(link) != fopAcM_GetRoomNo(self) || self->hp <= 0) {
        if (self->slot_index >= 0 && self->slot_index < MAX_CLONES) {
            g_clone_ids[ self->slot_index ] = 0;
        }
        if (svc_actor && self->visual_dn_id != 0) {
            svc_actor->delete_actor(mod_ctx, self->visual_dn_id);
            self->visual_dn_id = 0;
        }
        fopAcM_delete(self);
        return 1;
    }

    fopAcM_OffStatus(self, fopAcStts_CULL_e | fopAcStts_UNK_0x4000_e);
    fopAcM_setCullSizeFar(self, 10000.0f);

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
        sync_warrior_visual_body(self);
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
        fopAc_ac_c* target = targets[ self->slot_index % targets.size() ];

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
sync_warrior_visual_body(self);
return 1;
}
static int clone_actor_draw(void*) {
return 1;
}
static void spawn_real_clone_actor(daAlink_c* link) {
if (!svc_actor || g_clone_profile == 0) return;
int slot = -1;
for (int i = 0; i < MAX_CLONES; ++i) {
if (g_clone_ids[ i ] == 0 || fopAcM_SearchByID(g_clone_ids[ i ]) == nullptr) {
g_clone_ids[ i ] = 0;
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
g_clone_ids[ slot ] = new_id;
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
