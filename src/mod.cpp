#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Game includes
#include "d/actor/d_a_alink.h"
#include "d/d_com_inf_game.h"
#include "m_Do/m_Do_controller_pad.h"

#include <vector>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// =========================================================================
// CONFIGURAÇÕES DO MOD (Você pode alterar esses números aqui quando quiser)
// =========================================================================
static constexpr int MAX_CLONES = 7;          // Máximo de clones simultâneos (1 a 7)
static constexpr int CLONE_HEARTS = 16;       // Vida em corações
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4; // 64 HP internos (4 por coração)

struct LinkClone {
    bool active = false;
    int hp = CLONE_MAX_HP;
    cXyz pos;
    s16 angle_y = 0;
    u16 sword_item = 0;
    u16 shield_item = 0;
    int target_index = -1;
};

static std::vector<LinkClone> g_clones;
static bool g_c_left_was_pressed = false;

static bool is_c_left_pressed() {
    // Lê tanto o D-Pad Esquerdo quanto o C-Stick para a esquerda (mapeamento Xbox)
    bool dpad_left = (mDoCPd_c::getTrig(0) & CButton::DPAD_LEFT) != 0;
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

    // Posiciona o novo clone ligeiramente ao lado do Link conforme a quantidade já invocada
    float offset_side = ((g_clones.size() % 2 == 0) ? 1.0f : -1.0f) * (90.0f + 45.0f * (g_clones.size() / 2));
    s16 side_angle = link->shape_angle.y + 0x4000;

    clone.pos.x = link->current.pos.x + offset_side * cM_ssin(side_angle);
    clone.pos.y = link->current.pos.y;
    clone.pos.z = link->current.pos.z + offset_side * cM_scos(side_angle);
    clone.angle_y = link->shape_angle.y;

    // Copia a espada e o escudo atuais do Link
    clone.sword_item = dComIfGs_getSelectEquipSword();
    clone.shield_item = dComIfGs_getSelectEquipShield();

    g_clones.push_back(clone);
    mods::log::info("Clone #{} invocado com {} coracoes ({} HP)!", g_clones.size(), CLONE_HEARTS, clone.hp);
}

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
    g_clones.reserve(MAX_CLONES);
    mods::log::info("Mod Clones do Link (Max: {} / {} Coracoes) inicializado!", MAX_CLONES, CLONE_HEARTS);
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link) {
        // Limpa os clones se sair do gameplay ou trocar de cena sem jogador ativo
        if (!g_clones.empty()) {
            g_clones.clear();
        }
        return MOD_OK;
    }

    // Detecta aperto único do botão C-Esquerdo / D-Pad Esquerdo
    bool pressed_now = is_c_left_pressed();
    if (pressed_now && !g_c_left_was_pressed) {
        spawn_single_clone(link);
    }
    g_c_left_was_pressed = pressed_now;

    // Remove clones que tiveram os 16 corações zerados
    for (size_t i = 0; i < g_clones.size(); ) {
        if (!g_clones[i].active || g_clones[i].hp <= 0) {
            g_clones.erase(g_clones.begin() + i);
        } else {
            ++i;
        }
    }

    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    g_clones.clear();
    return MOD_OK;
}
}
