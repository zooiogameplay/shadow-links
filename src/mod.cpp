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
#include <vector>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// =========================================================================
// CONFIGURAÇÕES DO MOD (Você pode alterar esses números aqui quando quiser)
// =========================================================================
static constexpr int MAX_CLONES = 7;                  // Máximo de clones simultâneos (1 a 7)
static constexpr int CLONE_HEARTS = 16;               // Vida em corações
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4; // 64 HP internos (4 por coração)
static constexpr float CLONE_MOVE_SPEED = 14.0f;      // Velocidade de perseguição
static constexpr float CLONE_ATTACK_RANGE = 135.0f;   // Distância para desferir golpes
static constexpr int CLONE_ATTACK_COOLDOWN = 35;      // Intervalo entre ataques (em frames)

struct LinkClone {
    bool active = false;
    int hp = CLONE_MAX_HP;
    cXyz pos;
    s16 angle_y = 0;
    int attack_timer = 0;
    int guard_timer = 0;
    bool is_guarding = false;
};

static std::vector<LinkClone> g_clones;
static bool g_c_left_was_pressed = false;

// Hook no desenho do Link para renderizar os clones e suas armas na cena 3D
DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

static bool is_c_left_pressed() {
    bool dpad_left = (mDoCPd_c::getTrig(0) & PAD_BUTTON_LEFT) != 0;
    bool cstick_left = (mDoCPd_c::getSubStickX(0) < -0.6f);
    return dpad_left || cstick_left;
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
    mods::log::info("Clone #{} invocado com {} coracoes ({} HP)!", g_clones.size(), CLONE_HEARTS, clone.hp);
}

// Busca todos os inimigos ativos na sala para divisão proporcional
static void* collect_enemy_cb(fopAc_ac_c* actor, void* data) {
    if (!actor) return nullptr;
    auto* list = static_cast<std::vector<fopAc_ac_c*>*>(data);
    if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
        fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(actor);
        if (enemy->health > 0) {
            list->push_back(actor);
        }
    }
    return nullptr;
}

static HookAction on_link_draw_pre(ModContext*, void*, void*, void*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || g_clones.empty() || !link->mpLinkModel) {
        return HOOK_CONTINUE;
    }

    // Salva a matriz original do Link antes de desenhar os clones
    Mtx orig_mtx;
    MTXCopy(link->mpLinkModel->getBaseTRMtx(), orig_mtx);

    for (const auto& clone : g_clones) {
        if (!clone.active || clone.hp <= 0) continue;

        // Monta a posição e rotação do clone no mundo 3D
        mDoMtx_stack_c::transS(clone.pos.x, clone.pos.y, clone.pos.z);
        mDoMtx_stack_c::YrotM(clone.angle_y);
        link->mpLinkModel->setBaseTRMtx(mDoMtx_stack_c::get());
        link->mpLinkModel->calc();

        // Desenha corpo, rosto, gorro e mãos do clone
        link->basicModelDraw(link->mpLinkModel);
        if (link->mpLinkFaceModel) link->basicModelDraw(link->mpLinkFaceModel);
        if (link->mpLinkHatModel)  link->basicModelDraw(link->mpLinkHatModel);
        if (link->mpLinkHandModel) link->basicModelDraw(link->mpLinkHandModel);

        // Copia a espada e o escudo atuais do Link com suas formas e cores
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

    // Restaura a matriz original do Link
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

    mods::log::info("Clones do Link Etapa 2 (Visual + Armas + Alvos Proporcionais) carregado!");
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

    // 2. Coleta todos os inimigos da área e ordena do mais próximo ao mais distante do Link
    std::vector<fopAc_ac_c*> enemies;
    fopAcM_Search(collect_enemy_cb, &enemies);

    std::sort(enemies.begin(), enemies.end(), [link](fopAc_ac_c* a, fopAc_ac_c* b) {
        return fopAcM_searchActorDistanceXZ(link, a) < fopAcM_searchActorDistanceXZ(link, b);
    });

    // 3. Atualiza cada clone com divisão proporcional de alvos
    for (size_t i = 0; i < g_clones.size(); ) {
        LinkClone& clone = g_clones[i];
        if (!clone.active || clone.hp <= 0) {
            g_clones.erase(g_clones.begin() + i);
            continue;
        }

        if (clone.attack_timer > 0) {
            clone.attack_timer--;
        }

        if (!enemies.empty()) {
            // Divisão proporcional: cada clone pega um alvo distinto; excedentes pegam os mais próximos
            fopAc_ac_c* target = enemies[i % enemies.size()];

            float dx = target->current.pos.x - clone.pos.x;
            float dz = target->current.pos.z - clone.pos.z;
            float dist = std::sqrt(dx * dx + dz * dz);

            // Gira o clone na direção do inimigo atribuído
            clone.angle_y = cM_atan2s(dx, dz);

            if (dist > CLONE_ATTACK_RANGE) {
                // Avança até o alcance de combate
                clone.pos.x += (dx / dist) * CLONE_MOVE_SPEED;
                clone.pos.z += (dz / dist) * CLONE_MOVE_SPEED;
                clone.pos.y = target->current.pos.y;
            } else if (clone.attack_timer == 0) {
                // Desfere golpe de espada e aplica dano proporcional ao poder da espada equipada
                fopEn_enemy_c* enemy = static_cast<fopEn_enemy_c*>(target);
                int sword_power = (dComIfGs_getSelectEquipSword() == dItemNo_MASTER_SWORD_e) ? 2 : 1;
                enemy->health = std::max(0, enemy->health - sword_power);
                clone.attack_timer = CLONE_ATTACK_COOLDOWN;
            }
        } else {
            // Sem inimigos na sala: acompanha o Link em formação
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
