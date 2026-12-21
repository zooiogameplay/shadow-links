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
#include <new>
#include <vector>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

static constexpr int MAX_CLONES = 7;
static constexpr int CLONE_HEARTS = 16;
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4;
static constexpr float CLONE_RUN_SPEED = 17.5f;
static constexpr float CLONE_ROLL_SPEED = 26.0f;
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

struct LinkClone {
    bool active = false;
    int hp = CLONE_MAX_HP;
    cXyz pos;
    s16 angle_y = 0;
    int attack_timer = 0;
    int roll_timer = 0;
    int roll_cooldown = 0;
    int guard_timer = 0;
    int hurt_cooldown = 0;
    int stunned_timer = 0;
    int anim_tick = 0;
    bool is_guarding = false;
    bool is_moving = false;
    CloneMoveType current_move = MOVE_BASIC_SLASH;
    dKy_tevstr_c tev_str;

    // Modelos próprios para cada um dos 7 clones (evita sobreposição e nunca mexe no jogador)
    J3DModel* body_mdl = nullptr;
    J3DModel* sword_mdl = nullptr;
    J3DModel* sheath_mdl = nullptr;
    J3DModel* shield_mdl = nullptr;
    bool models_ready = false;
};

static LinkClone g_clones[MAX_CLONES];
static bool g_c_left_was_pressed = false;

DEFINE_HOOK(&daAlink_c::draw, LinkDraw);
DEFINE_HOOK(&daAlink_c::execute, LinkExecute);

static void ensure_individual_clone_models(LinkClone& clone, daAlink_c* link) {
    if (clone.models_ready || !link) return;
    clone.models_ready = true;

    if (link->mpLinkModel && link->mpLinkModel->getModelData()) {
        clone.body_mdl = new (std::nothrow) J3DModel(link->mpLinkModel->getModelData(), 0, 1);
    }
    if (link->mSwordModel && link->mSwordModel->getModelData()) {
        clone.sword_mdl = new (std::nothrow) J3DModel(link->mSwordModel->getModelData(), 0, 1);
    }
    if (link->mSheathModel && link->mSheathModel->getModelData()) {
        clone.sheath_mdl = new (std::nothrow) J3DModel(link->mSheathModel->getModelData(), 0, 1);
    }
    if (link->mShieldModel && link->mShieldModel->getModelData()) {
        clone.shield_mdl = new (std::nothrow) J3DModel(link->mShieldModel->getModelData(), 0, 1);
    }
}

static int get_active_clone_count() {
    int count = 0;
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clones[i].active && g_clones[i].hp > 0) count++;
    }
    return count;
}

static void clear_all_clones() {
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

static void spawn_single_clone(daAlink_c* link) {
    int slot = -1;
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (!g_clones[i].active || g_clones[i].hp <= 0) {
            slot = i;
            break;
        }
    }

    if (slot == -1) return;

    LinkClone& clone = g_clones[slot];
    clone.active = true;
    clone.hp = CLONE_MAX_HP;
    clone.attack_timer = 0;
    clone.roll_timer = 0;
    clone.roll_cooldown = 0;
    clone.guard_timer = 0;
    clone.hurt_cooldown = 0;
    clone.stunned_timer = 0;
    clone.anim_tick = 0;
    clone.is_guarding = false;
    clone.is_moving = false;
    clone.current_move = MOVE_BASIC_SLASH;

    float side_sign = (slot % 2 == 0) ? 1.0f : -1.0f;
    float side_dist = 110.0f + 55.0f * (float)(slot / 2);
    float back_dist = -45.0f * (float)(slot / 2);
    s16 side_angle = link->shape_angle.y + 0x4000;

    clone.pos.x = link->current.pos.x + (side_sign * side_dist * cM_ssin(side_angle)) + (back_dist * cM_ssin(link->shape_angle.y));
    clone.pos.y = link->current.pos.y;
    clone.pos.z = link->current.pos.z + (side_sign * side_dist * cM_scos(side_angle)) + (back_dist * cM_scos(link->shape_angle.y));
    clone.angle_y = link->shape_angle.y;

    link->seStartSystem(Z2SE_SY_CURSOR_OK);
}

static void* collect_targets_cb(void* actor_ptr, void* data) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actor_ptr);
    if (!actor) return nullptr;

    daAlink_c* local_link = daAlink_getAlinkActorClass();
    if (!local_link || actor == local_link) return nullptr;

    float dy = std::abs(actor->current.pos.y - local_link->current.pos.y);
    if (dy > 350.0f) return nullptr;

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
static void draw_clone_body_instance(J3DModel* body, J3DModel* ref_link, MtxP root_mtx, dKy_tevstr_c* tev) {
    if (!body) return;
    body->setBaseTRMtx(root_mtx);
    body->calc();

    if (ref_link && body->getModelData() && ref_link->getModelData()) {
        u16 src_j = ref_link->getModelData()->getJointNum();
        u16 dst_j = body->getModelData()->getJointNum();
        u16 cnt = (src_j < dst_j) ? src_j : dst_j;
        for (u16 j = 0; j < cnt; ++j) {
            MTXCopy(ref_link->getAnmMtx(j), body->getAnmMtx(j));
        }
    }

    g_env_light.setLightTevColorType_MAJI(body, tev);
    mDoExt_modelEntryDL(body);
}

static HookAction on_link_draw_pre(ModContext*, void*, void*, void*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || get_active_clone_count() == 0) {
        return HOOK_CONTINUE;
    }

    J3DGXColorS10 dark_tint;
    dark_tint.r = -115;
    dark_tint.g = -115;
    dark_tint.b = -105;
    dark_tint.a = 0;

    J3DGXColorS10 hurt_tint;
    hurt_tint.r = 140;
    hurt_tint.g = -90;
    hurt_tint.b = -90;
    hurt_tint.a = 0;

    J3DGXColorS10 normal_tint;
    normal_tint.r = 0;
    normal_tint.g = 0;
    normal_tint.b = 0;
    normal_tint.a = 0;

    for (int i = 0; i < MAX_CLONES; ++i) {
        LinkClone& clone = g_clones[i];
        if (!clone.active || clone.hp <= 0) continue;

        ensure_individual_clone_models(clone, link);

        bool is_hurt_flash = (clone.hurt_cooldown > 18);
        if (is_hurt_flash && (clone.hurt_cooldown % 2 == 0)) {
            continue;
        }

        g_env_light.settingTevStruct(0, &clone.pos, &clone.tev_str);

        s16 render_angle = clone.angle_y;
        s16 wobble_z = 0;
        s16 pitch_x = 0;
        float y_offset = 0.0f;
        float forward_lunge = 0.0f;
        bool is_slashing = (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 14);
        float slash_progress = 0.0f;

        if (is_slashing) {
            slash_progress = (float)(CLONE_ATTACK_COOLDOWN - clone.attack_timer) / 14.0f;
        }

        if (is_hurt_flash) {
            float hurt_prog = (float)(38 - clone.hurt_cooldown) / 20.0f;
            pitch_x = -4500;
            wobble_z = 2600;
            y_offset = 24.0f * std::sin(std::min(1.0f, hurt_prog) * 3.14159f);
            forward_lunge = -35.0f;
        } else if (clone.stunned_timer > 0) {
            wobble_z = (s16)(std::sin(clone.anim_tick * 0.65f) * 3200.0f);
            render_angle += (s16)(std::cos(clone.anim_tick * 0.45f) * 2200.0f);
        } else if (clone.roll_timer > 0) {
            float progress = 1.0f - ((float)clone.roll_timer / (float)CLONE_ROLL_DURATION);
            y_offset = 22.0f * std::sin(progress * 3.14159f);
            render_angle += (s16)(progress * 65535.0f);
        } else if (is_slashing) {
            forward_lunge = 35.0f * std::sin(slash_progress * 3.14159f);
            if (clone.current_move == MOVE_GREAT_SPIN) {
                render_angle += (s16)(slash_progress * 65535.0f);
            } else if (clone.current_move == MOVE_HELM_SPLITTER) {
                y_offset = 55.0f * std::sin(slash_progress * 3.14159f);
            }
        } else if (clone.is_moving) {
            y_offset = std::abs(std::sin(clone.anim_tick * 0.35f)) * 9.0f;
        }

        float rx = clone.pos.x + forward_lunge * cM_ssin(clone.angle_y);
        float rz = clone.pos.z + forward_lunge * cM_scos(clone.angle_y);

        mDoMtx_stack_c::transS(rx, clone.pos.y + y_offset, rz);
        mDoMtx_stack_c::YrotM(render_angle);
        if (pitch_x != 0) mDoMtx_stack_c::XrotM(pitch_x);
        if (wobble_z != 0) mDoMtx_stack_c::ZrotM(wobble_z);

        Mtx clone_root_mtx;
        MTXCopy(mDoMtx_stack_c::get(), clone_root_mtx);

        // Desenha o corpo 3D individual deste clone (sem tocar nos ponteiros do jogador)
        if (clone.body_mdl) {
            link->setWaterDropColor(is_hurt_flash ? &hurt_tint : &dark_tint);
            draw_clone_body_instance(clone.body_mdl, link->mpLinkModel, clone_root_mtx, &clone.tev_str);
            link->setWaterDropColor(&normal_tint);
        }

        // Desenha a espada individual deste clone
        if (clone.sword_mdl) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            if (is_slashing && clone.current_move != MOVE_SHIELD_BASH) {
                s16 swing_yaw = (s16)((0.5f - slash_progress) * 24000.0f);
                mDoMtx_stack_c::YrotM(swing_yaw);
                mDoMtx_stack_c::transM(-10.0f, 75.0f, 55.0f);
                mDoMtx_stack_c::XrotM(0x4000);
            } else {
                mDoMtx_stack_c::transM(-28.0f, 75.0f, 35.0f);
            }
            clone.sword_mdl->setBaseTRMtx(mDoMtx_stack_c::get());
            g_env_light.setLightTevColorType_MAJI(clone.sword_mdl, &clone.tev_str);
            mDoExt_modelUpdateDL(clone.sword_mdl);
        }

        // Desenha a bainha individual deste clone
        if (clone.sheath_mdl) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(0.0f, 95.0f, -18.0f);
            clone.sheath_mdl->setBaseTRMtx(mDoMtx_stack_c::get());
            g_env_light.setLightTevColorType_MAJI(clone.sheath_mdl, &clone.tev_str);
            mDoExt_modelUpdateDL(clone.sheath_mdl);
        }

        // Desenha o escudo individual deste clone
        if (clone.shield_mdl) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            if (is_slashing && clone.current_move == MOVE_SHIELD_BASH) {
                mDoMtx_stack_c::transM(0.0f, 85.0f, 65.0f);
                mDoMtx_stack_c::XrotM(-0x1800);
            } else if (clone.is_guarding) {
                mDoMtx_stack_c::transM(0.0f, 85.0f, 44.0f);
            } else {
                mDoMtx_stack_c::transM(28.0f, 80.0f, 25.0f);
            }
            clone.shield_mdl->setBaseTRMtx(mDoMtx_stack_c::get());
            g_env_light.setLightTevColorType_MAJI(clone.shield_mdl, &clone.tev_str);
            mDoExt_modelUpdateDL(clone.shield_mdl);
        }
    }

    link->setWaterDropColor(&normal_tint);
    return HOOK_CONTINUE;
}

static void on_link_execute_post(ModContext*, void*, void*, void*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || get_active_clone_count() == 0) return;

    int exact_player_damage = get_link_exact_sword_damage();

    for (int i = 0; i < MAX_CLONES; ++i) {
        LinkClone& clone = g_clones[i];
        if (!clone.active || clone.hp <= 0 || clone.stunned_timer > 0) continue;

        if (clone.attack_timer == CLONE_ATTACK_COOLDOWN - 6 && clone.current_move != MOVE_SHIELD_BASH) {
            float nx = cM_ssin(clone.angle_y);
            float nz = cM_scos(clone.angle_y);

            cXyz start_pos = clone.pos;
            start_pos.y += 65.0f;
            cXyz end_pos = start_pos;
            end_pos.x += 170.0f * nx;
            end_pos.z += 170.0f * nz;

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

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
    clear_all_clones();

    if (mods::hook::add_pre<LinkDraw>(on_link_draw_pre) != MOD_OK) {
        mods::log::error("Falha ao registrar hook pre em daAlink_c::draw");
        return MOD_ERROR;
    }

    if (mods::hook::add_post<LinkExecute>(on_link_execute_post) != MOD_OK) {
        mods::log::error("Falha ao registrar hook post em daAlink_c::execute");
        return MOD_ERROR;
    }

    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link) {
        clear_all_clones();
        return MOD_OK;
    }

    bool pressed_now = is_c_left_pressed();
    if (pressed_now && !g_c_left_was_pressed) {
        spawn_single_clone(link);
    }
    g_c_left_was_pressed = pressed_now;

    if (get_active_clone_count() == 0) return MOD_OK;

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

    int active_idx = 0;
    for (int i = 0; i < MAX_CLONES; ++i) {
        LinkClone& clone = g_clones[i];
        if (!clone.active || clone.hp <= 0) {
            clone.active = false;
            continue;
        }

        int current_clone_order = active_idx++;
        clone.anim_tick++;
        if (clone.attack_timer > 0)  clone.attack_timer--;
        if (clone.roll_timer > 0)    clone.roll_timer--;
        if (clone.roll_cooldown > 0) clone.roll_cooldown--;
        if (clone.hurt_cooldown > 0) clone.hurt_cooldown--;
        if (clone.guard_timer > 0) {
            clone.guard_timer--;
            if (clone.guard_timer == 0) clone.is_guarding = false;
        }

        clone.is_moving = false;
        clone.pos.y = link->current.pos.y;

        if (clone.stunned_timer > 0) {
            clone.stunned_timer--;
            continue;
        }

        if (!targets.empty()) {
fopAc_ac_c* target = targets[current_clone_order % targets.size()];
float dx = target->current.pos.x - clone.pos.x;
float dz = target->current.pos.z - clone.pos.z;
float dist = std::sqrt(dx * dx + dz * dz);
clone.angle_y = cM_atan2s(dx, dz);
if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
float dist_to_link = fopAcM_searchActorDistanceXZ(link, target);
if (dist < dist_to_link) {
enemy->attention_info.position = clone.pos;
enemy->shape_angle.y = cM_atan2s(-dx, -dz);
enemy->current.angle.y = enemy->shape_angle.y;
}
}
if (dist > CLONE_ATTACK_RANGE) {
clone.is_guarding = false;
clone.is_moving = true;
if (dist > CLONE_ROLL_DIST && clone.roll_timer == 0 && clone.roll_cooldown == 0) {
clone.roll_timer = CLONE_ROLL_DURATION;
clone.roll_cooldown = 28;
link->seStartSystem(Z2SE_AL_V_SOTOMO_ROLL);
}
float current_speed = (clone.roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
clone.pos.x += (dx / dist) * current_speed;
clone.pos.z += (dz / dist) * current_speed;
} else {
if (dist > CLONE_STOP_DIST) {
clone.pos.x += (dx / dist) * (CLONE_RUN_SPEED * 0.45f);
clone.pos.z += (dz / dist) * (CLONE_RUN_SPEED * 0.45f);
}
if (clone.attack_timer > 0 && !clone.is_guarding && (std::rand() % 100) < 20) {
clone.is_guarding = true;
clone.guard_timer = CLONE_GUARD_DURATION;
}
if (dist < 145.0f && clone.hurt_cooldown == 0 && clone.roll_timer == 0) {
float nx = (dist > 1.0f) ? (dx / dist) : cM_ssin(clone.angle_y);
float nz = (dist > 1.0f) ? (dz / dist) : cM_scos(clone.angle_y);
if (clone.is_guarding && dComIfGs_getSelectEquipShield() != dItemNo_NONE_e) {
link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
clone.hurt_cooldown = 32;
clone.pos.x -= nx * 22.0f;
clone.pos.z -= nz * 22.0f;
} else {
clone.hp -= 4;
clone.hurt_cooldown = 38;
clone.pos.x -= nx * 42.0f;
clone.pos.z -= nz * 42.0f;
link->seStartSystem(Z2SE_AL_DAMAGE_NORMAL);
if ((std::rand() % 100) < 25) {
clone.stunned_timer = CLONE_STUN_DURATION;
clone.is_guarding = false;
link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
}
}
}
if (clone.attack_timer == CLONE_ATTACK_COOLDOWN - 6 && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
if (!enemy->checkDeadFlg()) {
if (clone.current_move == MOVE_SHIELD_BASH) {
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
if (clone.attack_timer == 0 && !clone.is_guarding && clone.stunned_timer == 0) {
clone.current_move = choose_clone_technique(unlocked_skills);
link->seStartSystem(Z2SE_AL_SWORD_SWING_S);
clone.attack_timer = CLONE_ATTACK_COOLDOWN;
}
}
} else {
clone.is_guarding = false;
float follow_dist = 110.0f + 40.0f * (float)current_clone_order;
float dx = link->current.pos.x - clone.pos.x;
float dz = link->current.pos.z - clone.pos.z;
float dist = std::sqrt(dx * dx + dz * dz);
clone.angle_y = cM_atan2s(dx, dz);
if (dist > follow_dist) {
clone.is_moving = true;
if (dist > CLONE_ROLL_DIST && clone.roll_timer == 0 && clone.roll_cooldown == 0) {
clone.roll_timer = CLONE_ROLL_DURATION;
clone.roll_cooldown = 28;
}
float current_speed = (clone.roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
clone.pos.x += (dx / dist) * current_speed;
clone.pos.z += (dz / dist) * current_speed;
}
}
}
return MOD_OK;
}
MOD_EXPORT ModResult mod_shutdown(ModError*) {
clear_all_clones();
return MOD_OK;
}
}
