#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphLoader/J3DModelLoader.h"
#include "d/actor/d_a_alink.h"
#include "d/d_com_inf_game.h"
#include "f_op/f_op_actor_mng.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_mtx.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <malloc.h>
#include <string>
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
static constexpr int CLONE_ATTACK_COOLDOWN = 28;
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
};

static std::vector<LinkClone> g_clones;
static bool g_c_left_was_pressed = false;

static J3DModel* g_dark_body_model = nullptr;
static J3DModel* g_dark_head_model = nullptr;
static J3DModel* g_dark_face_model = nullptr;
static J3DModel* g_dark_hand_model = nullptr;
static bool g_models_loaded_attempted = false;

DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

static int get_link_exact_sword_damage() {
    // Retorna exatamente o mesmo dano da espada equipada pelo jogador
    u16 sword = dComIfGs_getSelectEquipSword();
    if (sword == dItemNo_LIGHT_SWORD_e) {
        return 4; // Master Sword Iluminada (Palace of Twilight)
    }
    if (sword == dItemNo_MASTER_SWORD_e) {
        return 2; // Master Sword padrão
    }
    return 1; // Espada de Madeira / Ordon
}

static J3DModel* load_bmd_from_candidates(const char* filename, daAlink_c* link) {
    std::vector<std::string> paths = {
        std::string("mods/dark_link/") + filename,
        std::string("dark_link/") + filename,
        std::string(filename)
    };

    const char* appdata = std::getenv("APPDATA");
    if (appdata) {
        paths.push_back(std::string(appdata) + "\\TwilitRealm\\Dusklight\\mods\\dark_link\\" + filename);
        paths.push_back(std::string(appdata) + "\\Kamilink\\LazyTweaks\\mods\\dark_link\\" + filename);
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
            mods::log::info("Modelo Dark Link carregado: {}", p.c_str());
            return link->initModel(model_data, 0);
        }
        _aligned_free(buf);
    }
    return nullptr;
}

static void ensure_dark_link_models_loaded(daAlink_c* link) {
    if (g_models_loaded_attempted || !link) return;
    g_models_loaded_attempted = true;

    g_dark_body_model = load_bmd_from_candidates("dark_body.bmd", link);
    g_dark_head_model = load_bmd_from_candidates("dark_head.bmd", link);
    g_dark_face_model = load_bmd_from_candidates("dark_face.bmd", link);
    g_dark_hand_model = load_bmd_from_candidates("dark_hand.bmd", link);
}

// A função que faltava: chama entry() + basicModelDraw() para o J3D realmente renderizar o modelo na tela!
static void render_j3d_model_visible(daAlink_c* link, J3DModel* model) {
    if (!model) return;
    model->entry();
    link->basicModelDraw(model);
}

static void sync_and_draw_dark_part(daAlink_c* link, J3DModel* part_model, MtxP root_mtx) {
    if (!part_model || !link->mpLinkModel) return;

    part_model->setBaseTRMtx(root_mtx);
    u16 src_joints = link->mpLinkModel->getModelData()->getJointNum();
    u16 dst_joints = part_model->getModelData()->getJointNum();
    u16 count = (src_joints < dst_joints) ? src_joints : dst_joints;

    for (u16 j = 0; j < count; ++j) {
        MTXCopy(link->mpLinkModel->getAnmMtx(j), part_model->getAnmMtx(j));
    }

    part_model->calc();
    render_j3d_model_visible(link, part_model);
}

static bool is_c_left_pressed() {
    bool dpad_left = (mDoCPd_c::getTrig(0) & PAD_BUTTON_LEFT) != 0;
    bool cstick_left = (mDoCPd_c::getSubStickX(0) < -0.6f);
    return dpad_left || cstick_left;
}

static int get_unlocked_hidden_skills_count() {
    int count = 0;
    static const u16 skill_bits[] = {0x2904, 0x2908, 0x2910, 0x2920, 0x2940, 0x2980, 0x2A01};
    for (u16 bit : skill_bits) {
        if (dComIfGs_isEventBit(bit)) {
            count++;
        }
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
    if ((int)g_clones.size() >= MAX_CLONES) {
        return;
    }

    LinkClone clone;
    clone.active = true;
    clone.hp = CLONE_MAX_HP;

    float offset_side = ((g_clones.size() % 2 == 0) ? 1.0f : -1.0f) * (90.0f + 45.0f * (g_clones.size() / 2));
    s16 side_angle = link->shape_angle.y + 0x4000;

    clone.pos.x = link->current.pos.x + offset_side * cM_ssin(side_angle);
    clone.pos.y = link->current.pos.y;
    clone.pos.z = link->current.pos.z + offset_side * cM_scos(side_angle);
    clone.angle_y = link->shape_angle.y;

    g_clones.push_back(clone);
}

static void* collect_targets_cb(void* actor_ptr, void* data) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actor_ptr);
    if (!actor) return nullptr;

    daAlink_c* local_link = daAlink_getAlinkActorClass();
    if (actor == local_link) return nullptr;

    auto* list = static_cast<std::vector<fopAc_ac_c*>*>(data);

    if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
        fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(actor);
        if (enemy->health > 0) {
            list->push_back(actor);
        }
        return nullptr;
    }

    if (fopAcM_GetName(actor) == fpcNm_ALINK_e) {
        list->push_back(actor);
    }

    return nullptr;
}
static HookAction on_link_draw_pre(ModContext*, void*, void*, void*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || g_clones.empty() || !link->mpLinkModel) {
        return HOOK_CONTINUE;
    }

    ensure_dark_link_models_loaded(link);

    Mtx orig_link_mtx, orig_sword_mtx, orig_sheath_mtx, orig_shield_mtx;
    MTXCopy(link->mpLinkModel->getBaseTRMtx(), orig_link_mtx);
    if (link->mSwordModel)  MTXCopy(link->mSwordModel->getBaseTRMtx(), orig_sword_mtx);
    if (link->mSheathModel) MTXCopy(link->mSheathModel->getBaseTRMtx(), orig_sheath_mtx);
    if (link->mShieldModel) MTXCopy(link->mShieldModel->getBaseTRMtx(), orig_shield_mtx);

    J3DGXColorS10 dark_tint;
    dark_tint.r = -110;
    dark_tint.g = -110;
    dark_tint.b = -100;
    dark_tint.a = 0;

    J3DGXColorS10 normal_tint;
    normal_tint.r = 0;
    normal_tint.g = 0;
    normal_tint.b = 0;
    normal_tint.a = 0;

    for (const auto& clone : g_clones) {
        if (!clone.active || clone.hp <= 0) continue;

        s16 render_angle = clone.angle_y;
        s16 pitch_angle = 0;
        float y_offset = 0.0f;
        float forward_lunge = 0.0f;

        if (clone.roll_timer > 0) {
            float progress = 1.0f - (static_cast<float>(clone.roll_timer) / CLONE_ROLL_DURATION);
            pitch_angle = static_cast<s16>(progress * 0xFFFF);
            y_offset = 35.0f * std::sin(progress * 3.14159f);
        } else if (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 12) {
            forward_lunge = 35.0f;
            if (clone.current_move == MOVE_GREAT_SPIN) {
                render_angle += static_cast<s16>((CLONE_ATTACK_COOLDOWN - clone.attack_timer) * 0x1555);
            } else if (clone.current_move == MOVE_HELM_SPLITTER) {
                y_offset = 45.0f;
            }
        } else if (clone.is_moving) {
            y_offset = std::abs(std::sin(clone.anim_tick * 0.35f)) * 10.0f;
        }

        float rx = clone.pos.x + forward_lunge * cM_ssin(clone.angle_y);
        float rz = clone.pos.z + forward_lunge * cM_scos(clone.angle_y);

        mDoMtx_stack_c::transS(rx, clone.pos.y + y_offset, rz);
        mDoMtx_stack_c::YrotM(render_angle);
        if (pitch_angle != 0) {
            mDoMtx_stack_c::XrotM(pitch_angle);
        }

        Mtx clone_root_mtx;
        MTXCopy(mDoMtx_stack_c::get(), clone_root_mtx);

        link->mpLinkModel->setBaseTRMtx(clone_root_mtx);
        link->mpLinkModel->calc();

        if (g_dark_body_model) {
            link->setWaterDropColor(&normal_tint);
            sync_and_draw_dark_part(link, g_dark_body_model, clone_root_mtx);
            if (g_dark_face_model) sync_and_draw_dark_part(link, g_dark_face_model, clone_root_mtx);
            if (g_dark_head_model) sync_and_draw_dark_part(link, g_dark_head_model, clone_root_mtx);
            if (g_dark_hand_model) sync_and_draw_dark_part(link, g_dark_hand_model, clone_root_mtx);
        } else {
            link->setWaterDropColor(&dark_tint);
            render_j3d_model_visible(link, link->mpLinkModel);
            render_j3d_model_visible(link, link->mpLinkFaceModel);
            render_j3d_model_visible(link, link->mpLinkHatModel);
            render_j3d_model_visible(link, link->mpLinkHandModel);
            link->setWaterDropColor(&normal_tint);
        }

        if (link->mSwordModel) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(-28.0f, 75.0f, 35.0f);
            if (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 12) {
                mDoMtx_stack_c::XrotM(0x4000);
            }
            link->mSwordModel->setBaseTRMtx(mDoMtx_stack_c::get());
            link->mSwordModel->calc();
            render_j3d_model_visible(link, link->mSwordModel);
        }

        if (link->mSheathModel) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(0.0f, 95.0f, -18.0f);
            link->mSheathModel->setBaseTRMtx(mDoMtx_stack_c::get());
            link->mSheathModel->calc();
            render_j3d_model_visible(link, link->mSheathModel);
        }

        if (link->mShieldModel) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(28.0f, 80.0f, 25.0f);
            link->mShieldModel->setBaseTRMtx(mDoMtx_stack_c::get());
            link->mShieldModel->calc();
            render_j3d_model_visible(link, link->mShieldModel);
        }
    }

    link->setWaterDropColor(&normal_tint);
    link->mpLinkModel->setBaseTRMtx(orig_link_mtx);
    link->mpLinkModel->calc();
    if (link->mSwordModel)  { link->mSwordModel->setBaseTRMtx(orig_sword_mtx);  link->mSwordModel->calc(); }
    if (link->mSheathModel) { link->mSheathModel->setBaseTRMtx(orig_sheath_mtx); link->mSheathModel->calc(); }
    if (link->mShieldModel) { link->mShieldModel->setBaseTRMtx(orig_shield_mtx); link->mShieldModel->calc(); }

    return HOOK_CONTINUE;
}

static void trigger_clone_sword_hitbox(daAlink_c* link, const LinkClone& clone, fopAc_ac_c* target, int exact_damage) {
    cXyz start_pos = clone.pos;
    start_pos.y += 65.0f;

    cXyz end_pos = start_pos;
    end_pos.x += 165.0f * cM_ssin(clone.angle_y);
    end_pos.z += 165.0f * cM_scos(clone.angle_y);

    // Ativa hitbox física real do jogo com o mesmo dano e tipo da espada do Link
    link->mAtCps[0].OnAtSet();
    link->mAtCps[0].SetAtAtp(exact_damage);
    link->mAtCps[0].SetAtType(daAlink_c::getSwordAtType());
    link->mAtCps[0].SetAtSpl(dCcG_At_Spl_UNK_0);
    link->mAtCps[0].SetR(75.0f);
    link->mAtCps[0].SetStartEnd(start_pos, end_pos);
    dComIfG_Ccsp()->Set(&link->mAtCps[0]);

    // Garante aplicação do dano exato no primeiro frame do golpe caso o inimigo não use colisor padrão
    if (clone.attack_timer == CLONE_ATTACK_COOLDOWN - 4 && target && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
        fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
        if (enemy->health > 0) {
            enemy->health = std::max(0, enemy->health - exact_damage);
        }
    }
}

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
    g_clones.reserve(MAX_CLONES);

    if (mods::hook::add_pre<LinkDraw>(on_link_draw_pre) != MOD_OK) {
        mods::log::error("Falha ao registrar hook em daAlink_c::draw");
        return MOD_ERROR;
    }

    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link) {
        if (!g_clones.empty()) {
            g_clones.clear();
        }
        return MOD_OK;
    }

    bool pressed_now = is_c_left_pressed();
    if (pressed_now && !g_c_left_was_pressed) {
        spawn_single_clone(link);
    }
    g_c_left_was_pressed = pressed_now;

    if (g_clones.empty()) {
        return MOD_OK;
    }

    std::vector<fopAc_ac_c*> targets;
    fopAcM_Search(collect_targets_cb, &targets);

    std::sort(targets.begin(), targets.end(), [link](fopAc_ac_c* a, fopAc_ac_c* b) {
        return fopAcM_searchActorDistanceXZ(link, a) < fopAcM_searchActorDistanceXZ(link, b);
    });

    int unlocked_skills = get_unlocked_hidden_skills_count();
    int exact_player_damage = get_link_exact_sword_damage();

    for (size_t i = 0; i < g_clones.size(); ) {
        LinkClone& clone = g_clones[i];
        if (!clone.active || clone.hp <= 0) {
            g_clones.erase(g_clones.begin() + i);
            continue;
        }

        clone.anim_tick++;
        if (clone.attack_timer > 0) clone.attack_timer--;
        if (clone.roll_timer > 0)   clone.roll_timer--;
        if (clone.roll_cooldown > 0) clone.roll_cooldown--;
        if (clone.hurt_cooldown > 0) clone.hurt_cooldown--;
        if (clone.guard_timer > 0) {
            clone.guard_timer--;
            if (clone.guard_timer == 0) {
                clone.is_guarding = false;
            }
        }

        clone.is_moving = false;

        if (!targets.empty()) {
            fopAc_ac_c* target = targets[i % targets.size()];

            float dx = target->current.pos.x - clone.pos.x;
            float dz = target->current.pos.z - clone.pos.z;
            float dist = std::sqrt(dx * dx + dz * dz);

            clone.angle_y = cM_atan2s(dx, dz);

            // Faz o inimigo priorizar o clone mais próximo e virar o ataque para ele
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
                    clone.roll_cooldown = 24;
                    link->seStartSystem(Z2SE_AL_V_SOTOMO_ROLL);
                }

                float current_speed = (clone.roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
                clone.pos.x += (dx / dist) * current_speed;
                clone.pos.z += (dz / dist) * current_speed;
                clone.pos.y = target->current.pos.y;
            } else {
                if (clone.attack_timer > 0 && !clone.is_guarding && (std::rand() % 100) < 25) {
                    clone.is_guarding = true;
                    clone.guard_timer = CLONE_GUARD_DURATION;
                }

                if (dist < 95.0f && clone.hurt_cooldown == 0 && clone.roll_timer == 0) {
                    if (clone.is_guarding && dComIfGs_getSelectEquipShield() != dItemNo_NONE_e) {
                        link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
clone.hurt_cooldown = 30;
} else {
clone.hp -= 4;
clone.hurt_cooldown = 40;
}
}
if (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 8) {
trigger_clone_sword_hitbox(link, clone, target, exact_player_damage);
}
if (clone.attack_timer == 0 && !clone.is_guarding) {
clone.current_move = choose_clone_technique(unlocked_skills);
link->seStartSystem(Z2SE_AL_SWORD_SWING_S);
clone.attack_timer = CLONE_ATTACK_COOLDOWN;
}
}
} else {
clone.is_guarding = false;
float follow_dist = 110.0f + 40.0f * (float)i;
float dx = link->current.pos.x - clone.pos.x;
float dz = link->current.pos.z - clone.pos.z;
float dist = std::sqrt(dx * dx + dz * dz);
clone.angle_y = cM_atan2s(dx, dz);
if (dist > follow_dist) {
clone.is_moving = true;
if (dist > CLONE_ROLL_DIST && clone.roll_timer == 0 && clone.roll_cooldown == 0) {
clone.roll_timer = CLONE_ROLL_DURATION;
clone.roll_cooldown = 24;
}
float current_speed = (clone.roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
clone.pos.x += (dx / dist) * current_speed;
clone.pos.z += (dz / dist) * current_speed;
clone.pos.y = link->current.pos.y;
}
}
++i;
}
return MOD_OK;
}
MOD_EXPORT ModResult mod_shutdown(ModError*) {
g_clones.clear();
return MOD_OK;
}
}
