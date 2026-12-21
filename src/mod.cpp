#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphLoader/J3DModelLoader.h"
#include "d/actor/d_a_alink.h"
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
#include <fstream>
#include <malloc.h>
#include <new>
#include <string>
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
static constexpr float CLONE_ATTACK_RANGE = 175.0f;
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

    // Colisor de ataque próprio do clone (não toca no link->mAtCps nem na sua mira/guarda)
    dCcD_Stts cc_stts;
    dCcD_Sph at_sph;
    bool cc_initialized = false;
};

static LinkClone g_clones[MAX_CLONES];
static bool g_c_left_was_pressed = false;

static J3DModel* g_dark_body_model = nullptr;
static J3DModel* g_dark_head_model = nullptr;
static J3DModel* g_dark_face_model = nullptr;
static J3DModel* g_dark_hand_model = nullptr;
static bool g_models_checked = false;

DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

static J3DModel* load_bmd_pc_heap(const char* filename) {
    std::vector<std::string> paths = {
        std::string("mods/dark_link/") + filename,
        std::string("dark_link/") + filename,
        std::string("res/") + filename,
        std::string("../mods/dark_link/") + filename,
        std::string(filename)
    };

    const char* appdata = std::getenv("APPDATA");
    if (appdata) {
        paths.push_back(std::string(appdata) + "\\TwilitRealm\\Dusklight\\mods\\dark_link\\" + filename);
        paths.push_back(std::string(appdata) + "\\Dusklight\\mods\\dark_link\\" + filename);
        paths.push_back(std::string(appdata) + "\\Kamilink\\LazyTweaks\\mods\\dark_link\\" + filename);
    }

    const char* localappdata = std::getenv("LOCALAPPDATA");
    if (localappdata) {
        paths.push_back(std::string(localappdata) + "\\TwilitRealm\\Dusklight\\mods\\dark_link\\" + filename);
        paths.push_back(std::string(localappdata) + "\\Dusklight\\mods\\dark_link\\" + filename);
        paths.push_back(std::string(localappdata) + "\\Kamilink\\LazyTweaks\\mods\\dark_link\\" + filename);
    }

    for (const auto& p : paths) {
        std::ifstream file(p, std::ios::binary | std::ios::ate);
        if (!file.is_open()) continue;

        std::streamsize size = file.tellg();
        if (size <= 0) continue;
        file.seekg(0, std::ios::beg);

        u8* buf = static_cast<u8*>(_aligned_malloc(static_cast<size_t>(size), 32));
        if (!buf) continue;

        if (!file.read(reinterpret_cast<char*>(buf), size)) {
            _aligned_free(buf);
            continue;
        }

        J3DModelData* model_data = J3DModelLoaderDataBase::load(buf, 0x04000000);
        if (!model_data) {
            model_data = J3DModelLoaderDataBase::load(buf, 0x240000);
        }

        if (model_data) {
            J3DModel* mdl = new (std::nothrow) J3DModel(model_data, 0, 1);
            if (mdl) {
                mods::log::info("Modelo Dark Link carregado na heap do PC: {}", p.c_str());
                return mdl;
            }
        }
        _aligned_free(buf);
    }
    return nullptr;
}

static void ensure_dark_models_pc_heap() {
    if (g_models_checked) return;
    g_models_checked = true;

    g_dark_body_model = load_bmd_pc_heap("dark_body.bmd");
    g_dark_head_model = load_bmd_pc_heap("dark_head.bmd");
    g_dark_face_model = load_bmd_pc_heap("dark_face.bmd");
    g_dark_hand_model = load_bmd_pc_heap("dark_hand.bmd");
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
    if (roll < 35) return MOVE_BASIC_SLASH;
    if (roll < 55 && unlocked_skills >= 2) return MOVE_SHIELD_BASH;
    if (roll < 73 && unlocked_skills >= 3) return MOVE_HELM_SPLITTER;
    if (roll < 89 && unlocked_skills >= 4) return MOVE_MORTAL_DRAW;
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
    clone.stunned_timer = 0;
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
        clone.at_sph.SetR(115.0f);
        clone.cc_initialized = true;
    }

    link->seStartSystem(Z2SE_SY_CURSOR_OK);
}

static void* collect_targets_cb(void* actor_ptr, void* data) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actor_ptr);
    if (!actor) return nullptr;

    daAlink_c* local_link = daAlink_getAlinkActorClass();
    if (!local_link || actor == local_link) return nullptr;

    float dy = std::abs(actor->current.pos.y - local_link->current.pos.y);
    if (dy > 300.0f) return nullptr;

    auto* list = static_cast<std::vector<fopAc_ac_c*>*>(data);

    if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
        fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(actor);
        if (enemy->health > 0 && enemy->health < 5000 && !enemy->checkDeadFlg()) {
            list->push_back(actor);
        }
        return nullptr;
    }

    if (fopAcM_GetName(actor) == fpcNm_ALINK_e) {
        list->push_back(actor);
    }

    return nullptr;
}
static void draw_dark_part_pc(J3DModel* part, J3DModel* ref_link, MtxP mtx, dKy_tevstr_c* tev) {
    if (!part) return;

    part->setBaseTRMtx(mtx);
    part->calc();

    if (ref_link) {
        u16 src_j = ref_link->getModelData()->getJointNum();
        u16 dst_j = part->getModelData()->getJointNum();
        u16 cnt = (src_j < dst_j) ? src_j : dst_j;
        for (u16 j = 0; j < cnt; ++j) {
            MTXCopy(ref_link->getAnmMtx(j), part->getAnmMtx(j));
        }
    }

    g_env_light.setLightTevColorType_MAJI(part, tev);
    mDoExt_modelEntryDL(part);
}

static HookAction on_link_draw_pre(ModContext*, void*, void*, void*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || get_active_clone_count() == 0) {
        return HOOK_CONTINUE;
    }

    Mtx orig_sword_mtx, orig_sheath_mtx, orig_shield_mtx;
    if (link->mSwordModel)  MTXCopy(link->mSwordModel->getBaseTRMtx(), orig_sword_mtx);
    if (link->mSheathModel) MTXCopy(link->mSheathModel->getBaseTRMtx(), orig_sheath_mtx);
    if (link->mShieldModel) MTXCopy(link->mShieldModel->getBaseTRMtx(), orig_shield_mtx);

    for (int i = 0; i < MAX_CLONES; ++i) {
        LinkClone& clone = g_clones[i];
        if (!clone.active || clone.hp <= 0) continue;

        if (clone.hurt_cooldown > 22 && (clone.hurt_cooldown % 2 == 0)) {
            continue;
        }

        g_env_light.settingTevStruct(0, &clone.pos, &clone.tev_str);

        s16 render_angle = clone.angle_y;
        s16 wobble_z = 0;
        float y_offset = 0.0f;
        float forward_lunge = 0.0f;
        bool is_slashing = (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 14);
        float slash_progress = 0.0f;

        if (is_slashing) {
            slash_progress = (float)(CLONE_ATTACK_COOLDOWN - clone.attack_timer) / 14.0f;
        }

        if (clone.stunned_timer > 0) {
            wobble_z = (s16)(std::sin(clone.anim_tick * 0.65f) * 2800.0f);
            render_angle += (s16)(std::cos(clone.anim_tick * 0.45f) * 1800.0f);
        } else if (clone.roll_timer > 0) {
            float progress = 1.0f - ((float)clone.roll_timer / (float)CLONE_ROLL_DURATION);
            y_offset = 22.0f * std::sin(progress * 3.14159f);
            render_angle += (s16)(progress * 65535.0f);
        } else if (is_slashing) {
            forward_lunge = 45.0f * std::sin(slash_progress * 3.14159f);
            if (clone.current_move == MOVE_GREAT_SPIN) {
                render_angle += (s16)(slash_progress * 65535.0f);
            } else if (clone.current_move == MOVE_HELM_SPLITTER) {
                y_offset = 55.0f * std::sin(slash_progress * 3.14159f);
            }
        } else if (clone.is_moving) {
            y_offset = std::abs(std::sin(clone.anim_tick * 0.35f)) * 9.0f;
        }

        if (clone.hurt_cooldown > 25) {
            forward_lunge = -32.0f;
            wobble_z = -2400;
        }

        float rx = clone.pos.x + forward_lunge * cM_ssin(clone.angle_y);
        float rz = clone.pos.z + forward_lunge * cM_scos(clone.angle_y);

        mDoMtx_stack_c::transS(rx, clone.pos.y + y_offset, rz);
        mDoMtx_stack_c::YrotM(render_angle);
        if (wobble_z != 0) {
            mDoMtx_stack_c::ZrotM(wobble_z);
        }

        Mtx clone_root_mtx;
        MTXCopy(mDoMtx_stack_c::get(), clone_root_mtx);

        if (g_dark_body_model) draw_dark_part_pc(g_dark_body_model, link->mpLinkModel, clone_root_mtx, &clone.tev_str);
        if (g_dark_face_model) draw_dark_part_pc(g_dark_face_model, link->mpLinkModel, clone_root_mtx, &clone.tev_str);
        if (g_dark_head_model) draw_dark_part_pc(g_dark_head_model, link->mpLinkModel, clone_root_mtx, &clone.tev_str);
        if (g_dark_hand_model) draw_dark_part_pc(g_dark_hand_model, link->mpLinkModel, clone_root_mtx, &clone.tev_str);

        if (link->mSwordModel) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            if (is_slashing && clone.current_move != MOVE_SHIELD_BASH) {
                s16 swing_yaw = (s16)((0.5f - slash_progress) * 24000.0f);
                mDoMtx_stack_c::YrotM(swing_yaw);
                mDoMtx_stack_c::transM(-10.0f, 75.0f, 55.0f);
                mDoMtx_stack_c::XrotM(0x4000);
            } else {
                mDoMtx_stack_c::transM(-28.0f, 75.0f, 35.0f);
            }
            link->mSwordModel->setBaseTRMtx(mDoMtx_stack_c::get());
            mDoExt_modelUpdateDL(link->mSwordModel);
        }

        if (link->mSheathModel) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(0.0f, 95.0f, -18.0f);
            link->mSheathModel->setBaseTRMtx(mDoMtx_stack_c::get());
            mDoExt_modelUpdateDL(link->mSheathModel);
        }

        if (link->mShieldModel) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            if (is_slashing && clone.current_move == MOVE_SHIELD_BASH) {
                mDoMtx_stack_c::transM(0.0f, 85.0f, 65.0f);
                mDoMtx_stack_c::XrotM(-0x1800);
            } else if (clone.is_guarding) {
                mDoMtx_stack_c::transM(0.0f, 85.0f, 44.0f);
            } else {
                mDoMtx_stack_c::transM(28.0f, 80.0f, 25.0f);
            }
            link->mShieldModel->setBaseTRMtx(mDoMtx_stack_c::get());
            mDoExt_modelUpdateDL(link->mShieldModel);
        }
    }

    if (link->mSwordModel)  link->mSwordModel->setBaseTRMtx(orig_sword_mtx);
    if (link->mSheathModel) link->mSheathModel->setBaseTRMtx(orig_sheath_mtx);
    if (link->mShieldModel) link->mShieldModel->setBaseTRMtx(orig_shield_mtx);

    return HOOK_CONTINUE;
}

static void apply_clone_hit_to_enemy(daAlink_c* link, LinkClone& clone, fopEn_enemy_c* enemy, int damage, float dx, float dz, float dist) {
    if (!enemy || enemy->health <= 0 || enemy->checkDeadFlg()) return;

    float nx = (dist > 1.0f) ? (dx / dist) : cM_ssin(clone.angle_y);
    float nz = (dist > 1.0f) ? (dz / dist) : cM_scos(clone.angle_y);

    if (clone.current_move == MOVE_SHIELD_BASH) {
        enemy->onDownFlg();
        enemy->speedF = -24.0f;
        enemy->speed.y = 14.0f;
        enemy->current.pos.x += nx * 35.0f;
        enemy->current.pos.z += nz * 35.0f;
        link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
        return;
    }

    // Dispara a esfera física própria do clone (não afeta Z-Target nem guarda do jogador) + aplica dano e recuo
    if (clone.cc_initialized) {
        cXyz hit_pos = clone.pos;
        hit_pos.y += 65.0f;
        hit_pos.x += 105.0f * nx;
        hit_pos.z += 105.0f * nz;

        clone.at_sph.OnAtSPrmBit(1);
        clone.at_sph.SetAtAtp(damage);
        clone.at_sph.SetC(hit_pos);
        dComIfG_Ccsp()->Set(&clone.at_sph);
    }

    enemy->health = std::max(0, enemy->health - damage);
    enemy->speedF = -22.0f;
    enemy->speed.y = 14.0f;
    enemy->current.pos.x += nx * 30.0f;
    enemy->current.pos.z += nz * 30.0f;
    link->seStartSystem(Z2SE_HIT_SWORD);

    if (enemy->health == 0) {
        enemy->onDownFlg();
    }
}

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
    clear_all_clones();

    if (mods::hook::add_pre<LinkDraw>(on_link_draw_pre) != MOD_OK) {
        mods::log::error("Falha ao registrar hook em daAlink_c::draw");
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

    ensure_dark_models_pc_heap();

    bool pressed_now = is_c_left_pressed();
    if (pressed_now && !g_c_left_was_pressed) {
        spawn_single_clone(link);
    }
    g_c_left_was_pressed = pressed_now;

    if (get_active_clone_count() == 0) return MOD_OK;

    std::vector<fopAc_ac_c*> targets;
    fopAcM_Search(collect_targets_cb, &targets);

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
// Continua avançando levemente durante o combate para não perder o alcance
if (dist > 95.0f) {
clone.pos.x += (dx / dist) * (CLONE_RUN_SPEED * 0.5f);
clone.pos.z += (dz / dist) * (CLONE_RUN_SPEED * 0.5f);
}
if (clone.attack_timer > 0 && !clone.is_guarding && (std::rand() % 100) < 20) {
clone.is_guarding = true;
clone.guard_timer = CLONE_GUARD_DURATION;
}
if (dist < 90.0f && clone.hurt_cooldown == 0 && clone.roll_timer == 0) {
if (clone.is_guarding && dComIfGs_getSelectEquipShield() != dItemNo_NONE_e) {
link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
clone.hurt_cooldown = 28;
} else {
clone.hp -= 4;
clone.hurt_cooldown = 38;
link->seStartSystem(Z2SE_AL_DAMAGE_NORMAL);
if ((std::rand() % 100) < 25) {
clone.stunned_timer = CLONE_STUN_DURATION;
clone.is_guarding = false;
link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
}
}
}
// Mantém a esfera de colisão ativa nos frames do golpe e aplica dano no momento do impacto
if (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 10 && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
if (clone.cc_initialized) {
float nx = (dist > 1.0f) ? (dx / dist) : cM_ssin(clone.angle_y);
float nz = (dist > 1.0f) ? (dz / dist) : cM_scos(clone.angle_y);
cXyz hit_pos = clone.pos;
hit_pos.y += 65.0f;
hit_pos.x += 105.0f * nx;
hit_pos.z += 105.0f * nz;
clone.at_sph.OnAtSPrmBit(1);
clone.at_sph.SetAtAtp(exact_player_damage);
clone.at_sph.SetC(hit_pos);
dComIfG_Ccsp()->Set(&clone.at_sph);
}
if (clone.attack_timer == CLONE_ATTACK_COOLDOWN - 5) {
apply_clone_hit_to_enemy(link, clone, enemy, exact_player_damage, dx, dz, dist);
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
