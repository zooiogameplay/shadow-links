#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Game & J3D includes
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
#include <string>
#include <vector>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// =========================================================================
// CONFIGURAÇÕES DO MOD
// =========================================================================
static constexpr int MAX_CLONES = 7;                  // Máximo de clones simultâneos (1 a 7)
static constexpr int CLONE_HEARTS = 16;               // Vida em corações
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4; // 64 HP internos
static constexpr float CLONE_RUN_SPEED = 15.0f;       // Velocidade correndo
static constexpr float CLONE_ROLL_SPEED = 25.0f;      // Velocidade rolando para alcançar longe
static constexpr float CLONE_ROLL_DIST = 280.0f;      // Distância mínima para o clone rolar
static constexpr float CLONE_ATTACK_RANGE = 140.0f;   // Alcance de ataque
static constexpr int CLONE_ATTACK_COOLDOWN = 30;      // Intervalo entre ataques (frames)
static constexpr int CLONE_ROLL_DURATION = 18;        // Duração de cada rolamento (frames)
static constexpr int CLONE_GUARD_DURATION = 26;       // Duração da defesa (frames)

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
    bool is_guarding = false;
    bool is_moving = false;
    CloneMoveType current_move = MOVE_BASIC_SLASH;
};

static std::vector<LinkClone> g_clones;
static bool g_c_left_was_pressed = false;

// Modelos 3D exclusivos do Dark Link
static J3DModel* g_dark_body_model = nullptr;
static J3DModel* g_dark_head_model = nullptr;
static J3DModel* g_dark_face_model = nullptr;
static J3DModel* g_dark_hand_model = nullptr;
static bool g_models_loaded_attempted = false;

DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

static std::string get_appdata_mod_dir() {
    const char* appdata = std::getenv("APPDATA");
    if (!appdata) return "mods/dark_link/";
    return std::string(appdata) + "\\TwilitRealm\\Dusklight\\mods\\dark_link\\";
}

static J3DModel* load_bmd_from_disk(const char* filename, daAlink_c* link) {
    std::string full_path = get_appdata_mod_dir() + filename;
    std::ifstream file(full_path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        // Tenta também na pasta local relativa
        file.open(std::string("mods/dark_link/") + filename, std::ios::binary | std::ios::ate);
        if (!file.is_open()) {
            return nullptr;
        }
    }

    std::streamsize size = file.tellg();
    if (size <= 0) return nullptr;
    file.seekg(0, std::ios::beg);

    u8* buf = new u8[static_cast<size_t>(size)];
    if (!file.read(reinterpret_cast<char*>(buf), size)) {
        delete[] buf;
        return nullptr;
    }

    J3DModelData* model_data = J3DModelLoaderDataBase::load(buf, 0x240000);
    if (!model_data) {
        mods::log::error("Falha ao carregar J3DModelData de {}", filename);
        return nullptr;
    }

    return link->initModel(model_data, 0);
}

static void ensure_dark_link_models_loaded(daAlink_c* link) {
    if (g_models_loaded_attempted || !link) return;
    g_models_loaded_attempted = true;

    g_dark_body_model = load_bmd_from_disk("dark_body.bmd", link);
    g_dark_head_model = load_bmd_from_disk("dark_head.bmd", link);
    g_dark_face_model = load_bmd_from_disk("dark_face.bmd", link);
    g_dark_hand_model = load_bmd_from_disk("dark_hand.bmd", link);

    if (g_dark_body_model) {
        mods::log::info("Modelo 3D exclusivo do Dark Link carregado com sucesso!");
    } else {
        mods::log::info("Usando modelo sombrio padrao para os clones (coloque os .bmd em %APPDATA%\\TwilitRealm\\Dusklight\\mods\\dark_link\\ para modelo custom).");
    }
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

    link->basicModelDraw(part_model);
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
        mods::log::info("Limite maximo de {} clones atingido!", MAX_CLONES);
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
    mods::log::info("Clone #{} invocado com {} coracoes!", g_clones.size(), CLONE_HEARTS);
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

static daAlink_c::daAlink_ANM get_clone_independent_anm(const LinkClone& clone) {
    if (clone.roll_timer > 0) {
        return daAlink_c::ANM_FRONT_ROLL;
    }
    if (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 14) {
        switch (clone.current_move) {
            case MOVE_SHIELD_BASH:   return daAlink_c::ANM_SHIELD_ATTACK;
            case MOVE_HELM_SPLITTER: return daAlink_c::ANM_CUT_HEAD;
            case MOVE_MORTAL_DRAW:   return daAlink_c::ANM_CUT_MORTAL_DRAW_A;
            case MOVE_GREAT_SPIN:    return daAlink_c::ANM_CUT_TURN_LEFT;
            default:                 return daAlink_c::ANM_CUT_NM_VERTICAL;
        }
    }
    if (clone.is_guarding) {
        return daAlink_c::ANM_SMALL_GUARD;
    }
    if (clone.is_moving) {
        return daAlink_c::ANM_RUN;
    }
    return daAlink_c::ANM_WAIT;
}

static HookAction on_link_draw_pre(ModContext*, void*, void*, void*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || g_clones.empty() || !link->mpLinkModel) {
        return HOOK_CONTINUE;
    }

    ensure_dark_link_models_loaded(link);

    Mtx orig_mtx;
    MTXCopy(link->mpLinkModel->getBaseTRMtx(), orig_mtx);
    f32 orig_frame = link->mUnderFrameCtrl[0].getFrame();

    for (const auto& clone : g_clones) {
        if (!clone.active || clone.hp <= 0) continue;

        daAlink_c::daAlink_ANM clone_anm = get_clone_independent_anm(clone);
        link->setSingleAnimeBase(clone_anm);

        s16 render_angle = clone.angle_y;
        if (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 14 && clone.current_move == MOVE_GREAT_SPIN) {
            render_angle += (s16)((CLONE_ATTACK_COOLDOWN - clone.attack_timer) * 0x1999);
        }

        mDoMtx_stack_c::transS(clone.pos.x, clone.pos.y, clone.pos.z);
        mDoMtx_stack_c::YrotM(render_angle);
        link->mpLinkModel->setBaseTRMtx(mDoMtx_stack_c::get());
        link->mpLinkModel->calc();

        if (g_dark_body_model) {
            sync_and_draw_dark_part(link, g_dark_body_model, mDoMtx_stack_c::get());
        } else {
            link->basicModelDraw(link->mpLinkModel);
        }

        if (g_dark_face_model) {
            sync_and_draw_dark_part(link, g_dark_face_model, link->getHeadMtx());
        } else if (link->mpLinkFaceModel) {
            link->basicModelDraw(link->mpLinkFaceModel);
        }

        if (g_dark_head_model) {
            sync_and_draw_dark_part(link, g_dark_head_model, link->getHeadMtx());
        } else if (link->mpLinkHatModel) {
link->basicModelDraw(link->mpLinkHatModel);
}
if (g_dark_hand_model) {
sync_and_draw_dark_part(link, g_dark_hand_model, mDoMtx_stack_c::get());
} else if (link->mpLinkHandModel) {
link->basicModelDraw(link->mpLinkHandModel);
}
if (link->mSwordModel) {
link->mSwordModel->setBaseTRMtx(link->getRightItemMatrix());
link->basicModelDraw(link->mSwordModel);
}
if (link->mSheathModel) {
link->mSheathModel->setBaseTRMtx(link->getLinkBackBone1Matrix());
link->basicModelDraw(link->mSheathModel);
}
if (link->mShieldModel) {
link->mShieldModel->setBaseTRMtx(link->getLeftItemMatrix());
link->basicModelDraw(link->mShieldModel);
}
}
link->mpLinkModel->setBaseTRMtx(orig_mtx);
link->setAnimeFrame(orig_frame);
link->mpLinkModel->calc();
return HOOK_CONTINUE;
}
extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
g_clones.reserve(MAX_CLONES);
if (mods::hook::add_pre<LinkDraw>(on_link_draw_pre) != MOD_OK) {
mods::log::error("Falha ao registrar hook em daAlink_c::draw");
return MOD_ERROR;
}
mods::log::info("Clones Dark Link (7 Max / 16 Coracoes / Modelo BMD Exclusivo) ativo!");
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
int base_sword_power = (dComIfGs_getSelectEquipSword() == dItemNo_MASTER_SWORD_e) ? 2 : 1;
for (size_t i = 0; i < g_clones.size(); ) {
LinkClone& clone = g_clones[i];
if (!clone.active || clone.hp <= 0) {
g_clones.erase(g_clones.begin() + i);
continue;
}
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
if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
float dist_to_link = fopAcM_searchActorDistanceXZ(link, target);
if (dist < dist_to_link) {
enemy->attention_info.position = clone.pos;
enemy->shape_angle.y = cM_atan2s(-dx, -dz);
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
if (clone.attack_timer == 0 && !clone.is_guarding) {
clone.current_move = choose_clone_technique(unlocked_skills);
int damage = base_sword_power;
if (clone.current_move == MOVE_MORTAL_DRAW || clone.current_move == MOVE_GREAT_SPIN) {
damage *= 2;
} else if (clone.current_move == MOVE_HELM_SPLITTER) {
damage += 1;
}
if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
enemy->health = std::max(0, enemy->health - damage);
}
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
clone.roll_cooldown = 28;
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
