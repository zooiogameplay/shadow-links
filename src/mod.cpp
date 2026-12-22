#include "mods/service.hpp"
#include "mods/svc/actor.h"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphBase/J3DDrawBuffer.h"
#include "JSystem/J3DGraphBase/J3DPacket.h"
#include "JSystem/J3DGraphBase/J3DSys.h"
#include "d/actor/d_a_alink.h"
#include "d/d_cc_d.h"
#include "d/d_com_inf_game.h"
#include "f_op/f_op_actor_mng.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_mtx.h"

#include <dolphin/gx.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(ActorService, svc_actor);

static constexpr int MAX_CLONES = 7;
static constexpr int CLONE_HEARTS = 16;
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4;
static constexpr float CLONE_SCALE = 1.0f;
static constexpr float CLONE_RUN_SPEED = 18.0f;
static constexpr float CLONE_ROLL_SPEED = 26.5f;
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

struct DarkCloneActor;

class DarkClonePacket : public J3DPacket {
public:
    DarkCloneActor* owner = nullptr;
    void draw() override;
};

struct DarkCloneActor : public fopAc_ac_c {
    dCcD_Stts cc_stts;
    dCcD_Sph at_sph;
    dCcD_Sph tg_sph;
    DarkClonePacket render_packet;
    int slot_index;
    int hp;
    int attack_timer;
    int roll_timer;
    int roll_cooldown;
    int guard_timer;
    int hurt_cooldown;
    int stunned_timer;
    int anim_tick;
    int combo_step;
    bool is_guarding;
    bool is_moving;
    CloneMoveType current_move;
};

static ProfileName g_clone_profile = 0;
static ActorHandle g_clone_actor_handle = 0;
static ActorId g_clone_ids[MAX_CLONES] = {0};
static daAlink_c* g_last_link_instance = nullptr;
static bool g_summon_btn_was_pressed = false;

static const dCcD_SrcSph s_at_sph_src = {
    {
        {0x0, {{AT_TYPE_NORMAL_SWORD, 0x2, 0x1F}, {0x0, 0x0}, 0x0}},
        {dCcD_SE_SWORD, 0x0, 0x0, 0x0, 0x0},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {0x0},
    },
    {
        {{0.0f, 0.0f, 0.0f}, 115.0f}
    }
};

static const dCcD_SrcSph s_tg_sph_src = {
    {
        {0x0, {{0x0, 0x0, 0x0}, {0xD8FBFDFF, 0x3}, 0x75}},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {dCcD_SE_METAL, 0x0, 0x0, 0x0, 0x0},
        {0x0},
    },
    {
        {{0.0f, 0.0f, 0.0f}, 45.0f}
    }
};

static void clear_all_active_clones() {
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clone_ids[i] != 0) {
            fopAc_ac_c* existing = fopAcM_SearchByID(g_clone_ids[i]);
            if (existing) {
                fopAcM_delete(existing);
            }
            g_clone_ids[i] = 0;
        }
    }
}

static void gx_draw_tapered_box(
    float top_hx, float top_hz,
    float bot_hx, float bot_hz,
    float hy,
    u8 r, u8 g, u8 b, u8 a
) {
    GXSetChanMatColor(GX_COLOR0A0, GXColor{r, g, b, a});
    GXBegin(GX_QUADS, GX_VTXFMT0, 24);
    GXPosition3f32(-top_hx,  hy,  top_hz); GXPosition3f32( top_hx,  hy,  top_hz);
    GXPosition3f32( bot_hx, -hy,  bot_hz); GXPosition3f32(-bot_hx, -hy,  bot_hz);

    GXPosition3f32( top_hx,  hy, -top_hz); GXPosition3f32(-top_hx,  hy, -top_hz);
    GXPosition3f32(-bot_hx, -hy, -bot_hz); GXPosition3f32( bot_hx, -hy, -bot_hz);

    GXPosition3f32(-top_hx,  hy, -top_hz); GXPosition3f32(-top_hx,  hy,  top_hz);
    GXPosition3f32(-bot_hx, -hy,  bot_hz); GXPosition3f32(-bot_hx, -hy, -bot_hz);

    GXPosition3f32( top_hx,  hy,  top_hz); GXPosition3f32( top_hx,  hy, -top_hz);
    GXPosition3f32( bot_hx, -hy, -bot_hz); GXPosition3f32( bot_hx, -hy,  bot_hz);

    GXPosition3f32(-top_hx,  hy, -top_hz); GXPosition3f32( top_hx,  hy, -top_hz);
    GXPosition3f32( top_hx,  hy,  top_hz); GXPosition3f32(-top_hx,  hy,  top_hz);

    GXPosition3f32(-bot_hx, -hy,  bot_hz); GXPosition3f32( bot_hx, -hy,  bot_hz);
    GXPosition3f32( bot_hx, -hy, -bot_hz); GXPosition3f32(-bot_hx, -hy, -bot_hz);
    GXEnd();
}

static void gx_draw_tapered_part(
    MtxP parent_mtx,
    float ox, float oy, float oz,
    s16 rx, s16 ry, s16 rz,
    float top_hx, float top_hz,
    float bot_hx, float bot_hz,
    float hy,
    u8 r, u8 g, u8 b, u8 a
) {
    mDoMtx_stack_c::copy(parent_mtx);
    mDoMtx_stack_c::transM(ox, oy, oz);
    if (rx != 0 || ry != 0 || rz != 0) {
        mDoMtx_stack_c::ZXYrotM(rx, ry, rz);
    }
    Mtx mv;
    cMtx_concat(j3dSys.getViewMtx(), mDoMtx_stack_c::get(), mv);
    GXLoadPosMtxImm(mv, GX_PNMTX0);
    gx_draw_tapered_box(top_hx, top_hz, bot_hx, bot_hz, hy, r, g, b, a);
}

static void gx_draw_part(
    MtxP parent_mtx,
    float ox, float oy, float oz,
    s16 rx, s16 ry, s16 rz,
    float hx, float hy, float hz,
    u8 r, u8 g, u8 b, u8 a
) {
    gx_draw_tapered_part(parent_mtx, ox, oy, oz, rx, ry, rz, hx, hz, hx, hz, hy, r, g, b, a);
}

// Desenha um prisma octogonal arredondado para membros/tronco parecerem orgânicos e não quadrados
static void gx_draw_limb_segment(
    MtxP parent_mtx,
    float ox, float oy, float oz,
    s16 rx, s16 ry, s16 rz,
    float top_rx, float top_rz,
    float bot_rx, float bot_rz,
    float hy,
    u8 r, u8 g, u8 b, u8 a
) {
    gx_draw_tapered_part(parent_mtx, ox, oy, oz, rx, ry, rz, top_rx, top_rz * 0.72f, bot_rx, bot_rz * 0.72f, hy, r, g, b, a);
    gx_draw_tapered_part(parent_mtx, ox, oy, oz, rx, ry, rz, top_rx * 0.72f, top_rz, bot_rx * 0.72f, bot_rz, hy, r, g, b, a);
}

void DarkClonePacket::draw() {
    DarkCloneActor* self = owner;
    if (!self) return;

    daAlink_c* link = daAlink_getAlinkActorClass();

    // Sincroniza o ritmo orgânico de respiração/corrida usando o timer interno + offset único do slot
    float phase_offset = (float)self->slot_index * 1.15f;
    float idle_breath = std::sin((float)self->anim_tick * 0.08f + phase_offset);

    s16 render_angle = self->shape_angle.y;
    s16 root_pitch_x = 0;
    s16 root_wobble_z = 0;
    float y_offset = 0.0f;
    float forward_lunge = 0.0f;

    bool is_hurt_flash = (self->hurt_cooldown > 18);
    int slash_elapsed = CLONE_ATTACK_COOLDOWN - self->attack_timer;
    bool is_slashing = (self->attack_timer > 0 && slash_elapsed <= 18);
    float slash_t = is_slashing ? ((float)slash_elapsed / 18.0f) : 0.0f;

    // Curva de aceleração natural de golpe (preparação -> aceleração -> impacto -> recuperação)
    float swing_curve = 0.0f;
    if (is_slashing) {
        if (slash_t < 0.25f) {
            swing_curve = -0.35f * (slash_t / 0.25f);
        } else if (slash_t < 0.65f) {
            float k = (slash_t - 0.25f) / 0.40f;
            swing_curve = -0.35f + 1.55f * std::sin(k * 1.57079f);
        } else {
            float k = (slash_t - 0.65f) / 0.35f;
            swing_curve = 1.20f * (1.0f - k * 0.65f);
        }
    }

    s16 torso_yaw = 0;
    s16 torso_pitch = (s16)(idle_breath * 280.0f);
    s16 torso_roll = 0;
    s16 head_yaw = (s16)(std::sin((float)self->anim_tick * 0.045f + phase_offset) * 900.0f);
    s16 head_pitch = (s16)(-idle_breath * 240.0f);

    if (is_hurt_flash) {
        float hurt_prog = (float)(38 - self->hurt_cooldown) / 20.0f;
        root_pitch_x = -3800;
        root_wobble_z = 2400;
        y_offset = 22.0f * std::sin(std::min(1.0f, hurt_prog) * 3.14159f);
        forward_lunge = -32.0f;
    } else if (self->stunned_timer > 0) {
        root_wobble_z = (s16)(std::sin(self->anim_tick * 0.65f) * 3000.0f);
        render_angle += (s16)(std::cos(self->anim_tick * 0.45f) * 2000.0f);
    } else if (self->roll_timer > 0) {
        float progress = 1.0f - ((float)self->roll_timer / (float)CLONE_ROLL_DURATION);
        y_offset = 26.0f * std::sin(progress * 3.14159f);
        root_pitch_x = (s16)(progress * 65535.0f);
    } else if (is_slashing) {
        forward_lunge = 46.0f * std::max(0.0f, std::sin(slash_t * 3.14159f));
        if (self->current_move == MOVE_GREAT_SPIN) {
            render_angle += (s16)(slash_t * 65535.0f);
            torso_pitch = 1600;
        } else if (self->current_move == MOVE_HELM_SPLITTER) {
            y_offset = 68.0f * std::sin(slash_t * 3.14159f);
            root_pitch_x = (s16)(slash_t * 65535.0f);
        } else if (self->current_move == MOVE_SHIELD_BASH) {
            torso_yaw = (s16)(-swing_curve * 5500.0f);
            torso_pitch = 2200;
        } else {
            torso_yaw = (s16)(swing_curve * 6800.0f);
            torso_pitch = (s16)(swing_curve * 2200.0f);
            head_yaw = -torso_yaw / 2;
        }
    } else if (self->is_moving) {
        torso_pitch = 2200;
        torso_yaw = (s16)(std::sin((float)self->anim_tick * 0.44f + phase_offset) * 1800.0f);
        torso_roll = (s16)(std::cos((float)self->anim_tick * 0.44f + phase_offset) * 900.0f);
        y_offset = std::abs(std::sin((float)self->anim_tick * 0.44f + phase_offset)) * 5.5f;
    }

    // Calibração de escala 1:1 com a altura exata do daAlink_c (1.18f = altura real do Link adulto)
    float scale_factor = 1.18f;
    if (link) {
        scale_factor = 1.18f * link->scale.y;
    }

    cXyz clone_pos{
        self->current.pos.x + forward_lunge * cM_ssin(self->shape_angle.y),
        self->current.pos.y + y_offset,
        self->current.pos.z + forward_lunge * cM_scos(self->shape_angle.y)
    };

    mDoMtx_stack_c::transS(clone_pos.x, clone_pos.y, clone_pos.z);
    mDoMtx_stack_c::ZXYrotM(root_pitch_x, render_angle, root_wobble_z);
    mDoMtx_stack_c::scaleM(scale_factor, scale_factor, scale_factor);
    Mtx root_mtx;
    cMtx_copy(mDoMtx_stack_c::get(), root_mtx);

    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetNumChans(1);
GXSetChanCtrl(GX_COLOR0A0, GX_FALSE, GX_SRC_REG, GX_SRC_REG, 0, GX_DF_NONE, GX_AF_NONE);
GXSetNumTexGens(0);
GXSetNumTevStages(1);
GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
GXSetCullMode(GX_CULL_NONE);
GXSetCurrentMtx(GX_PNMTX0);
// Mesmas cores sombrias aprovadas
u8 tunic_r = is_hurt_flash ? 160 : 18;
u8 tunic_g = 16;
u8 tunic_b = is_hurt_flash ? 24 : 28;
u8 tunic_dark_r = is_hurt_flash ? 130 : 12;
u8 tunic_dark_g = 12;
u8 tunic_dark_b = is_hurt_flash ? 18 : 19;
u8 skin_r = is_hurt_flash ? 175 : 26;
u8 skin_g = 24;
u8 skin_b = is_hurt_flash ? 30 : 34;
u8 trim_r = 42;
u8 trim_g = 42;
u8 trim_b = 58;
u8 a = 255;
float run_cycle = (float)self->anim_tick * 0.44f + phase_offset;
float run_phase = self->is_moving ? std::sin(run_cycle) : 0.0f;
float run_cos = self->is_moving ? std::cos(run_cycle) : 0.0f;
// Postura de combate: perna esquerda ligeiramente à frente e joelhos levemente flexionados
s16 base_stance_l = (is_slashing || self->is_guarding) ? -2200 : -450;
s16 base_stance_r = (is_slashing || self->is_guarding) ?  2400 :  450;
s16 base_knee = (is_slashing || self->is_guarding) ? 2600 : 850;
s16 left_hip_rx = base_stance_l + (s16)(run_phase * 6400.0f);
s16 right_hip_rx = base_stance_r + (s16)(-run_phase * 6400.0f);
s16 left_knee_rx = base_knee + (self->is_moving ? (s16)(std::max(0.0f, -run_cos) * 7200.0f) : 0);
s16 right_knee_rx = base_knee + (self->is_moving ? (s16)(std::max(0.0f, run_cos) * 7200.0f) : 0);
s16 left_ankle_rx = -(left_hip_rx + left_knee_rx) / 2;
s16 right_ankle_rx = -(right_hip_rx + right_knee_rx) / 2;
// =========================================================================
// 1. PERNAS MULTI-ARTICULADAS (QUADRIL -> COXA -> JOELHO -> CANELA -> TORNOZELO)
// =========================================================================
for (int side = -1; side <= 1; side += 2) {
float hip_x = side * 7.6f;
s16 hip_rx = (side < 0) ? left_hip_rx : right_hip_rx;
s16 knee_rx = (side < 0) ? left_knee_rx : right_knee_rx;
s16 ankle_rx = (side < 0) ? left_ankle_rx : right_ankle_rx;
mDoMtx_stack_c::copy(root_mtx);
mDoMtx_stack_c::transM(hip_x, 78.0f, 0.0f);
mDoMtx_stack_c::ZXYrotM(hip_rx, 0, side * 250);
Mtx thigh_mtx;
cMtx_copy(mDoMtx_stack_c::get(), thigh_mtx);
// Coxa octogonal arredondada
gx_draw_limb_segment(thigh_mtx, 0.0f, -16.5f, 0.0f, 0, 0, 0, 5.8f, 6.2f, 4.7f, 5.0f, 17.0f, 22, 22, 32, a);
mDoMtx_stack_c::copy(thigh_mtx);
mDoMtx_stack_c::transM(0.0f, -34.0f, 0.0f);
mDoMtx_stack_c::ZXYrotM(knee_rx, 0, 0);
Mtx shin_mtx;
cMtx_copy(mDoMtx_stack_c::get(), shin_mtx);
// Joelho + dobra da bota + cano da bota
gx_draw_limb_segment(shin_mtx, 0.0f, -3.5f, 0.0f, 0, 0, 0, 5.5f, 5.9f, 5.7f, 6.1f, 3.4f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
gx_draw_limb_segment(shin_mtx, 0.0f, -21.0f, 0.0f, 0, 0, 0, 4.9f, 5.2f, 4.2f, 4.6f, 15.5f, 14, 14, 20, a);
mDoMtx_stack_c::copy(shin_mtx);
mDoMtx_stack_c::transM(0.0f, -37.5f, 0.0f);
mDoMtx_stack_c::ZXYrotM(ankle_rx, 0, 0);
Mtx foot_mtx;
cMtx_copy(mDoMtx_stack_c::get(), foot_mtx);
// Pé articulado e solado
gx_draw_tapered_part(foot_mtx, 0.0f, -2.0f, 3.5f, 0, 0, 0, 4.3f, 7.8f, 4.7f, 9.2f, 3.2f, 12, 12, 18, a);
gx_draw_part(foot_mtx, 0.0f, -5.6f, 3.5f, 0, 0, 0, 4.9f, 1.0f, 9.4f, 8, 8, 12, a);
}
// =========================================================================
// 2. PELVE + TRONCO SUPERIOR ARTICULADO (PERMITE TORÇÃO REAL NOS GOLPES)
// =========================================================================
// Cinto largo na cintura + fivela metálica + bolsa lateral
gx_draw_limb_segment(root_mtx, 0.0f, 84.5f, 0.0f, 0, 0, 0, 12.2f, 8.2f, 12.6f, 8.6f, 3.6f, 10, 10, 15, a);
gx_draw_part(root_mtx, 0.0f, 84.5f, 8.7f, 0, 0, 0, 3.6f, 3.8f, 0.9f, trim_r, trim_g, trim_b, a);
gx_draw_part(root_mtx, -13.0f, 82.0f, -1.5f, 0, 0, 0, 2.5f, 4.2f, 3.5f, 15, 15, 22, a);
// Saiote da túnica (painéis esquerdo, direito e traseiro com abertura frontal como no TP)
s16 skirt_flare = self->is_moving ? 900 : 400;
gx_draw_tapered_part(root_mtx, -6.6f, 69.5f, 1.5f, -skirt_flare, 0, -500, 6.2f, 7.6f, 7.6f, 9.2f, 13.5f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
gx_draw_tapered_part(root_mtx,  6.6f, 69.5f, 1.5f, -skirt_flare, 0,  500, 6.2f, 7.6f, 7.6f, 9.2f, 13.5f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
gx_draw_tapered_part(root_mtx,  0.0f, 69.5f, -4.5f, skirt_flare + 300, 0, 0, 12.0f, 4.4f, 14.5f, 5.6f, 13.5f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
// Matriz articulada da coluna/tórax (gira nos ataques e inclina na corrida)
mDoMtx_stack_c::copy(root_mtx);
mDoMtx_stack_c::transM(0.0f, 87.0f, 0.0f);
mDoMtx_stack_c::ZXYrotM(torso_pitch, torso_yaw, torso_roll);
Mtx chest_mtx;
cMtx_copy(mDoMtx_stack_c::get(), chest_mtx);
// Tronco octogonal esculpido + peitoral + cota de malha em V + gola alta
gx_draw_limb_segment(chest_mtx, 0.0f, 19.0f, 0.0f, 0, 0, 0, 15.2f, 9.4f, 11.6f, 7.8f, 19.0f, tunic_r, tunic_g, tunic_b, a);
gx_draw_tapered_part(chest_mtx, 0.0f, 34.0f, 4.2f, 0, 0, 0, 7.5f, 5.2f, 3.0f, 4.2f, 5.5f, trim_r, trim_g, trim_b, a);
gx_draw_limb_segment(chest_mtx, 0.0f, 39.5f, 0.0f, 0, 0, 0, 7.0f, 7.0f, 7.4f, 7.4f, 3.0f, trim_r, trim_g, trim_b, a);
// Correia diagonal no peito + Bainha da espada nas costas
gx_draw_part(chest_mtx, 0.0f, 19.0f, 0.0f, 0, 0, -5800, 15.6f, 2.2f, 9.7f, 10, 10, 14, a);
gx_draw_tapered_part(chest_mtx, -2.0f, 11.0f, -11.2f, 400, 0, -5400, 3.2f, 1.8f, 2.2f, 1.4f, 36.0f, 14, 14, 22, a);
gx_draw_part(chest_mtx, -2.0f, 11.0f, -12.9f, 400, 0, -5400, 3.4f, 2.0f, 0.6f, trim_r, trim_g, trim_b, a);
// =========================================================================
// 3. PESCOÇO, CABEÇA HYLIAN, OLHOS VERMELHOS E GORRO EM 4 GOMOS ARTICULADOS
// =========================================================================
mDoMtx_stack_c::copy(chest_mtx);
mDoMtx_stack_c::transM(0.0f, 42.5f, 0.0f);
mDoMtx_stack_c::ZXYrotM(head_pitch, head_yaw, 0);
Mtx head_mtx;
cMtx_copy(mDoMtx_stack_c::get(), head_mtx);
gx_draw_limb_segment(head_mtx, 0.0f, 2.5f, 0.0f, 0, 0, 0, 4.9f, 4.9f, 5.3f, 5.3f, 4.0f, skin_r, skin_g, skin_b, a);
gx_draw_limb_segment(head_mtx, 0.0f, 14.5f, 0.5f, 0, 0, 0, 10.4f, 10.6f, 8.2f, 9.0f, 10.5f, skin_r, skin_g, skin_b, a);
gx_draw_part(head_mtx, 0.0f, 12.0f, 10.0f, -1200, 0, 0, 1.3f, 2.2f, 1.7f, skin_r, skin_g, skin_b, a);
// Orelhas pontudas de Hylian
gx_draw_tapered_part(head_mtx, -11.6f, 14.0f, -0.5f, 0, -2500,  3200, 1.2f, 1.5f, 2.6f, 2.8f, 5.2f, skin_r, skin_g, skin_b, a);
gx_draw_tapered_part(head_mtx,  11.6f, 14.0f, -0.5f, 0,  2500, -3200, 1.2f, 1.5f, 2.6f, 2.8f, 5.2f, skin_r, skin_g, skin_b, a);
// Olhos vermelhos brilhantes + sobrancelhas anguladas
gx_draw_part(head_mtx, -4.0f, 15.0f, 10.2f, 0, 0, -900, 2.3f, 1.3f, 0.6f, 255, 22, 22, 255);
gx_draw_part(head_mtx,  4.0f, 15.0f, 10.2f, 0, 0,  900, 2.3f, 1.3f, 0.6f, 255, 22, 22, 255);
gx_draw_part(head_mtx, -4.1f, 16.9f, 10.3f, 0, 0, -1400, 2.7f, 0.7f, 0.7f, 10, 10, 14, 255);
gx_draw_part(head_mtx,  4.1f, 16.9f, 10.3f, 0, 0,  1400, 2.7f, 0.7f, 0.7f, 10, 10, 14, 255);
// Franja e costeletas do cabelo escuro
gx_draw_tapered_part(head_mtx, -5.6f, 20.0f, 8.6f, 1800, 0, -1800, 4.2f, 2.6f, 1.8f, 1.5f, 4.8f, 14, 14, 20, a);
gx_draw_tapered_part(head_mtx,  5.6f, 20.0f, 8.6f, 1800, 0,  1800, 4.2f, 2.6f, 1.8f, 1.5f, 4.8f, 14, 14, 20, a);
gx_draw_part(head_mtx, -9.4f, 12.5f, 3.8f, 0, 0, 0, 1.6f, 5.5f, 2.4f, 14, 14, 20, a);
gx_draw_part(head_mtx,  9.4f, 12.5f, 3.8f, 0, 0, 0, 1.6f, 5.5f, 2.4f, 14, 14, 20, a);
// Gorro do Dark Link articulado (balança com o movimento e vento)
s16 hat_sway_rx = (s16)(std::sin(self->anim_tick * 0.25f + phase_offset) * 1100.0f + (self->is_moving ? -2600.0f : 0.0f));
s16 hat_sway_rz = (s16)(std::cos(self->anim_tick * 0.22f + phase_offset) * 900.0f);
mDoMtx_stack_c::copy(head_mtx);
mDoMtx_stack_c::transM(0.0f, 23.0f, -1.0f);
mDoMtx_stack_c::ZXYrotM(-2600 + hat_sway_rx, 0, hat_sway_rz);
Mtx hat_base_mtx;
cMtx_copy(mDoMtx_stack_c::get(), hat_base_mtx);
gx_draw_limb_segment(hat_base_mtx, 0.0f, 0.0f, 0.0f, 0, 0, 0, 11.2f, 11.6f, 11.4f, 11.8f, 2.6f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
gx_draw_limb_segment(hat_base_mtx, 0.0f, 5.5f, -4.5f, -2200, 0, 0, 9.0f, 9.4f, 10.6f, 11.0f, 5.2f, tunic_r, tunic_g, tunic_b, a);
gx_draw_limb_segment(hat_base_mtx, 0.0f, 9.0f, -15.5f, -5800 + hat_sway_rx, 0, hat_sway_rz, 6.2f, 6.6f, 8.6f, 9.0f, 8.5f, tunic_r, tunic_g, tunic_b, a);
gx_draw_limb_segment(hat_base_mtx, 0.0f, 8.2f, -29.0f, -8600 + hat_sway_rx, 0, hat_sway_rz, 2.0f, 2.2f, 5.6f, 6.0f, 9.0f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
// =========================================================================
// 4. BRAÇO ESQUERDO (OMBRO + COTOVELO ARTICULADOS) + MASTER SWORD
// =========================================================================
s16 l_shoulder_rx = (s16)(-2400 - run_phase * 3800.0f);
s16 l_shoulder_ry = 0;
s16 l_shoulder_rz = -1400;
s16 l_elbow_rx = self->is_moving ? -3800 : -2200;
if (is_slashing) {
if (self->current_move == MOVE_HELM_SPLITTER) {
l_shoulder_rx = (s16)(-24000 + swing_curve * 32000.0f);
l_elbow_rx = -1800;
} else if (self->current_move == MOVE_GREAT_SPIN) {
l_shoulder_rx = -11000;
l_shoulder_rz = -12000;
l_elbow_rx = -1200;
} else if (self->combo_step % 2 == 1) {
// Corte diagonal ascendente
l_shoulder_rx = (s16)(6500 - swing_curve * 22000.0f);
l_shoulder_ry = (s16)(9000 - swing_curve * 18000.0f);
l_elbow_rx = -2500;
} else {
// Corte horizontal amplo
l_shoulder_rx = (s16)(-13500 + swing_curve * 21000.0f);
l_shoulder_ry = (s16)(-11500 + swing_curve * 23000.0f);
l_elbow_rx = (s16)(-4500 + swing_curve * 3200.0f);
}
}
mDoMtx_stack_c::copy(chest_mtx);
mDoMtx_stack_c::transM(17.8f, 32.0f, 0.0f);
mDoMtx_stack_c::ZXYrotM(l_shoulder_rx, l_shoulder_ry, l_shoulder_rz);
Mtx l_upper_arm_mtx;
cMtx_copy(mDoMtx_stack_c::get(), l_upper_arm_mtx);
// Ombreira + braço superior
gx_draw_limb_segment(l_upper_arm_mtx, 0.0f, -2.5f, 0.0f, 0, 0, 0, 5.2f, 5.2f, 4.6f, 4.6f, 5.2f, tunic_r, tunic_g, tunic_b, a);
gx_draw_limb_segment(l_upper_arm_mtx, 0.0f, -12.0f, 0.0f, 0, 0, 0, 4.1f, 4.1f, 3.6f, 3.6f, 8.5f, trim_r, trim_g, trim_b, a);
// Articulação do cotovelo esquerdo -> antebraço + luva
mDoMtx_stack_c::copy(l_upper_arm_mtx);
mDoMtx_stack_c::transM(0.0f, -20.5f, 0.0f);
mDoMtx_stack_c::ZXYrotM(l_elbow_rx, 0, 0);
Mtx l_forearm_mtx;
cMtx_copy(mDoMtx_stack_c::get(), l_forearm_mtx);
gx_draw_limb_segment(l_forearm_mtx, 0.0f, -7.5f, 0.0f, 0, 0, 0, 3.9f, 3.9f, 3.5f, 3.5f, 7.5f, 14, 14, 20, a);
gx_draw_part(l_forearm_mtx, 0.0f, -16.5f, 0.0f, 0, 0, 0, 3.6f, 3.2f, 4.0f, 20, 20, 28, a);
// Master Sword na mão esquerda
mDoMtx_stack_c::copy(l_forearm_mtx);
mDoMtx_stack_c::transM(0.0f, -17.5f, 4.0f);
mDoMtx_stack_c::ZXYrotM(3200, 0, 0);
Mtx sword_mtx;
cMtx_copy(mDoMtx_stack_c::get(), sword_mtx);
gx_draw_part(sword_mtx, 0.0f, 0.0f, -11.0f, 0, 0, 0, 2.2f, 2.2f, 2.2f, trim_r, trim_g, trim_b, a);
gx_draw_part(sword_mtx, 0.0f, 0.0f, -3.5f, 0, 0, 0, 1.7f, 2.1f, 6.5f, 24, 20, 42, a);
gx_draw_part(sword_mtx, 0.0f, 0.0f, 4.5f, 0, 0, 0, 10.5f, 2.4f, 2.2f, 48, 44, 76, a);
gx_draw_part(sword_mtx, -9.5f, 0.0f, 7.2f, 0,  3200, 0, 3.2f, 2.0f, 2.8f, 48, 44, 76, a);
gx_draw_part(sword_mtx,  9.5f, 0.0f, 7.2f, 0, -3200, 0, 3.2f, 2.0f, 2.8f, 48, 44, 76, a);
gx_draw_part(sword_mtx, 0.0f, 0.0f, 5.2f, 0, 0, 0, 1.8f, 2.6f, 1.2f, 220, 40, 60, 255);
gx_draw_tapered_part(sword_mtx, 0.0f, 0.0f, 36.0f, 0, 0, 0, 2.5f, 29.0f, 2.5f, 29.0f, 1.4f, 135, 45, 210, 255);
gx_draw_tapered_part(sword_mtx, 0.0f, 0.0f, 70.0f, 0, 0, 0, 0.2f, 5.5f, 2.5f, 5.5f, 1.2f, 175, 70, 245, 255);
// =========================================================================
// 5. BRAÇO DIREITO (OMBRO + COTOVELO ARTICULADOS) + HYLIAN SHIELD
// =========================================================================
s16 r_shoulder_rx = self->is_guarding ? -7800 : (s16)(-1600 + run_phase * 3800.0f);
s16 r_shoulder_ry = self->is_guarding ? -4800 : 1200;
s16 r_elbow_rx = self->is_guarding ? -6500 : (self->is_moving ? -3600 : -2200);
if (is_slashing) {
if (self->current_move == MOVE_SHIELD_BASH) {
r_shoulder_rx = (s16)(-4000 - swing_curve * 8500.0f);
r_shoulder_ry = (s16)(-2000 - swing_curve * 5500.0f);
r_elbow_rx = -4000;
} else {
// Braço do escudo recua para equilibrar o golpe de espada
r_shoulder_rx = (s16)(2200 + swing_curve * 3500.0f);
}
}
mDoMtx_stack_c::copy(chest_mtx);
mDoMtx_stack_c::transM(-17.8f, 32.0f, 0.0f);
mDoMtx_stack_c::ZXYrotM(r_shoulder_rx, r_shoulder_ry, 1400);
Mtx r_upper_arm_mtx;
cMtx_copy(mDoMtx_stack_c::get(), r_upper_arm_mtx);
gx_draw_limb_segment(r_upper_arm_mtx, 0.0f, -2.5f, 0.0f, 0, 0, 0, 5.2f, 5.2f, 4.6f, 4.6f, 5.2f, tunic_r, tunic_g, tunic_b, a);
gx_draw_limb_segment(r_upper_arm_mtx, 0.0f, -12.0f, 0.0f, 0, 0, 0, 4.1f, 4.1f, 3.6f, 3.6f, 8.5f, trim_r, trim_g, trim_b, a);
// Articulação do cotovelo direito -> antebraço + luva + escudo
mDoMtx_stack_c::copy(r_upper_arm_mtx);
mDoMtx_stack_c::transM(0.0f, -20.5f, 0.0f);
mDoMtx_stack_c::ZXYrotM(r_elbow_rx, 0, 0);
Mtx r_forearm_mtx;
cMtx_copy(mDoMtx_stack_c::get(), r_forearm_mtx);
gx_draw_limb_segment(r_forearm_mtx, 0.0f, -7.5f, 0.0f, 0, 0, 0, 3.9f, 3.9f, 3.5f, 3.5f, 7.5f, 14, 14, 20, a);
gx_draw_part(r_forearm_mtx, 0.0f, -16.5f, 0.0f, 0, 0, 0, 3.6f, 3.2f, 4.0f, 20, 20, 28, a);
mDoMtx_stack_c::copy(r_forearm_mtx);
mDoMtx_stack_c::transM(-3.8f, -8.5f, 4.2f);
mDoMtx_stack_c::ZXYrotM(0, 6200, 0);
Mtx shield_mtx;
cMtx_copy(mDoMtx_stack_c::get(), shield_mtx);
gx_draw_tapered_part(shield_mtx, 0.0f,  5.0f, 0.0f, 0, 0, 0, 13.5f, 1.8f, 15.2f, 1.8f, 12.0f, 22, 28, 48, 255);
gx_draw_tapered_part(shield_mtx, 0.0f, -13.0f, 0.0f, 0, 0, 0, 15.2f, 1.8f,  3.5f, 1.8f, 11.0f, 22, 28, 48, 255);
gx_draw_tapered_part(shield_mtx, 0.0f,  5.0f, -0.4f, 0, 0, 0, 14.8f, 1.3f, 16.5f, 1.3f, 12.6f, trim_r, trim_g, trim_b, 255);
gx_draw_tapered_part(shield_mtx, 0.0f, -13.2f, -0.4f, 0, 0, 0, 16.5f, 1.3f,  4.2f, 1.3f, 11.6f, trim_r, trim_g, trim_b, 255);
gx_draw_part(shield_mtx, 0.0f, -2.0f, 1.9f, 0, 0, 0, 4.5f, 5.5f, 0.6f, 120, 35, 55, 255);
j3dSys.reinitGX();
GXSetNumIndStages(0);
}
static int clone_actor_create(void* ptr) {
DarkCloneActor* self = (DarkCloneActor*)ptr;
fopAcM_ct(self, DarkCloneActor);
new (&self->render_packet) DarkClonePacket();
self->render_packet.owner = self;
self->slot_index = (int)(fopAcM_GetParam(self) & 0xFF);
self->hp = CLONE_MAX_HP;
self->attack_timer = 0;
self->roll_timer = 0;
self->roll_cooldown = 0;
self->guard_timer = 0;
self->hurt_cooldown = 0;
self->stunned_timer = 0;
self->anim_tick = 0;
self->combo_step = 0;
self->is_guarding = false;
self->is_moving = false;
self->current_move = MOVE_BASIC_SLASH;
self->cc_stts.Init(100, 0xFF, self);
self->at_sph.Set(s_at_sph_src);
self->at_sph.SetStts(&self->cc_stts);
self->tg_sph.Set(s_tg_sph_src);
self->tg_sph.SetStts(&self->cc_stts);
fopAcM_OffStatus(self, fopAcStts_CULL_e | fopAcStts_UNK_0x4000_e);
fopAcM_setCullSizeBox(self, -500.0f, -200.0f, -500.0f, 500.0f, 500.0f, 500.0f);
fopAcM_setCullSizeFar(self, 10000.0f);
return cPhs_COMPLEATE_e;
}
static int clone_actor_is_delete(void*) {
return 1;
}
static int clone_actor_delete(void*) {
return 1;
}
static int get_link_exact_sword_damage() {
u16 sword = dComIfGs_getSelectEquipSword();
if (sword == dItemNo_LIGHT_SWORD_e) return 4;
if (sword == dItemNo_MASTER_SWORD_e) return 2;
return 1;
}
static bool is_summon_button_pressed() {
u32 trig = mDoCPd_c::getTrig(0);
u32 hold = mDoCPd_c::getHold(0);
return ((trig | hold) & PAD_BUTTON_LEFT) != 0;
}
static int get_unlocked_hidden_skills_count() {
int count = 0;
static const u16 skill_bits[7] = {0x2904, 0x2908, 0x2910, 0x2920, 0x2940, 0x2980, 0x2A01};
for (int i = 0; i < 7; ++i) {
if (dComIfGs_isEventBit(skill_bits[i])) count++;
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
static void* collect_targets_cb(void* actor_ptr, void* data) {
fopAc_ac_c* actor = (fopAc_ac_c*)actor_ptr;
if (!actor) return nullptr;
daAlink_c* local_link = daAlink_getAlinkActorClass();
if (!local_link || actor == local_link) return nullptr;
for (int i = 0; i < MAX_CLONES; ++i) {
if (g_clone_ids[i] != 0 && fopAcM_SearchByID(g_clone_ids[i]) == actor) {
return nullptr;
}
}
float dy = std::abs(actor->current.pos.y - local_link->current.pos.y);
if (dy > 400.0f) return nullptr;
std::vector<fopAc_ac_c*>* list = (std::vector<fopAc_ac_c*>*)data;
if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = (fopEn_enemy_c*)actor;
if (enemy->health > 0 && !enemy->checkDeadFlg()) {
list->push_back(actor);
}
return nullptr;
}
return nullptr;
}
static int clone_actor_execute(void* ptr) {
DarkCloneActor* self = (DarkCloneActor*)ptr;
daAlink_c* link = daAlink_getAlinkActorClass();
if (!link || link != g_last_link_instance || fopAcM_GetRoomNo(link) != fopAcM_GetRoomNo(self) || self->hp <= 0) {
if (self->slot_index >= 0 && self->slot_index < MAX_CLONES) {
g_clone_ids[self->slot_index] = 0;
}
fopAcM_delete(self);
return 1;
}
self->anim_tick++;
if (self->attack_timer > 0) self->attack_timer--;
if (self->roll_timer > 0) self->roll_timer--;
if (self->roll_cooldown > 0) self->roll_cooldown--;
if (self->hurt_cooldown > 0) self->hurt_cooldown--;
if (self->guard_timer > 0) {
self->guard_timer--;
if (self->guard_timer == 0) self->is_guarding = false;
}
self->is_moving = false;
self->current.pos.y = link->current.pos.y;
if (self->stunned_timer > 0) {
self->stunned_timer--;
return 1;
}
std::vector<fopAc_ac_c*> targets;
fopAcM_Search(collect_targets_cb, &targets);
fopAc_ac_c* locked_actor = dComIfGp_getAttention()->LockonTarget(0);
if (locked_actor && locked_actor != link && fopAcM_GetGroup(locked_actor) == fopAc_ENEMY_e) {
fopEn_enemy_c* locked_enemy = (fopEn_enemy_c*)locked_actor;
if (!locked_enemy->checkDeadFlg() && std::find(targets.begin(), targets.end(), locked_actor) == targets.end()) {
targets.push_back(locked_actor);
}
}
std::sort(targets.begin(), targets.end(), [link](fopAc_ac_c* a, fopAc_ac_c* b) {
return fopAcM_searchActorDistanceXZ(link, a) < fopAcM_searchActorDistanceXZ(link, b);
});
int unlocked_skills = get_unlocked_hidden_skills_count();
int exact_player_damage = get_link_exact_sword_damage();
bool is_slashing = (self->attack_timer > CLONE_ATTACK_COOLDOWN - 18);
if (!targets.empty()) {
fopAc_ac_c* target = targets[self->slot_index % targets.size()];
float dx = target->current.pos.x - self->current.pos.x;
float dz = target->current.pos.z - self->current.pos.z;
float dist = std::sqrt(dx * dx + dz * dz);
self->shape_angle.y = cM_atan2s(dx, dz);
self->current.angle.y = self->shape_angle.y;
if (fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = (fopEn_enemy_c*)target;
float dist_to_link = fopAcM_searchActorDistanceXZ(link, target);
if (dist < dist_to_link) {
enemy->attention_info.position = self->current.pos;
enemy->shape_angle.y = cM_atan2s(-dx, -dz);
enemy->current.angle.y = enemy->shape_angle.y;
}
}
if (dist > CLONE_ATTACK_RANGE) {
self->is_guarding = false;
self->is_moving = true;
if (dist > CLONE_ROLL_DIST && self->roll_timer == 0 && self->roll_cooldown == 0) {
self->roll_timer = CLONE_ROLL_DURATION;
self->roll_cooldown = 28;
link->seStartSystem(Z2SE_AL_V_SOTOMO_ROLL);
}
float current_speed = (self->roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
self->current.pos.x += (dx / dist) * current_speed;
self->current.pos.z += (dz / dist) * current_speed;
} else {
if (dist > CLONE_STOP_DIST) {
self->is_moving = true;
self->current.pos.x += (dx / dist) * (CLONE_RUN_SPEED * 0.45f);
self->current.pos.z += (dz / dist) * (CLONE_RUN_SPEED * 0.45f);
}
if (self->attack_timer > 0 && !self->is_guarding && (std::rand() % 100) < 20) {
self->is_guarding = true;
self->guard_timer = CLONE_GUARD_DURATION;
}
if (self->attack_timer == CLONE_ATTACK_COOLDOWN - 8 && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = (fopEn_enemy_c*)target;
if (!enemy->checkDeadFlg()) {
if (self->current_move == MOVE_SHIELD_BASH) {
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
if (self->attack_timer == 0 && !self->is_guarding && self->stunned_timer == 0) {
self->current_move = choose_clone_technique(unlocked_skills);
self->combo_step++;
link->seStartSystem(Z2SE_AL_SWORD_SWING_S);
self->attack_timer = CLONE_ATTACK_COOLDOWN;
}
}
} else {
self->is_guarding = false;
float follow_dist = 110.0f + 40.0f * (float)self->slot_index;
float dx = link->current.pos.x - self->current.pos.x;
float dz = link->current.pos.z - self->current.pos.z;
float dist = std::sqrt(dx * dx + dz * dz);
self->shape_angle.y = cM_atan2s(dx, dz);
self->current.angle.y = self->shape_angle.y;
if (dist > follow_dist) {
self->is_moving = true;
if (dist > CLONE_ROLL_DIST && self->roll_timer == 0 && self->roll_cooldown == 0) {
self->roll_timer = CLONE_ROLL_DURATION;
self->roll_cooldown = 28;
}
float current_speed = (self->roll_timer > 0) ? CLONE_ROLL_SPEED : CLONE_RUN_SPEED;
self->current.pos.x += (dx / dist) * current_speed;
self->current.pos.z += (dz / dist) * current_speed;
}
}
cXyz body_center{self->current.pos.x, self->current.pos.y + 70.0f, self->current.pos.z};
self->tg_sph.SetC(body_center);
dComIfG_Ccsp()->Set(&self->tg_sph);
if (is_slashing) {
cXyz sword_hit_pos{
self->current.pos.x + cM_ssin(self->shape_angle.y) * 95.0f,
self->current.pos.y + 75.0f,
self->current.pos.z + cM_scos(self->shape_angle.y) * 95.0f
};
self->at_sph.SetAtAtp(exact_player_damage);
self->at_sph.SetAtType(self->current_move == MOVE_SHIELD_BASH ? AT_TYPE_SHIELD_ATTACK : AT_TYPE_NORMAL_SWORD);
self->at_sph.SetC(sword_hit_pos);
self->at_sph.OnAtSetBit();
dComIfG_Ccsp()->Set(&self->at_sph);
} else {
self->at_sph.OffAtSetBit();
}
self->home.pos = self->current.pos;
self->eyePos = self->current.pos;
self->attention_info.position = self->current.pos;
return 1;
}
static int clone_actor_draw(void* ptr) {
DarkCloneActor* self = (DarkCloneActor*)ptr;
j3dSys.getDrawBuffer(1)->entryImm(&self->render_packet, 0x7F);
return 1;
}
static void spawn_real_clone_actor(daAlink_c* link) {
if (!svc_actor || g_clone_profile == 0) return;
int slot = -1;
for (int i = 0; i < MAX_CLONES; ++i) {
if (g_clone_ids[i] == 0 || fopAcM_SearchByID(g_clone_ids[i]) == nullptr) {
g_clone_ids[i] = 0;
slot = i;
break;
}
}
if (slot == -1) return;
float side_sign = (slot % 2 == 0) ? 1.0f : -1.0f;
float side_dist = 110.0f + 55.0f * (float)(slot / 2);
float back_dist = -45.0f * (float)(slot / 2);
s16 side_angle = link->shape_angle.y + 0x4000;
cXyz spawn_pos{
link->current.pos.x + (side_sign * side_dist * cM_ssin(side_angle)) + (back_dist * cM_ssin(link->shape_angle.y)),
link->current.pos.y,
link->current.pos.z + (side_sign * side_dist * cM_scos(side_angle)) + (back_dist * cM_scos(link->shape_angle.y))
};
ActorSpawnParams params{};
params.parameters = (uint32_t)slot;
params.argument = 0;
params.room_num = fopAcM_GetRoomNo(link);
params.position.x = spawn_pos.x;
params.position.y = spawn_pos.y;
params.position.z = spawn_pos.z;
params.angle.x = 0;
params.angle.y = link->shape_angle.y;
params.angle.z = 0;
params.scale.x = CLONE_SCALE;
params.scale.y = CLONE_SCALE;
params.scale.z = CLONE_SCALE;
ActorId new_id = 0;
if (svc_actor->create_actor(mod_ctx, g_clone_profile, &params, &new_id) == MOD_OK && new_id != 0) {
g_clone_ids[slot] = new_id;
link->seStartSystem(Z2SE_SY_CURSOR_OK);
}
}
extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
if (svc_actor) {
ActorProfileDesc desc{};
std::memcpy((char*)desc.name, "DkClone", 8);
desc.priority_group = 7;
desc.process_size = sizeof(DarkCloneActor);
desc.draw_priority = fpcDwPi_ALINK_e;
desc.status = fopAcStts_UNK_0x40000_e;
desc.group = fopAc_ACTOR_e;
desc.cull_type = 0;
desc.create_function = clone_actor_create;
desc.delete_function = clone_actor_delete;
desc.execute_function = clone_actor_execute;
desc.is_delete_function = clone_actor_is_delete;
desc.draw_function = clone_actor_draw;
if (svc_actor->register_actor(mod_ctx, &desc, &g_clone_profile, &g_clone_actor_handle) != MOD_OK) {
mods::log::error("Falha ao registrar DarkCloneActor no ActorService");
return MOD_ERROR;
}
}
return MOD_OK;
}
MOD_EXPORT ModResult mod_update(ModError*) {
daAlink_c* link = daAlink_getAlinkActorClass();
if (!link) {
if (g_last_link_instance != nullptr) {
clear_all_active_clones();
g_last_link_instance = nullptr;
}
return MOD_OK;
}
if (link != g_last_link_instance) {
clear_all_active_clones();
g_last_link_instance = link;
}
bool pressed_now = is_summon_button_pressed();
if (pressed_now && !g_summon_btn_was_pressed) {
spawn_real_clone_actor(link);
}
g_summon_btn_was_pressed = pressed_now;
return MOD_OK;
}
MOD_EXPORT ModResult mod_shutdown(ModError*) {
clear_all_active_clones();
if (svc_actor && g_clone_actor_handle != 0) {
svc_actor->unregister_actor(mod_ctx, g_clone_actor_handle);
g_clone_actor_handle = 0;
}
return MOD_OK;
}
}
