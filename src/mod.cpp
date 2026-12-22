#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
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
#include <vector>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

static constexpr int MAX_CLONES = 7;
static constexpr int CLONE_HEARTS = 16;
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4;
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

struct ShadowClone {
    bool active;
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
    cXyz pos;
    s16 angle_y;
};

static ShadowClone g_clones[MAX_CLONES] = {};
static daAlink_c* g_last_link_instance = nullptr;
static bool g_c_left_was_pressed = false;
static bool g_is_drawing_clone = false;

DEFINE_HOOK(&daAlink_c::execute, LinkExecute);
DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

static void reset_all_clones() {
    for (int i = 0; i < MAX_CLONES; ++i) {
        g_clones[i].active = false;
        g_clones[i].hp = 0;
    }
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

static void spawn_shadow_clone(daAlink_c* link) {
    int slot = -1;
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (!g_clones[i].active) {
            slot = i;
            break;
        }
    }
    if (slot == -1) return;

    float side_sign = (slot % 2 == 0) ? 1.0f : -1.0f;
    float side_dist = 110.0f + 55.0f * (float)(slot / 2);
    float back_dist = -45.0f * (float)(slot / 2);
    s16 side_angle = link->shape_angle.y + 0x4000;

    ShadowClone& c = g_clones[slot];
    c.active = true;
    c.slot_index = slot;
    c.hp = CLONE_MAX_HP;
    c.attack_timer = 0;
    c.roll_timer = 0;
    c.roll_cooldown = 0;
    c.guard_timer = 0;
    c.hurt_cooldown = 0;
    c.stunned_timer = 0;
    c.anim_tick = 0;
    c.is_guarding = false;
    c.is_moving = false;
    c.current_move = MOVE_BASIC_SLASH;
    c.pos.x = link->current.pos.x + (side_sign * side_dist * cM_ssin(side_angle)) + (back_dist * cM_ssin(link->shape_angle.y));
    c.pos.y = link->current.pos.y;
    c.pos.z = link->current.pos.z + (side_sign * side_dist * cM_scos(side_angle)) + (back_dist * cM_scos(link->shape_angle.y));
    c.angle_y = link->shape_angle.y;

    link->seStartSystem(Z2SE_SY_CURSOR_OK);
}
static void update_all_clones(daAlink_c* link) {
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

    for (int i = 0; i < MAX_CLONES; ++i) {
        ShadowClone& c = g_clones[i];
        if (!c.active) continue;

        if (c.hp <= 0) {
            c.active = false;
            continue;
        }

        c.anim_tick++;
        if (c.attack_timer > 0)  c.attack_timer--;
        if (c.roll_timer > 0)    c.roll_timer--;
        if (c.roll_cooldown > 0) c.roll_cooldown--;
        if (c.hurt_cooldown > 0) c.hurt_cooldown--;
        if (c.guard_timer > 0) {
            c.guard_timer--;
            if (c.guard_timer == 0) c.is_guarding = false;
        }

        c.is_moving = false;
        c.pos.y = link->current.pos.y;

        if (c.stunned_timer > 0) {
            c.stunned_timer--;
            continue;
        }

        if (!targets.empty()) {
            fopAc_ac_c* target = targets[c.slot_index % targets.size()];

            float dx = target->current.pos.x - c.pos.x;
            float dz = target->current.pos.z - c.pos.z;
            float dist = std::sqrt(dx * dx + dz * dz);

            c.angle_y = cM_atan2s(dx, dz);

            if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
                fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
                float dist_to_link = fopAcM_searchActorDistanceXZ(link, target);
                if (dist < dist_to_link) {
                    enemy->attention_info.position = c.pos;
                    enemy->shape_angle.y = cM_atan2s(-dx, -dz);
                    enemy->current.angle.y = enemy->shape_angle.y;
                }
            }

            if (dist > CLONE_ATTACK_RANGE) {
                c.is_guarding = false;
                c.is_moving = true;

                if (dist > CLONE_ROLL_DIST && c.roll_timer == 0 && c.roll_cooldown == 0) {
                    c.roll_timer = CLONE_ROLL_DURATION;
                    c.roll_cooldown = 28;
                    link->seStartSystem(Z2SE_AL_V_SOTOMO_ROLL);
                }

                float current_speed = (c.roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
                c.pos.x += (dx / dist) * current_speed;
                c.pos.z += (dz / dist) * current_speed;
            } else {
                if (dist > CLONE_STOP_DIST) {
                    c.pos.x += (dx / dist) * (CLONE_RUN_SPEED * 0.45f);
                    c.pos.z += (dz / dist) * (CLONE_RUN_SPEED * 0.45f);
                }

                if (c.attack_timer > 0 && !c.is_guarding && (std::rand() % 100) < 20) {
                    c.is_guarding = true;
                    c.guard_timer = CLONE_GUARD_DURATION;
                }

                if (dist < 145.0f && c.hurt_cooldown == 0 && c.roll_timer == 0) {
                    float nx = (dist > 1.0f) ? (dx / dist) : cM_ssin(c.angle_y);
                    float nz = (dist > 1.0f) ? (dz / dist) : cM_scos(c.angle_y);

                    if (c.is_guarding && dComIfGs_getSelectEquipShield() != dItemNo_NONE_e) {
                        link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
                        c.hurt_cooldown = 32;
                        c.pos.x -= nx * 22.0f;
                        c.pos.z -= nz * 22.0f;
                    } else {
                        c.hp -= 4;
                        c.hurt_cooldown = 38;
                        c.pos.x -= nx * 42.0f;
                        c.pos.z -= nz * 42.0f;
                        link->seStartSystem(Z2SE_AL_DAMAGE_NORMAL);

                        if ((std::rand() % 100) < 25) {
                            c.stunned_timer = CLONE_STUN_DURATION;
                            c.is_guarding = false;
                            link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
                        }
                    }
                }

                if (c.attack_timer == CLONE_ATTACK_COOLDOWN - 6 && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
                    fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
                    if (!enemy->checkDeadFlg()) {
                        if (c.current_move == MOVE_SHIELD_BASH) {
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

                if (c.attack_timer == 0 && !c.is_guarding && c.stunned_timer == 0) {
                    c.current_move = choose_clone_technique(unlocked_skills);
                    link->seStartSystem(Z2SE_AL_SWORD_SWING_S);
                    c.attack_timer = CLONE_ATTACK_COOLDOWN;
                }
            }
        } else {
            c.is_guarding = false;
            float follow_dist = 110.0f + 40.0f * (float)c.slot_index;
            float dx = link->current.pos.x - c.pos.x;
            float dz = link->current.pos.z - c.pos.z;
            float dist = std::sqrt(dx * dx + dz * dz);

            c.angle_y = cM_atan2s(dx, dz);
            if (dist > follow_dist) {
                c.is_moving = true;
                if (dist > CLONE_ROLL_DIST && c.roll_timer == 0 && c.roll_cooldown == 0) {
                    c.roll_timer = CLONE_ROLL_DURATION;
                    c.roll_cooldown = 28;
                }
                float current_speed = (c.roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
                c.pos.x += (dx / dist) * current_speed;
                c.pos.z += (dz / dist) * current_speed;
            }
        }
    }
}

static void on_link_execute_post(ModContext*, void*, void*, void*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link) return;

    if (link != g_last_link_instance) {
        reset_all_clones();
        g_last_link_instance = link;
    }

    update_all_clones(link);

    int exact_player_damage = get_link_exact_sword_damage();

    for (int i = 0; i < MAX_CLONES; ++i) {
        const ShadowClone& c = g_clones[i];
        if (!c.active || c.hp <= 0 || c.stunned_timer > 0) continue;

        if (c.attack_timer == CLONE_ATTACK_COOLDOWN - 6 && c.current_move != MOVE_SHIELD_BASH) {
            float nx = cM_ssin(c.angle_y);
            float nz = cM_scos(c.angle_y);

            cXyz start_pos = c.pos;
            start_pos.y += 65.0f;
            cXyz end_pos = start_pos;
            end_pos.x += 165.0f * nx;
            end_pos.z += 165.0f * nz;

            link->mAtCps[ 0 ].OnAtSPrmBit(1);
            link->mAtCps[ 0 ].SetAtAtp(exact_player_damage);
            link->mAtCps[ 0 ].SetAtType(daAlink_c::getSwordAtType());
            link->mAtCps[ 0 ].SetAtSpl(dCcG_At_Spl_UNK_0);
            link->mAtCps[ 0 ].SetR(75.0f);
            link->mAtCps[ 0 ].SetStartEnd(start_pos, end_pos);
            dComIfG_Ccsp()->Set(&link->mAtCps[ 0 ]);
            break;
        }
    }
}

static void on_link_draw_post(ModContext*, void*, void*, void*) {
    if (g_is_drawing_clone) return;

    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || link != g_last_link_instance) return;

    // Salva todo o estado original do jogador antes de desenhar cada clone
    cXyz orig_pos = link->current.pos;
    cXyz orig_old = link->old.pos;
    cXyz orig_eye = link->eyePos;
    csXyz orig_shape_angle = link->shape_angle;
    csXyz orig_cur_angle = link->current.angle;
    dKy_tevstr_c orig_tev = link->tevStr;

    g_is_drawing_clone = true;

    for (int i = 0; i < MAX_CLONES; ++i) {
        const ShadowClone& c = g_clones[i];
        if (!c.active || c.hp <= 0) continue;

        bool is_hurt_flash = (c.hurt_cooldown > 18);
        if (is_hurt_flash && (c.hurt_cooldown % 2 == 0)) continue;

        s16 render_angle = c.angle_y;
        s16 wobble_z = 0;
        s16 pitch_x = 0;
        float y_offset = 0.0f;
        float forward_lunge = 0.0f;
        bool is_slashing = (c.attack_timer > CLONE_ATTACK_COOLDOWN - 14);
        float slash_progress = is_slashing ? ((float)(CLONE_ATTACK_COOLDOWN - c.attack_timer) / 14.0f) : 0.0f;

        if (is_hurt_flash) {
            float hurt_prog = (float)(38 - c.hurt_cooldown) / 20.0f;
            pitch_x = -4500;
            wobble_z = 2600;
            y_offset = 24.0f * std::sin(std::min(1.0f, hurt_prog) * 3.14159f);
            forward_lunge = -35.0f;
        } else if (c.stunned_timer > 0) {
            wobble_z = (s16)(std::sin(c.anim_tick * 0.65f) * 3200.0f);
            render_angle += (s16)(std::cos(c.anim_tick * 0.45f) * 2200.0f);
        } else if (c.roll_timer > 0) {
            float progress = 1.0f - ((float)c.roll_timer / (float)CLONE_ROLL_DURATION);
y_offset = 22.0f * std::sin(progress * 3.14159f);
render_angle += (s16)(progress * 65535.0f);
} else if (is_slashing) {
forward_lunge = 35.0f * std::sin(slash_progress * 3.14159f);
if (c.current_move == MOVE_GREAT_SPIN) {
render_angle += (s16)(slash_progress * 65535.0f);
} else if (c.current_move == MOVE_HELM_SPLITTER) {
y_offset = 55.0f * std::sin(slash_progress * 3.14159f);
}
} else if (c.is_moving) {
y_offset = std::abs(std::sin(c.anim_tick * 0.35f)) * 9.0f;
}
cXyz clone_render_pos;
clone_render_pos.x = c.pos.x + forward_lunge * cM_ssin(c.angle_y);
clone_render_pos.y = c.pos.y + y_offset;
clone_render_pos.z = c.pos.z + forward_lunge * cM_scos(c.angle_y);
link->current.pos = clone_render_pos;
link->old.pos = clone_render_pos;
link->eyePos = clone_render_pos;
link->shape_angle.x = pitch_x;
link->shape_angle.y = render_angle;
link->shape_angle.z = wobble_z;
link->current.angle.y = render_angle;
// Iluminação escura do Shadow Clone
link->tevStr.AmbCol.r = 12;
link->tevStr.AmbCol.g = 12;
link->tevStr.AmbCol.b = 18;
link->tevStr.TevColor.r = -80;
link->tevStr.TevColor.g = -80;
link->tevStr.TevColor.b = -65;
link->draw();
}
// Restaura o estado original do jogador
link->current.pos = orig_pos;
link->old.pos = orig_old;
link->eyePos = orig_eye;
link->shape_angle = orig_shape_angle;
link->current.angle = orig_cur_angle;
link->tevStr = orig_tev;
g_is_drawing_clone = false;
}
extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
reset_all_clones();
if (mods::hook::add_post< LinkExecute >(on_link_execute_post) != MOD_OK) {
mods::log::error("Falha ao registrar hook post em daAlink_c::execute");
return MOD_ERROR;
}
if (mods::hook::add_post< LinkDraw >(on_link_draw_post) != MOD_OK) {
mods::log::error("Falha ao registrar hook post em daAlink_c::draw");
return MOD_ERROR;
}
return MOD_OK;
}
MOD_EXPORT ModResult mod_update(ModError*) {
daAlink_c* link = daAlink_getAlinkActorClass();
if (!link) {
if (g_last_link_instance != nullptr) {
reset_all_clones();
g_last_link_instance = nullptr;
}
return MOD_OK;
}
if (link != g_last_link_instance) {
reset_all_clones();
g_last_link_instance = link;
}
bool pressed_now = is_c_left_pressed();
if (pressed_now && !g_c_left_was_pressed) {
spawn_shadow_clone(link);
}
g_c_left_was_pressed = pressed_now;
return MOD_OK;
}
MOD_EXPORT ModResult mod_shutdown(ModError*) {
reset_all_clones();
return MOD_OK;
}
}
