#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "d/actor/d_a_alink.h"
#include "d/d_cc_d.h"
#include "d/d_com_inf_game.h"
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
static constexpr float CLONE_RUN_SPEED = 16.0f;
static constexpr float CLONE_ROLL_SPEED = 26.0f;
static constexpr float CLONE_ROLL_DIST = 260.0f;
static constexpr float CLONE_ATTACK_RANGE = 145.0f;
static constexpr int CLONE_ATTACK_COOLDOWN = 30;
static constexpr int CLONE_ROLL_DURATION = 16;
static constexpr int CLONE_GUARD_DURATION = 24;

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
    int anim_tick = 0;
    bool is_guarding = false;
    bool is_moving = false;
    CloneMoveType current_move = MOVE_BASIC_SLASH;

    dCcD_Stts cc_stts;
    dCcD_Sph at_sph;
    bool cc_initialized = false;
};

static LinkClone g_clones[MAX_CLONES];
static bool g_c_left_was_pressed = false;

DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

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
    bool dpad_left = ((trig | hold) & PAD_BUTTON_LEFT) != 0;
    bool cstick_left = (mDoCPd_c::getSubStickX(0) < -0.55f);
    return dpad_left || cstick_left;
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
    if (roll < 38) return MOVE_BASIC_SLASH;
    if (roll < 54 && unlocked_skills >= 2) return MOVE_SHIELD_BASH;
    if (roll < 72 && unlocked_skills >= 3) return MOVE_HELM_SPLITTER;
    if (roll < 88 && unlocked_skills >= 4) return MOVE_MORTAL_DRAW;
    if (unlocked_skills >= 7) return MOVE_GREAT_SPIN;
    return MOVE_BASIC_SLASH;
}

static void spawn_single_clone(daAlink_c* link) {
    int slot = -1;
    int active_count = 0;
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clones[i].active && g_clones[i].hp > 0) {
            active_count++;
        } else if (slot == -1) {
            slot = i;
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
    clone.anim_tick = 0;
    clone.is_guarding = false;
    clone.is_moving = false;
    clone.current_move = MOVE_BASIC_SLASH;

    float offset_side = ((active_count % 2 == 0) ? 1.0f : -1.0f) * (100.0f + 50.0f * (active_count / 2));
    s16 side_angle = link->shape_angle.y + 0x4000;

    clone.pos.x = link->current.pos.x + offset_side * cM_ssin(side_angle);
    clone.pos.y = link->current.pos.y;
    clone.pos.z = link->current.pos.z + offset_side * cM_scos(side_angle);
    clone.angle_y = link->shape_angle.y;

    if (!clone.cc_initialized) {
        clone.cc_stts.Init(0xFF, 0xFF, link);
        clone.at_sph.SetStts(&clone.cc_stts);
        clone.at_sph.SetAtType(AT_TYPE_NORMAL_SWORD);
        clone.at_sph.SetAtSpl(dCcG_At_Spl_UNK_0);
        clone.at_sph.SetAtHitMark(1);
        clone.at_sph.SetAtSe(1);
        clone.at_sph.SetR(95.0f);
        clone.cc_initialized = true;
    }

    link->seStartSystem(Z2SE_SY_CURSOR_OK);
}

static void* collect_targets_cb(void* actor_ptr, void* data) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actor_ptr);
    if (!actor) return nullptr;

    daAlink_c* local_link = daAlink_getAlinkActorClass();
    if (actor == local_link) return nullptr;

    auto* list = static_cast<std::vector<fopAc_ac_c*>*>(data);

    if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
        fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(actor);
        if (enemy->health > 0) list->push_back(actor);
        return nullptr;
    }

    if (fopAcM_GetName(actor) == fpcNm_ALINK_e) {
        list->push_back(actor);
    }

    return nullptr;
}

