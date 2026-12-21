#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphLoader/J3DModelLoader.h"
#include "d/actor/d_a_alink.h"
#include "d/d_cc_d.h"
#include "d/d_com_inf_game.h"
#include "d/d_kankyo.h"
#include "f_op/f_op_actor.h"
#include "f_op/f_op_actor_mng.h"
#include "f_pc/f_pc_leaf.h"
#include "f_pc/f_pc_profile.h"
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

static constexpr s16 DARK_LINK_PROC_ID = 0x7FFE;
static constexpr int MAX_CLONES = 7;
static constexpr int CLONE_HEARTS = 16;
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4;
static constexpr float CLONE_RUN_SPEED = 16.0f;
static constexpr float CLONE_ROLL_SPEED = 25.0f;
static constexpr float CLONE_ROLL_DIST = 300.0f;
static constexpr float CLONE_ATTACK_RANGE = 135.0f;
static constexpr int CLONE_ATTACK_COOLDOWN = 28;
static constexpr int CLONE_ROLL_DURATION = 15;
static constexpr int CLONE_GUARD_DURATION = 22;

enum CloneMoveType {
    MOVE_BASIC_SLASH = 0,
    MOVE_SHIELD_BASH,
    MOVE_HELM_SPLITTER,
    MOVE_MORTAL_DRAW,
    MOVE_GREAT_SPIN
};

class DarkLinkActor : public fopAc_ac_c {
public:
    J3DModel* body_model;
    J3DModel* head_model;
    J3DModel* face_model;
    J3DModel* hand_model;
    J3DModel* sword_model;
    J3DModel* sheath_model;
    J3DModel* shield_model;

    dCcD_Stts cc_stts;
    dCcD_Cyl body_cyl;
    dCcD_Sph at_sph;

    int clone_index;
    int attack_timer;
    int roll_timer;
    int roll_cooldown;
    int guard_timer;
    int hurt_cooldown;
    int anim_tick;
    bool is_guarding;
    bool is_moving;
    bool models_ready;
    CloneMoveType current_move;
};

static J3DModelData* g_dark_body_data = nullptr;
static J3DModelData* g_dark_head_data = nullptr;
static J3DModelData* g_dark_face_data = nullptr;
static J3DModelData* g_dark_hand_data = nullptr;
static bool g_bmd_loaded = false;
static bool g_c_left_was_pressed = false;

DEFINE_HOOK(fpcPf_Get, ProfileGetHook);

static J3DModelData* load_bmd_data_from_disk(const char* filename) {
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
            mods::log::info("BMD Dark Link carregado com sucesso: {}", p.c_str());
            return model_data;
        }
        _aligned_free(buf);
    }
    return nullptr;
}

static void ensure_bmd_files_loaded() {
    if (g_bmd_loaded) return;
    g_bmd_loaded = true;
    g_dark_body_data = load_bmd_data_from_disk("dark_body.bmd");
    g_dark_head_data = load_bmd_data_from_disk("dark_head.bmd");
    g_dark_face_data = load_bmd_data_from_disk("dark_face.bmd");
    g_dark_hand_data = load_bmd_data_from_disk("dark_hand.bmd");
}

static int get_link_exact_sword_damage() {
    u16 sword = dComIfGs_getSelectEquipSword();
    if (sword == dItemNo_LIGHT_SWORD_e) return 4;
    if (sword == dItemNo_MASTER_SWORD_e) return 2;
    return 1;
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

static void* count_clones_cb(void* actor_ptr, void* data) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actor_ptr);
    if (actor && fopAcM_GetName(actor) == DARK_LINK_PROC_ID) {
        int* count = static_cast<int*>(data);
        (*count)++;
    }
    return nullptr;
}

static void* collect_targets_cb(void* actor_ptr, void* data) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actor_ptr);
    if (!actor) return nullptr;

    daAlink_c* local_link = daAlink_getAlinkActorClass();
    if (!local_link || actor == local_link) return nullptr;
    if (fopAcM_GetName(actor) == DARK_LINK_PROC_ID) return nullptr;

    float dy = std::abs(actor->current.pos.y - local_link->current.pos.y);
    if (dy > 300.0f) return nullptr;

    auto* list = static_cast<std::vector<fopAc_ac_c*>*>(data);

    if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
        fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(actor);
        if (enemy->health > 0 && enemy->health < 5000) {
            list->push_back(actor);
        }
        return nullptr;
    }

    if (fopAcM_GetName(actor) == fpcNm_ALINK_e) {
        list->push_back(actor);
    }

    return nullptr;
}
static int DarkLink_CreateHeap(fopAc_ac_c* i_this) {
    DarkLinkActor* actor = static_cast<DarkLinkActor*>(i_this);
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link) return 0;

    ensure_bmd_files_loaded();

    J3DModelData* body_src = g_dark_body_data ? g_dark_body_data : (link->mpLinkModel ? link->mpLinkModel->getModelData() : nullptr);
    if (body_src) actor->body_model = mDoExt_J3DModel__create(body_src, 0x80000, 0x11000284);

    J3DModelData* head_src = g_dark_head_data ? g_dark_head_data : (link->mpLinkHatModel ? link->mpLinkHatModel->getModelData() : nullptr);
    if (head_src) actor->head_model = mDoExt_J3DModel__create(head_src, 0x80000, 0x11000084);

    J3DModelData* face_src = g_dark_face_data ? g_dark_face_data : (link->mpLinkFaceModel ? link->mpLinkFaceModel->getModelData() : nullptr);
    if (face_src) actor->face_model = mDoExt_J3DModel__create(face_src, 0x80000, 0x11000284);

    J3DModelData* hand_src = g_dark_hand_data ? g_dark_hand_data : (link->mpLinkHandModel ? link->mpLinkHandModel->getModelData() : nullptr);
    if (hand_src) actor->hand_model = mDoExt_J3DModel__create(hand_src, 0x80000, 0x11000084);

    if (link->mSwordModel)  actor->sword_model  = mDoExt_J3DModel__create(link->mSwordModel->getModelData(), 0x80000, 0x11000084);
    if (link->mSheathModel) actor->sheath_model = mDoExt_J3DModel__create(link->mSheathModel->getModelData(), 0x80000, 0x11000084);
    if (link->mShieldModel) actor->shield_model = mDoExt_J3DModel__create(link->mShieldModel->getModelData(), 0x80000, 0x11000084);

    actor->model = actor->body_model;
    actor->models_ready = (actor->body_model != nullptr);
    return actor->models_ready ? 1 : 0;
}

static int DarkLink_Create(void* i_this) {
    DarkLinkActor* actor = static_cast<DarkLinkActor*>(i_this);
    fopAcM_ct(actor, DarkLinkActor);

    if (!fopAcM_entrySolidHeap(actor, DarkLink_CreateHeap, 0x20000)) {
        return cPhs_ERROR_e;
    }

    actor->health = CLONE_MAX_HP;
    actor->clone_index = static_cast<int>(fopAcM_GetParam(actor) & 0xFF);
    actor->attack_timer = 0;
    actor->roll_timer = 0;
    actor->roll_cooldown = 0;
    actor->guard_timer = 0;
    actor->hurt_cooldown = 0;
    actor->anim_tick = 0;
    actor->is_guarding = false;
    actor->is_moving = false;
    actor->current_move = MOVE_BASIC_SLASH;

    actor->attention_info.flags = fopAc_AttnFlag_BATTLE_e;
    fopAcM_SetMtx(actor, actor->body_model->getBaseTRMtx());
    fopAcM_setCullSizeBox(actor, -100.0f, -50.0f, -100.0f, 100.0f, 200.0f, 100.0f);

    actor->cc_stts.Init(0xFE, 0xFF, actor);
    actor->body_cyl.SetStts(&actor->cc_stts);
    actor->body_cyl.SetR(45.0f);
    actor->body_cyl.SetH(140.0f);
    actor->body_cyl.OnTgSetBit();
    actor->body_cyl.SetTgType(0xFFFFFFFF);

    actor->at_sph.SetStts(&actor->cc_stts);
    actor->at_sph.SetAtType(AT_TYPE_NORMAL_SWORD);
    actor->at_sph.SetAtSpl(dCcG_At_Spl_UNK_0);
    actor->at_sph.SetAtHitMark(1);
    actor->at_sph.SetAtSe(1);
    actor->at_sph.SetR(105.0f);

    return cPhs_COMPLEATE_e;
}

static int DarkLink_Execute(void* i_this) {
    DarkLinkActor* actor = static_cast<DarkLinkActor*>(i_this);
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || actor->health <= 0) {
        fopAcM_delete(actor);
        return 1;
    }

    actor->anim_tick++;
    if (actor->attack_timer > 0) actor->attack_timer--;
    if (actor->roll_timer > 0)   actor->roll_timer--;
    if (actor->roll_cooldown > 0) actor->roll_cooldown--;
    if (actor->hurt_cooldown > 0) actor->hurt_cooldown--;
    if (actor->guard_timer > 0) {
        actor->guard_timer--;
        if (actor->guard_timer == 0) actor->is_guarding = false;
    }

    if (actor->body_cyl.ChkTgHit() && actor->hurt_cooldown == 0 && actor->roll_timer == 0) {
        actor->body_cyl.ClrTgHit();
        if (actor->is_guarding && dComIfGs_getSelectEquipShield() != dItemNo_NONE_e) {
            link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
            actor->hurt_cooldown = 25;
        } else {
            actor->health -= 4;
            actor->hurt_cooldown = 35;
            link->seStartSystem(Z2SE_AL_DAMAGE_NORMAL);
            if (actor->health <= 0) {
                fopAcM_delete(actor);
                return 1;
            }
        }
    }

    std::vector<fopAc_ac_c*> targets;
    fopAcM_Search(collect_targets_cb, &targets);

    std::sort(targets.begin(), targets.end(), [link](fopAc_ac_c* a, fopAc_ac_c* b) {
        return fopAcM_searchActorDistanceXZ(link, a) < fopAcM_searchActorDistanceXZ(link, b);
    });

    actor->is_moving = false;
    actor->current.pos.y = link->current.pos.y;

    if (!targets.empty()) {
        fopAc_ac_c* target = targets[actor->clone_index % targets.size()];
        float dx = target->current.pos.x - actor->current.pos.x;
        float dz = target->current.pos.z - actor->current.pos.z;
        float dist = std::sqrt(dx * dx + dz * dz);

        actor->shape_angle.y = cM_atan2s(dx, dz);
        actor->current.angle.y = actor->shape_angle.y;

        if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
            fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
            if (dist < fopAcM_searchActorDistanceXZ(link, target)) {
                enemy->attention_info.position = actor->current.pos;
                enemy->shape_angle.y = cM_atan2s(-dx, -dz);
                enemy->current.angle.y = enemy->shape_angle.y;
            }
        }

        if (dist > CLONE_ATTACK_RANGE) {
            actor->is_guarding = false;
            actor->is_moving = true;

            if (dist > CLONE_ROLL_DIST && actor->roll_timer == 0 && actor->roll_cooldown == 0) {
                actor->roll_timer = CLONE_ROLL_DURATION;
                actor->roll_cooldown = 28;
                link->seStartSystem(Z2SE_AL_V_SOTOMO_ROLL);
            }

            float speed = (actor->roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
            actor->current.pos.x += (dx / dist) * speed;
            actor->current.pos.z += (dz / dist) * speed;
        } else {
            if (actor->attack_timer > 0 && !actor->is_guarding && (std::rand() % 100) < 25) {
                actor->is_guarding = true;
                actor->guard_timer = CLONE_GUARD_DURATION;
            }

            int exact_damage = get_link_exact_sword_damage();

            if (actor->attack_timer > CLONE_ATTACK_COOLDOWN - 8) {
                cXyz hit_pos = actor->current.pos;
                hit_pos.y += 65.0f;
                hit_pos.x += 95.0f * cM_ssin(actor->shape_angle.y);
                hit_pos.z += 95.0f * cM_scos(actor->shape_angle.y);

                actor->at_sph.OnAtSPrmBit(1);
                actor->at_sph.SetAtAtp(exact_damage);
                actor->at_sph.SetC(hit_pos);
                dComIfG_Ccsp()->Set(&actor->at_sph);

                if (actor->attack_timer == CLONE_ATTACK_COOLDOWN - 4 && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
                    fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
                    if (enemy->health > 0) {
                        enemy->health = std::max(0, enemy->health - exact_damage);
                        enemy->speedF = -18.0f;
                        enemy->speed.y = 12.0f;
                        link->seStartSystem(Z2SE_HIT_SWORD);
                        if (enemy->health == 0) {
                            fopAcM_delete(target);
                        }
                    }
                }
            }

            if (actor->attack_timer == 0 && !actor->is_guarding) {
                actor->current_move = choose_clone_technique(get_unlocked_hidden_skills_count());
                link->seStartSystem(Z2SE_AL_SWORD_SWING_S);
                actor->attack_timer = CLONE_ATTACK_COOLDOWN;
            }
        }
    } else {
        actor->is_guarding = false;
        float follow_dist = 110.0f + 40.0f * (float)actor->clone_index;
        float dx = link->current.pos.x - actor->current.pos.x;
        float dz = link->current.pos.z - actor->current.pos.z;
        float dist = std::sqrt(dx * dx + dz * dz);

        actor->shape_angle.y = cM_atan2s(dx, dz);
        if (dist > follow_dist) {
            actor->is_moving = true;
            if (dist > CLONE_ROLL_DIST && actor->roll_timer == 0 && actor->roll_cooldown == 0) {
                actor->roll_timer = CLONE_ROLL_DURATION;
                actor->roll_cooldown = 28;
            }
            float speed = (actor->roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
            actor->current.pos.x += (dx / dist) * speed;
            actor->current.pos.z += (dz / dist) * speed;
        }
    }

    actor->eyePos = actor->current.pos;
    actor->eyePos.y += 120.0f;
    actor->attention_info.position = actor->eyePos;

    actor->body_cyl.SetC(actor->current.pos);
    dComIfG_Ccsp()->Set(&actor->body_cyl);

    return 1;
}
static void sync_and_draw_part(J3DModel* part, J3DModel* ref_link, MtxP mtx, dKy_tevstr_c* tev) {
    if (!part) return;
    part->setBaseTRMtx(mtx);

    if (ref_link) {
        u16 src_j = ref_link->getModelData()->getJointNum();
        u16 dst_j = part->getModelData()->getJointNum();
        u16 cnt = (src_j < dst_j) ? src_j : dst_j;
        for (u16 j = 0; j < cnt; ++j) {
            MTXCopy(ref_link->getAnmMtx(j), part->getAnmMtx(j));
        }
    }

    g_env_light.setLightTevColorType_MAJI(part, tev);
    mDoExt_modelUpdateDL(part);
}

static int DarkLink_Draw(void* i_this) {
    DarkLinkActor* actor = static_cast<DarkLinkActor*>(i_this);
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!actor->models_ready || !actor->body_model) return 1;

    g_env_light.settingTevStruct(0, &actor->current.pos, &actor->tevStr);

    s16 render_angle = actor->shape_angle.y;
    float y_offset = 0.0f;
    float forward_lunge = 0.0f;

    if (actor->roll_timer > 0) {
        float progress = 1.0f - ((float)actor->roll_timer / (float)CLONE_ROLL_DURATION);
        y_offset = 20.0f * std::sin(progress * 3.14159f);
        render_angle += (s16)(progress * 65535.0f);
    } else if (actor->attack_timer > CLONE_ATTACK_COOLDOWN - 12) {
        forward_lunge = 38.0f;
        if (actor->current_move == MOVE_GREAT_SPIN) {
            render_angle += (s16)((CLONE_ATTACK_COOLDOWN - actor->attack_timer) * 0x1555);
        }
    } else if (actor->is_moving) {
        y_offset = std::abs(std::sin(actor->anim_tick * 0.35f)) * 8.0f;
    }

    if (actor->hurt_cooldown > 25) {
        forward_lunge = -25.0f;
    }

    float rx = actor->current.pos.x + forward_lunge * cM_ssin(actor->shape_angle.y);
    float rz = actor->current.pos.z + forward_lunge * cM_scos(actor->shape_angle.y);

    mDoMtx_stack_c::transS(rx, actor->current.pos.y + y_offset, rz);
    mDoMtx_stack_c::YrotM(render_angle);

    Mtx root_mtx;
    MTXCopy(mDoMtx_stack_c::get(), root_mtx);

    J3DModel* ref_link = link ? link->mpLinkModel : nullptr;
    sync_and_draw_part(actor->body_model, ref_link, root_mtx, &actor->tevStr);
    sync_and_draw_part(actor->face_model, ref_link, root_mtx, &actor->tevStr);
    sync_and_draw_part(actor->head_model, ref_link, root_mtx, &actor->tevStr);
    sync_and_draw_part(actor->hand_model, ref_link, root_mtx, &actor->tevStr);

    if (actor->sword_model) {
        mDoMtx_stack_c::copy(root_mtx);
        mDoMtx_stack_c::transM(-28.0f, 75.0f, 35.0f);
        if (actor->attack_timer > CLONE_ATTACK_COOLDOWN - 12) {
            mDoMtx_stack_c::XrotM(0x4000);
            mDoMtx_stack_c::transM(0.0f, -15.0f, 30.0f);
        }
        actor->sword_model->setBaseTRMtx(mDoMtx_stack_c::get());
        g_env_light.setLightTevColorType_MAJI(actor->sword_model, &actor->tevStr);
        mDoExt_modelUpdateDL(actor->sword_model);
    }

    if (actor->sheath_model) {
        mDoMtx_stack_c::copy(root_mtx);
        mDoMtx_stack_c::transM(0.0f, 95.0f, -18.0f);
        actor->sheath_model->setBaseTRMtx(mDoMtx_stack_c::get());
        g_env_light.setLightTevColorType_MAJI(actor->sheath_model, &actor->tevStr);
        mDoExt_modelUpdateDL(actor->sheath_model);
    }

    if (actor->shield_model) {
        mDoMtx_stack_c::copy(root_mtx);
        if (actor->is_guarding) {
            mDoMtx_stack_c::transM(0.0f, 85.0f, 42.0f);
        } else {
            mDoMtx_stack_c::transM(28.0f, 80.0f, 25.0f);
        }
        actor->shield_model->setBaseTRMtx(mDoMtx_stack_c::get());
        g_env_light.setLightTevColorType_MAJI(actor->shield_model, &actor->tevStr);
        mDoExt_modelUpdateDL(actor->shield_model);
    }

    return 1;
}

static int DarkLink_IsDelete(void*) { return 1; }
static int DarkLink_Delete(void*) { return 1; }

static actor_method_class g_dark_link_methods = {
    {
        {
            DarkLink_Create,
            DarkLink_Delete,
            DarkLink_Execute,
            DarkLink_IsDelete,
        },
        DarkLink_Draw,
    },
    {0}
};

static actor_process_profile_definition g_dark_link_profile = {
    {
        {
            LAYER_DEFAULT,
            7,
            0xFFFD,
            DARK_LINK_PROC_ID,
            &g_fpcLf_Method.base,
            sizeof(DarkLinkActor),
            0,
            0,
        },
        &g_dark_link_methods.base,
        0,
    },
    &g_dark_link_methods,
    (u32)(fopAcStts_UNK_0x40000_e | fopAcStts_CULL_e),
    fopAc_ACTOR_e,
    fopAc_CULLBOX_CUSTOM_e,
};

struct ProfileGetArgs {
    s16 profname;
};

static HookAction on_profile_get_pre(ModContext*, void*, void* args, void* ret) {
    auto* a = static_cast<ProfileGetArgs*>(args);
    if (a && a->profname == DARK_LINK_PROC_ID) {
        *static_cast<process_profile_definition**>(ret) = &g_dark_link_profile.base.base;
        return HOOK_STOP;
    }
    return HOOK_CONTINUE;
}

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
    if (mods::hook::add_pre<ProfileGetHook>(on_profile_get_pre) != MOD_OK) {
        mods::log::error("Falha ao registrar hook em fpcPf_Get");
        return MOD_ERROR;
    }
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link) return MOD_OK;

    u32 trig = mDoCPd_c::getTrig(0);
    u32 hold = mDoCPd_c::getHold(0);
    bool pressed_now = (((trig | hold) & PAD_BUTTON_LEFT) != 0) || (mDoCPd_c::getSubStickX(0) < -0.55f);

    if (pressed_now && !g_c_left_was_pressed) {
        int active_clones = 0;
        fopAcM_Search(count_clones_cb, &active_clones);

        if (active_clones < MAX_CLONES) {
            float offset_side = ((active_clones % 2 == 0) ? 1.0f : -1.0f) * (100.0f + 50.0f * (active_clones / 2));
            s16 side_angle = link->shape_angle.y + 0x4000;

            cXyz spawn_pos;
            spawn_pos.x = link->current.pos.x + offset_side * cM_ssin(side_angle);
            spawn_pos.y = link->current.pos.y;
            spawn_pos.z = link->current.pos.z + offset_side * cM_scos(side_angle);

            fopAcM_create(DARK_LINK_PROC_ID, (u32)active_clones, &spawn_pos, fopAcM_GetRoomNo(link), &link->shape_angle, nullptr, -1);
            link->seStartSystem(Z2SE_SY_CURSOR_OK);
        }
    }
    g_c_left_was_pressed = pressed_now;

    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    return MOD_OK;
}
}

