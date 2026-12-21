#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphLoader/J3DModelLoader.h"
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

    // Instâncias 3D próprias de cada clone (evita sobrescrever o modelo do Link)
    J3DModel* body_model = nullptr;
    J3DModel* face_model = nullptr;
    J3DModel* head_model = nullptr;
    J3DModel* hand_model = nullptr;
    J3DModel* sword_model = nullptr;
    J3DModel* shield_model = nullptr;

    // Colisor físico próprio do clone para aplicar dano real sem tocar na espada do Link
    dCcD_Stts cc_stts;
    dCcD_Sph at_sph;
    bool cc_initialized = false;
};

static std::vector<LinkClone> g_clones;
static bool g_c_left_was_pressed = false;

static J3DModelData* g_dark_body_data = nullptr;
static J3DModelData* g_dark_head_data = nullptr;
static J3DModelData* g_dark_face_data = nullptr;
static J3DModelData* g_dark_hand_data = nullptr;
static bool g_bmd_checked = false;

DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

static int get_link_exact_sword_damage() {
    u16 sword = dComIfGs_getSelectEquipSword();
    if (sword == dItemNo_LIGHT_SWORD_e) return 4;
    if (sword == dItemNo_MASTER_SWORD_e) return 2;
    return 1;
}

static J3DModelData* load_bmd_data_from_candidates(const char* filename) {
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
            mods::log::info("BMD Dark Link carregado: {}", p.c_str());
            return model_data;
        }
        _aligned_free(buf);
    }
    return nullptr;
}

static void init_clone_models_and_cc(LinkClone& clone, daAlink_c* link) {
    if (!g_bmd_checked) {
        g_bmd_checked = true;
        g_dark_body_data = load_bmd_data_from_candidates("dark_body.bmd");
        g_dark_head_data = load_bmd_data_from_candidates("dark_head.bmd");
        g_dark_face_data = load_bmd_data_from_candidates("dark_face.bmd");
        g_dark_hand_data = load_bmd_data_from_candidates("dark_hand.bmd");
    }

    // Cria instâncias J3DModel independentes para este clone
    J3DModelData* body_src = g_dark_body_data ? g_dark_body_data : (link->mpLinkModel ? link->mpLinkModel->getModelData() : nullptr);
    if (body_src) clone.body_model = mDoExt_J3DModel__create(body_src, 0x80000, 0x11000284);

    J3DModelData* face_src = g_dark_face_data ? g_dark_face_data : (link->mpLinkFaceModel ? link->mpLinkFaceModel->getModelData() : nullptr);
    if (face_src) clone.face_model = mDoExt_J3DModel__create(face_src, 0x80000, 0x11000284);

    J3DModelData* head_src = g_dark_head_data ? g_dark_head_data : (link->mpLinkHatModel ? link->mpLinkHatModel->getModelData() : nullptr);
    if (head_src) clone.head_model = mDoExt_J3DModel__create(head_src, 0x80000, 0x11000084);

    J3DModelData* hand_src = g_dark_hand_data ? g_dark_hand_data : (link->mpLinkHandModel ? link->mpLinkHandModel->getModelData() : nullptr);
    if (hand_src) clone.hand_model = mDoExt_J3DModel__create(hand_src, 0x80000, 0x11000084);

    if (link->mSwordModel) {
        clone.sword_model = mDoExt_J3DModel__create(link->mSwordModel->getModelData(), 0x80000, 0x11000084);
    }
    if (link->mShieldModel) {
        clone.shield_model = mDoExt_J3DModel__create(link->mShieldModel->getModelData(), 0x80000, 0x11000084);
    }

    // Inicializa colisor próprio de ataque do clone
    clone.cc_stts.Init(0xFF, 0xFF, link);
    clone.at_sph.SetStts(&clone.cc_stts);
    clone.at_sph.SetAtType(AT_TYPE_NORMAL_SWORD);
    clone.at_sph.SetAtSpl(dCcG_At_Spl_UNK_0);
    clone.at_sph.SetAtHitMark(1);
    clone.at_sph.SetAtSe(1);
    clone.at_sph.SetR(85.0f);
    clone.cc_initialized = true;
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
    if ((int)g_clones.size() >= MAX_CLONES) return;

    LinkClone clone;
    clone.active = true;
    clone.hp = CLONE_MAX_HP;

    float offset_side = ((g_clones.size() % 2 == 0) ? 1.0f : -1.0f) * (90.0f + 45.0f * (g_clones.size() / 2));
    s16 side_angle = link->shape_angle.y + 0x4000;

    clone.pos.x = link->current.pos.x + offset_side * cM_ssin(side_angle);
    clone.pos.y = link->current.pos.y;
    clone.pos.z = link->current.pos.z + offset_side * cM_scos(side_angle);
    clone.angle_y = link->shape_angle.y;

    init_clone_models_and_cc(clone, link);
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
        if (enemy->health > 0) list->push_back(actor);
        return nullptr;
    }

    if (fopAcM_GetName(actor) == fpcNm_ALINK_e) {
        list->push_back(actor);
    }

    return nullptr;
}
static void draw_clone_part(J3DModel* part_model, J3DModel* ref_link_model, MtxP root_mtx) {
    if (!part_model) return;
    part_model->setBaseTRMtx(root_mtx);

    if (ref_link_model) {
        u16 src_joints = ref_link_model->getModelData()->getJointNum();
        u16 dst_joints = part_model->getModelData()->getJointNum();
        u16 count = (src_joints < dst_joints) ? src_joints : dst_joints;
        for (u16 j = 0; j < count; ++j) {
            MTXCopy(ref_link_model->getAnmMtx(j), part_model->getAnmMtx(j));
        }
    }

    part_model->calc();
    mDoExt_modelEntryDL(part_model);
}

static HookAction on_link_draw_pre(ModContext*, void*, void*, void*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || g_clones.empty()) {
        return HOOK_CONTINUE;
    }

    for (auto& clone : g_clones) {
        if (!clone.active || clone.hp <= 0 || !clone.body_model) continue;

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

        // Desenha usando as instâncias próprias do clone (nunca toca nos modelos do jogador)
        draw_clone_part(clone.body_model, link->mpLinkModel, clone_root_mtx);
        draw_clone_part(clone.face_model, link->mpLinkModel, clone_root_mtx);
        draw_clone_part(clone.head_model, link->mpLinkModel, clone_root_mtx);
        draw_clone_part(clone.hand_model, link->mpLinkModel, clone_root_mtx);

        if (clone.sword_model) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(-28.0f, 75.0f, 35.0f);
            if (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 12) {
                mDoMtx_stack_c::XrotM(0x4000);
            }
            clone.sword_model->setBaseTRMtx(mDoMtx_stack_c::get());
            clone.sword_model->calc();
            mDoExt_modelEntryDL(clone.sword_model);
        }

        if (clone.shield_model) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(28.0f, 80.0f, 25.0f);
            clone.shield_model->setBaseTRMtx(mDoMtx_stack_c::get());
            clone.shield_model->calc();
            mDoExt_modelEntryDL(clone.shield_model);
        }
    }

    return HOOK_CONTINUE;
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
        if (!g_clones.empty()) g_clones.clear();
        return MOD_OK;
    }

    bool pressed_now = is_c_left_pressed();
    if (pressed_now && !g_c_left_was_pressed) {
        spawn_single_clone(link);
    }
    g_c_left_was_pressed = pressed_now;

    if (g_clones.empty()) return MOD_OK;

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
            if (clone.guard_timer == 0) clone.is_guarding = false;
        }

        clone.is_moving = false;

        if (!targets.empty()) {
            fopAc_ac_c* target = targets[i % targets.size()];

            float dx = target->current.pos.x - clone.pos.x;
            float dz = target->current.pos.z - clone.pos.z;
            float dist = std::sqrt(dx * dx + dz * dz);

            clone.angle_y = cM_atan2s(dx, dz);

            // Faz o inimigo encarar e priorizar o clone mais próximo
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

                // Dispara a esfera de ataque PRÓPRIA do clone com dano igual ao seu
                if (clone.cc_initialized && clone.attack_timer > CLONE_ATTACK_COOLDOWN - 8) {
                    cXyz hit_pos = clone.pos;
                    hit_pos.y += 65.0f;
                    hit_pos.x += 95.0f * cM_ssin(clone.angle_y);
                    hit_pos.z += 95.0f * cM_scos(clone.angle_y);

                    clone.at_sph.SetAtAtp(exact_player_damage);
                    clone.at_sph.SetC(hit_pos);
                    dComIfG_Ccsp()->Set(&clone.at_sph);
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
