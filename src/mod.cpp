#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Game includes
#include "d/actor/d_a_alink.h"
#include "d/d_com_inf_game.h"
#include "f_op/f_op_actor_mng.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_mtx.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// =========================================================================
// CONFIGURAÇÕES DO MOD (Edite aqui para personalizar)
// =========================================================================
static constexpr int MAX_CLONES = 7;                  // Máximo de clones simultâneos (1 a 7)
static constexpr int CLONE_HEARTS = 16;               // Vida em corações
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4; // 64 HP internos (4 por coração)
static constexpr float CLONE_MOVE_SPEED = 14.5f;      // Velocidade de perseguição
static constexpr float CLONE_ATTACK_RANGE = 135.0f;   // Alcance da espada
static constexpr int CLONE_ATTACK_COOLDOWN = 32;      // Cadência de ataques (em frames)
static constexpr int CLONE_GUARD_DURATION = 28;       // Duração da postura de escudo (em frames)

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
    int guard_timer = 0;
    int hurt_cooldown = 0;
    bool is_guarding = false;
    CloneMoveType current_move = MOVE_BASIC_SLASH;
};

static std::vector<LinkClone> g_clones;
static bool g_c_left_was_pressed = false;

DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

static bool is_c_left_pressed() {
    bool dpad_left = (mDoCPd_c::getTrig(0) & PAD_BUTTON_LEFT) != 0;
    bool cstick_left = (mDoCPd_c::getSubStickX(0) < -0.6f);
    return dpad_left || cstick_left;
}

// Verifica quais Técnicas Ocultas (Hidden Skills) já foram desbloqueadas no save
static int get_unlocked_hidden_skills_count() {
    int count = 0;
    // Event bits padrão das 7 técnicas ocultas de Twilight Princess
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
    if (roll < 40) return MOVE_BASIC_SLASH;
    if (roll < 55 && unlocked_skills >= 2) return MOVE_SHIELD_BASH;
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

// Coleta inimigos vivos e outros jogadores (PvP) na sala
static void* collect_targets_cb(void* actor_ptr, void* data) {
    fopAc_ac_c* actor = static_cast<fopAc_ac_c*>(actor_ptr);
    if (!actor) return nullptr;

    daAlink_c* local_link = daAlink_getAlinkActorClass();
    if (actor == local_link) return nullptr;

    auto* list = static_cast<std::vector<fopAc_ac_c*>*>(data);

    // 1. Inimigos padrão do jogo
    if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
        fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(actor);
        if (enemy->health > 0) {
            list->push_back(actor);
        }
        return nullptr;
    }

    // 2. Outros jogadores em salas online (Twilit Essentials PvP)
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

    Mtx orig_mtx;
    MTXCopy(link->mpLinkModel->getBaseTRMtx(), orig_mtx);

    for (const auto& clone : g_clones) {
        if (!clone.active || clone.hp <= 0) continue;

        // Pequeno avanço visual durante golpes ou giro durante Great Spin
        s16 render_angle = clone.angle_y;
        float lunge = 0.0f;
        if (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 10) {
            lunge = 28.0f;
            if (clone.current_move == MOVE_GREAT_SPIN) {
                render_angle += (s16)((CLONE_ATTACK_COOLDOWN - clone.attack_timer) * 0x1999);
            }
        }

        float rx = clone.pos.x + lunge * cM_ssin(clone.angle_y);
        float rz = clone.pos.z + lunge * cM_scos(clone.angle_y);

        mDoMtx_stack_c::transS(rx, clone.pos.y, rz);
        mDoMtx_stack_c::YrotM(render_angle);
        link->mpLinkModel->setBaseTRMtx(mDoMtx_stack_c::get());
        link->mpLinkModel->calc();

        link->basicModelDraw(link->mpLinkModel);
        if (link->mpLinkFaceModel) link->basicModelDraw(link->mpLinkFaceModel);
        if (link->mpLinkHatModel)  link->basicModelDraw(link->mpLinkHatModel);
        if (link->mpLinkHandModel) link->basicModelDraw(link->mpLinkHandModel);

        // Copia exatamente as armas equipadas e cores do Link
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

    mods::log::info("Clones do Link Completo (7 Max / 16 Coracoes / Defesa + Hidden Skills) ativo!");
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

    // 1. Invoca 1 clone por aperto no C-Esquerdo / D-Pad Esquerdo
    bool pressed_now = is_c_left_pressed();
    if (pressed_now && !g_c_left_was_pressed) {
        spawn_single_clone(link);
    }
    g_c_left_was_pressed = pressed_now;

    if (g_clones.empty()) {
        return MOD_OK;
    }

    // 2. Coleta inimigos e jogadores adversários, ordenados por proximidade
    std::vector<fopAc_ac_c*> targets;
    fopAcM_Search(collect_targets_cb, &targets);

    std::sort(targets.begin(), targets.end(), [link](fopAc_ac_c* a, fopAc_ac_c* b) {
        return fopAcM_searchActorDistanceXZ(link, a) < fopAcM_searchActorDistanceXZ(link, b);
    });

    int unlocked_skills = get_unlocked_hidden_skills_count();
    int base_sword_power = (dComIfGs_getSelectEquipSword() == dItemNo_MASTER_SWORD_e) ? 2 : 1;

    // 3. Processa cada clone com divisão proporcional de alvos, defesa e técnicas
    for (size_t i = 0; i < g_clones.size(); ) {
        LinkClone& clone = g_clones[i];
        if (!clone.active || clone.hp <= 0) {
            g_clones.erase(g_clones.begin() + i);
            continue;
        }

        if (clone.attack_timer > 0) clone.attack_timer--;
        if (clone.hurt_cooldown > 0) clone.hurt_cooldown--;
        if (clone.guard_timer > 0) {
            clone.guard_timer--;
            if (clone.guard_timer == 0) {
                clone.is_guarding = false;
            }
        }

        if (!targets.empty()) {
            // Divisão proporcional: distribui 1 alvo por clone e excedentes focam nos mais próximos
            fopAc_ac_c* target = targets[i % targets.size()];

            float dx = target->current.pos.x - clone.pos.x;
            float dz = target->current.pos.z - clone.pos.z;
            float dist = std::sqrt(dx * dx + dz * dz);

            clone.angle_y = cM_atan2s(dx, dz);

            if (dist > CLONE_ATTACK_RANGE) {
                // Persegue o alvo designado
                clone.is_guarding = false;
                clone.pos.x += (dx / dist) * CLONE_MOVE_SPEED;
                clone.pos.z += (dz / dist) * CLONE_MOVE_SPEED;
                clone.pos.y = target->current.pos.y;
            } else {
                // Em combate corpo a corpo: alterna entre postura de escudo e ataques com técnicas
                if (clone.attack_timer > 0 && !clone.is_guarding && (std::rand() % 100) < 25) {
                    clone.is_guarding = true;
                    clone.guard_timer = CLONE_GUARD_DURATION;
                }

                // Simula troca de golpes quando o alvo está colado no clone
                if (dist < 85.0f && clone.hurt_cooldown == 0) {
                    if (clone.is_guarding && dComIfGs_getSelectEquipShield() != dItemNo_NONE_e) {
                        // Bloqueia com o escudo sem perder corações
                        link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
                        clone.hurt_cooldown = 30;
                    } else {
                        // Recebe 1 coração de dano (4 HP) nos seus 16 corações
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
            // Sem inimigos: acompanha o Link em formação
            clone.is_guarding = false;
            float follow_dist = 110.0f + 40.0f * (float)i;
            float dx = link->current.pos.x - clone.pos.x;
            float dz = link->current.pos.z - clone.pos.z;
            float dist = std::sqrt(dx * dx + dz * dz);

            clone.angle_y = cM_atan2s(dx, dz);
            if (dist > follow_dist) {
                clone.pos.x += (dx / dist) * CLONE_MOVE_SPEED;
                clone.pos.z += (dz / dist) * CLONE_MOVE_SPEED;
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


