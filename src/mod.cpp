#include "mods/service.hpp"
#include "mods/svc/actor.h"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphBase/J3DDrawBuffer.h"
#include "JSystem/J3DGraphBase/J3DPacket.h"
#include "JSystem/J3DGraphBase/J3DSys.h"
#include "d/actor/d_a_alink.h"
#include "d/d_bg_s.h"
#include "d/d_bg_s_gnd_chk.h"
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

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(ActorService, svc_actor);

static constexpr int MAX_CLONES = 7;
static constexpr int MAX_TARGETS = 64;
static constexpr int CLONE_HEARTS = 16;
static constexpr int CLONE_MAX_HP = CLONE_HEARTS * 4;
static constexpr float CLONE_SCALE = 1.0f;
static constexpr float CLONE_RUN_SPEED = 18.0f;
static constexpr float CLONE_ROLL_SPEED = 26.5f;
static constexpr float CLONE_ROLL_DIST = 310.0f;
static constexpr float CLONE_ATTACK_RANGE = 165.0f;
static constexpr float CLONE_STOP_DIST = 128.0f;
static constexpr int CLONE_ATTACK_COOLDOWN = 32;
static constexpr int CLONE_ROLL_DURATION = 16;
static constexpr int CLONE_GUARD_DURATION = 22;
static constexpr int CLONE_STUN_DURATION = 40;

enum CloneMoveType {
    MOVE_BASIC_SLASH = 0,
    MOVE_SHIELD_BASH,
    MOVE_HELM_SPLITTER,
    MOVE_JUMP_STRIKE,
    MOVE_MORTAL_DRAW,
    MOVE_GREAT_SPIN
};

struct TargetList {
    fopAc_ac_c* items[MAX_TARGETS];
    int count;
};

struct DarkCloneActor;

class DarkClonePacket : public J3DPacket {
public:
    DarkCloneActor* owner = nullptr;
    void draw() override;
};

struct ClonePoseState {
    float run_blend;
    float guard_blend;
    float walk_cycle;
    float hat_vel_x;
    float hat_vel_z;
    float hat_angle_x;
    float hat_angle_z;
    float prev_pos_x;
    float prev_pos_z;
    s16 prev_yaw;
};

struct DarkCloneActor : public fopAc_ac_c {
    dCcD_Stts cc_stts;
    dCcD_Sph at_sph;
    dCcD_Sph tg_sph;
    DarkClonePacket render_packet;
    ClonePoseState pose;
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
        {0x0, {{0x0, 0x0, 0x0}, {0xD8FBFDFF, 0x3}, 0x71}},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {dCcD_SE_NONE, 0x0, 0x0, 0x0, 0x0},
        {0x0},
    },
    {
        {{0.0f, 0.0f, 0.0f}, 42.0f}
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

static bool is_actor_one_of_our_clones(fopAc_ac_c* actor) {
    if (!actor) return false;
    for (int i = 0; i < MAX_CLONES; ++i) {
        if (g_clone_ids[i] != 0 && fopAcM_SearchByID(g_clone_ids[i]) == actor) {
            return true;
        }
    }
    return false;
}

static float smooth_step(float t) {
    t = std::max(0.0f, std::min(1.0f, t));
    return t * t * (3.0f - 2.0f * t);
}

static u8 clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (u8)v;
}

static float resolve_ground_height(const cXyz& pos, float fallback_y) {
    dBgS_GndChk gnd_chk;
    cXyz check_pos(pos.x, pos.y + 180.0f, pos.z);
    gnd_chk.SetPos(&check_pos);
    float ground_y = dComIfG_Bgsp().GroundCross(&gnd_chk);
    if (ground_y > -100000.0f && std::abs(ground_y - pos.y) < 350.0f) {
        return ground_y;
    }
    return fallback_y;
}

static void gx_draw_tapered_box(
    float top_hx, float top_hz,
    float bot_hx, float bot_hz,
    float hy,
    u8 r, u8 g, u8 b, u8 a
) {
    GXColor front_col{clamp_u8(r + 7), clamp_u8(g + 7), clamp_u8(b + 9), a};
    GXColor back_col{clamp_u8(r - 6), clamp_u8(g - 6), clamp_u8(b - 7), a};
    GXColor side_col{clamp_u8(r + 2), clamp_u8(g + 2), clamp_u8(b + 4), a};
    GXColor top_col{clamp_u8(r + 10), clamp_u8(g + 10), clamp_u8(b + 13), a};

    GXSetChanMatColor(GX_COLOR0A0, front_col);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32(-top_hx,  hy,  top_hz); GXPosition3f32( top_hx,  hy,  top_hz);
    GXPosition3f32( bot_hx, -hy,  bot_hz); GXPosition3f32(-bot_hx, -hy,  bot_hz);
    GXEnd();

    GXSetChanMatColor(GX_COLOR0A0, back_col);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32( top_hx,  hy, -top_hz); GXPosition3f32(-top_hx,  hy, -top_hz);
    GXPosition3f32(-bot_hx, -hy, -bot_hz); GXPosition3f32( bot_hx, -hy, -bot_hz);
    GXEnd();

    GXSetChanMatColor(GX_COLOR0A0, side_col);
    GXBegin(GX_QUADS, GX_VTXFMT0, 8);
    GXPosition3f32(-top_hx,  hy, -top_hz); GXPosition3f32(-top_hx,  hy,  top_hz);
    GXPosition3f32(-bot_hx, -hy,  bot_hz); GXPosition3f32(-bot_hx, -hy, -bot_hz);
    GXPosition3f32( top_hx,  hy,  top_hz); GXPosition3f32( top_hx,  hy, -top_hz);
    GXPosition3f32( bot_hx, -hy, -bot_hz); GXPosition3f32( bot_hx, -hy,  bot_hz);
    GXEnd();

    GXSetChanMatColor(GX_COLOR0A0, top_col);
    GXBegin(GX_QUADS, GX_VTXFMT0, 8);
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
static void gx_draw_sculpted_limb(
    MtxP parent_mtx,
    float ox, float oy, float oz,
    s16 rx, s16 ry, s16 rz,
    float top_rx, float top_rz,
    float mid_rx, float mid_rz,
    float bot_rx, float bot_rz,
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

    static constexpr int SIDES = 14;
    static constexpr float STEP = 6.2831853f / (float)SIDES;

    for (int i = 0; i < SIDES; ++i) {
        float a0 = (float)i * STEP;
        float a1 = (float)(i + 1) * STEP;
        float amid = 0.5f * (a0 + a1);

        int shade = (int)(std::cos(amid) * 8.0f + std::sin(amid) * 3.5f);
        GXColor col_top{clamp_u8(r + shade + 3), clamp_u8(g + shade + 3), clamp_u8(b + shade + 5), a};
        GXColor col_bot{clamp_u8(r + shade - 2), clamp_u8(g + shade - 2), clamp_u8(b + shade), a};

        float s0 = std::sin(a0);
        float c0 = std::cos(a0);
        float s1 = std::sin(a1);
        float c1 = std::cos(a1);

        GXSetChanMatColor(GX_COLOR0A0, col_top);
        GXBegin(GX_QUADS, GX_VTXFMT0, 4);
        GXPosition3f32(s0 * top_rx,   hy, c0 * top_rz);
        GXPosition3f32(s1 * top_rx,   hy, c1 * top_rz);
        GXPosition3f32(s1 * mid_rx, 0.0f, c1 * mid_rz);
        GXPosition3f32(s0 * mid_rx, 0.0f, c0 * mid_rz);
        GXEnd();

        GXSetChanMatColor(GX_COLOR0A0, col_bot);
        GXBegin(GX_QUADS, GX_VTXFMT0, 4);
        GXPosition3f32(s0 * mid_rx, 0.0f, c0 * mid_rz);
        GXPosition3f32(s1 * mid_rx, 0.0f, c1 * mid_rz);
        GXPosition3f32(s1 * bot_rx,  -hy, c1 * bot_rz);
        GXPosition3f32(s0 * bot_rx,  -hy, c0 * bot_rz);
        GXEnd();
    }

    GXSetChanMatColor(GX_COLOR0A0, GXColor{clamp_u8(r + 9), clamp_u8(g + 9), clamp_u8(b + 11), a});
    GXBegin(GX_TRIANGLEFAN, GX_VTXFMT0, SIDES + 2);
    GXPosition3f32(0.0f, hy, 0.0f);
    for (int i = 0; i <= SIDES; ++i) {
        float ang = (float)i * STEP;
        GXPosition3f32(std::sin(ang) * top_rx, hy, std::cos(ang) * top_rz);
    }
    GXEnd();

    GXSetChanMatColor(GX_COLOR0A0, GXColor{clamp_u8(r - 6), clamp_u8(g - 6), clamp_u8(b - 7), a});
    GXBegin(GX_TRIANGLEFAN, GX_VTXFMT0, SIDES + 2);
    GXPosition3f32(0.0f, -hy, 0.0f);
    for (int i = SIDES; i >= 0; --i) {
        float ang = (float)i * STEP;
        GXPosition3f32(std::sin(ang) * bot_rx, -hy, std::cos(ang) * bot_rz);
    }
    GXEnd();
}

static void gx_draw_ellipsoid(
    MtxP parent_mtx,
    float ox, float oy, float oz,
    s16 rx, s16 ry, s16 rz,
    float rad_x, float rad_y, float rad_z,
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

    static constexpr int STACKS = 6;
    static constexpr int SLICES = 12;

    for (int st = 0; st < STACKS; ++st) {
        float phi0 = -1.5707963f + 3.1415926f * ((float)st / (float)STACKS);
        float phi1 = -1.5707963f + 3.1415926f * ((float)(st + 1) / (float)STACKS);
        float y0 = std::sin(phi0) * rad_y;
        float y1 = std::sin(phi1) * rad_y;
        float cphi0 = std::cos(phi0);
        float cphi1 = std::cos(phi1);

        for (int sl = 0; sl < SLICES; ++sl) {
            float th0 = 6.2831853f * ((float)sl / (float)SLICES);
            float th1 = 6.2831853f * ((float)(sl + 1) / (float)SLICES);
            float thm = 0.5f * (th0 + th1);

            int shade = (int)(std::cos(thm) * cphi1 * 8.0f + std::sin(phi1) * 6.0f);
            GXSetChanMatColor(GX_COLOR0A0, GXColor{clamp_u8(r + shade), clamp_u8(g + shade), clamp_u8(b + shade + 2), a});

            GXBegin(GX_QUADS, GX_VTXFMT0, 4);
            GXPosition3f32(std::sin(th0) * cphi1 * rad_x, y1, std::cos(th0) * cphi1 * rad_z);
            GXPosition3f32(std::sin(th1) * cphi1 * rad_x, y1, std::cos(th1) * cphi1 * rad_z);
            GXPosition3f32(std::sin(th1) * cphi0 * rad_x, y0, std::cos(th1) * cphi0 * rad_z);
            GXPosition3f32(std::sin(th0) * cphi0 * rad_x, y0, std::cos(th0) * cphi0 * rad_z);
            GXEnd();
        }
    }
}

void DarkClonePacket::draw() {
    DarkCloneActor* self = owner;
    if (!self) return;

    daAlink_c* link = daAlink_getAlinkActorClass();
    ClonePoseState& st = self->pose;

    float phase_offset = (float)self->slot_index * 1.15f;
    float idle_breath = std::sin((float)self->anim_tick * 0.075f + phase_offset);

    s16 render_angle = self->shape_angle.y;
    s16 root_pitch_x = 0;
    s16 root_wobble_z = 0;
    float pivot_y = 0.0f;
    float y_offset = 0.0f;
    float forward_lunge = 0.0f;

    bool is_hurt_flash = (self->hurt_cooldown > 18);
    int slash_elapsed = CLONE_ATTACK_COOLDOWN - self->attack_timer;
    bool is_slashing = (self->attack_timer > 0 && slash_elapsed <= 22);
    float slash_t = is_slashing ? ((float)slash_elapsed / 22.0f) : 0.0f;

    float swing_curve = 0.0f;
    if (is_slashing) {
        if (slash_t < 0.24f) {
            float k = smooth_step(slash_t / 0.24f);
            swing_curve = -0.38f * k;
        } else if (slash_t < 0.66f) {
            float k = smooth_step((slash_t - 0.24f) / 0.42f);
            swing_curve = -0.38f + 1.58f * k;
        } else {
            float k = smooth_step((slash_t - 0.66f) / 0.34f);
            swing_curve = 1.20f * (1.0f - 0.75f * k);
        }
    }

    float rb = st.run_blend;
    float gb = st.guard_blend;

    s16 torso_yaw = (s16)(std::sin(st.walk_cycle) * 2100.0f * rb);
    s16 torso_pitch = (s16)(idle_breath * 260.0f * (1.0f - rb) + 2350.0f * rb + 1100.0f * gb);
    s16 torso_roll = (s16)(std::cos(st.walk_cycle) * 950.0f * rb);
    s16 head_yaw = (s16)(std::sin((float)self->anim_tick * 0.042f + phase_offset) * 850.0f * (1.0f - rb) - torso_yaw / 2);
    s16 head_pitch = (s16)(-idle_breath * 220.0f - 1200.0f * rb);

    bool is_air_attack = false;
    float air_t = 0.0f;

    if (is_hurt_flash) {
        float hurt_prog = smooth_step((float)(38 - self->hurt_cooldown) / 20.0f);
        root_pitch_x = -3800;
        root_wobble_z = 2400;
        y_offset = 22.0f * std::sin(hurt_prog * 3.14159f);
        forward_lunge = -32.0f * std::sin(hurt_prog * 3.14159f);
    } else if (self->stunned_timer > 0) {
        root_wobble_z = (s16)(std::sin(self->anim_tick * 0.65f) * 3000.0f);
        render_angle += (s16)(std::cos(self->anim_tick * 0.45f) * 2000.0f);
    } else if (self->roll_timer > 0) {
        // Rolamento rente ao chao (sem pular para o alto)
        float progress = 1.0f - ((float)self->roll_timer / (float)CLONE_ROLL_DURATION);
        pivot_y = 48.0f;
        y_offset = -12.0f * std::sin(progress * 3.14159f);
        root_pitch_x = (s16)(progress * 65535.0f);
    } else if (is_slashing) {
        float lunge_env = std::sin(smooth_step(slash_t) * 3.14159f);
        forward_lunge = 52.0f * lunge_env;

        if (self->current_move == MOVE_GREAT_SPIN) {
            render_angle += (s16)(smooth_step(slash_t) * 65535.0f);
            torso_pitch = 1600;
        } else if (self->current_move == MOVE_HELM_SPLITTER) {
            // Racha-Cranios: salto alto parabólico (115 unidades) + giro frontal aéreo + golpe vertical descendente
            is_air_attack = true;
            air_t = slash_t;
            float jump_arc = std::sin(slash_t * 3.14159f);
            y_offset = 115.0f * jump_arc;
            forward_lunge = 68.0f * smooth_step(slash_t);
            pivot_y = 65.0f;
            if (slash_t < 0.72f) {
                float flip_k = smooth_step(slash_t / 0.72f);
                root_pitch_x = (s16)(flip_k * 65535.0f);
            } else {
                float slam_k = smooth_step((slash_t - 0.72f) / 0.28f);
                root_pitch_x = (s16)(2200.0f * (1.0f - slam_k));
            }
            torso_pitch = (s16)(-2400.0f + slash_t * 5800.0f);
        } else if (self->current_move == MOVE_JUMP_STRIKE) {
            // Corte Voador (Jump Strike): salto atlético para frente com espada erguida e corte descendente
            is_air_attack = true;
            air_t = slash_t;
            float jump_arc = std::sin(slash_t * 3.14159f);
            y_offset = 88.0f * jump_arc;
            forward_lunge = 75.0f * smooth_step(slash_t);
            root_pitch_x = (s16)(-2800.0f + slash_t * 5400.0f);
            torso_pitch = (s16)(-3200.0f + slash_t * 6400.0f);
        } else if (self->current_move == MOVE_SHIELD_BASH) {
            torso_yaw = (s16)(-swing_curve * 5800.0f);
            torso_pitch = (s16)(1200.0f + swing_curve * 1600.0f);
        } else {
            torso_yaw = (s16)(swing_curve * 7200.0f);
            torso_pitch = (s16)(800.0f + swing_curve * 2200.0f);
            head_yaw = -torso_yaw / 2;
        }
    } else {
        y_offset = std::abs(std::sin(st.walk_cycle)) * 5.8f * rb;
    }

    float scale_factor = 1.18f;
    if (link) {
        scale_factor = 1.18f * link->scale.y;
    }

    cXyz clone_pos{
        self->current.pos.x + forward_lunge * cM_ssin(self->shape_angle.y),
        self->current.pos.y + y_offset + pivot_y,
        self->current.pos.z + forward_lunge * cM_scos(self->shape_angle.y)
    };

    mDoMtx_stack_c::transS(clone_pos.x, clone_pos.y, clone_pos.z);
    mDoMtx_stack_c::ZXYrotM(root_pitch_x, render_angle, root_wobble_z);
    if (pivot_y != 0.0f) {
        mDoMtx_stack_c::transM(0.0f, -pivot_y, 0.0f);
    }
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
float run_sin = std::sin(st.walk_cycle);
float run_cos = std::cos(st.walk_cycle);
float combat_stance = std::max(gb, is_slashing ? 1.0f : 0.0f);
s16 base_stance_l = (s16)(-450.0f - 1950.0f * combat_stance);
s16 base_stance_r = (s16)( 450.0f + 2150.0f * combat_stance);
s16 base_knee = (s16)(850.0f + 1950.0f * combat_stance);
s16 left_hip_rx = base_stance_l + (s16)(run_sin * 6800.0f * rb);
s16 right_hip_rx = base_stance_r + (s16)(-run_sin * 6800.0f * rb);
s16 left_knee_rx = base_knee + (s16)(std::max(0.0f, -run_cos) * 7800.0f * rb);
s16 right_knee_rx = base_knee + (s16)(std::max(0.0f, run_cos) * 7800.0f * rb);
if (is_air_attack) {
// Pose aérea dinâmica: pernas dobradas no salto e estendidas na aterrissagem
float air_env = std::sin(air_t * 3.14159f);
left_hip_rx = (s16)(-4800.0f * air_env);
right_hip_rx = (s16)(3200.0f * air_env);
left_knee_rx = (s16)(7600.0f * air_env + 1800.0f);
right_knee_rx = (s16)(5400.0f * air_env + 1800.0f);
}
s16 left_ankle_rx = -(left_hip_rx + left_knee_rx) / 2;
s16 right_ankle_rx = -(right_hip_rx + right_knee_rx) / 2;
for (int side = -1; side <= 1; side += 2) {
float hip_x = side * 7.4f;
s16 hip_rx = (side < 0) ? left_hip_rx : right_hip_rx;
s16 knee_rx = (side < 0) ? left_knee_rx : right_knee_rx;
s16 ankle_rx = (side < 0) ? left_ankle_rx : right_ankle_rx;
mDoMtx_stack_c::copy(root_mtx);
mDoMtx_stack_c::transM(hip_x, 78.0f, 0.0f);
mDoMtx_stack_c::ZXYrotM(hip_rx, 0, side * 220);
Mtx thigh_mtx;
cMtx_copy(mDoMtx_stack_c::get(), thigh_mtx);
gx_draw_sculpted_limb(thigh_mtx, 0.0f, -16.5f, 0.0f, 0, 0, 0, 6.2f, 6.6f, 5.5f, 6.0f, 4.6f, 5.0f, 17.0f, 22, 22, 32, a);
mDoMtx_stack_c::copy(thigh_mtx);
mDoMtx_stack_c::transM(0.0f, -34.0f, 0.0f);
mDoMtx_stack_c::ZXYrotM(knee_rx, 0, 0);
Mtx shin_mtx;
cMtx_copy(mDoMtx_stack_c::get(), shin_mtx);
gx_draw_ellipsoid(shin_mtx, 0.0f, 0.0f, 0.4f, 0, 0, 0, 4.8f, 4.8f, 5.2f, 20, 20, 30, a);
gx_draw_sculpted_limb(shin_mtx, 0.0f, -4.2f, 0.0f, 0, 0, 0, 5.7f, 6.1f, 6.0f, 6.4f, 5.5f, 5.9f, 3.6f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
gx_draw_sculpted_limb(shin_mtx, 0.0f, -21.5f, 0.0f, 0, 0, 0, 5.1f, 5.5f, 4.9f, 5.4f, 4.1f, 4.5f, 15.0f, 14, 14, 20, a);
gx_draw_sculpted_limb(shin_mtx, 0.0f, -31.0f, 0.0f, 0, 0, 0, 4.4f, 4.8f, 4.5f, 4.9f, 4.4f, 4.8f, 1.4f, trim_r, trim_g, trim_b, a);
mDoMtx_stack_c::copy(shin_mtx);
mDoMtx_stack_c::transM(0.0f, -37.5f, 0.0f);
mDoMtx_stack_c::ZXYrotM(ankle_rx, 0, 0);
Mtx foot_mtx;
cMtx_copy(mDoMtx_stack_c::get(), foot_mtx);
gx_draw_ellipsoid(foot_mtx, 0.0f, -2.2f, 3.4f, 0, 0, 0, 4.6f, 3.4f, 9.2f, 12, 12, 18, a);
gx_draw_tapered_part(foot_mtx, 0.0f, -5.2f, 3.5f, 0, 0, 0, 4.7f, 9.0f, 4.9f, 9.3f, 1.2f, 8, 8, 12, a);
}
gx_draw_sculpted_limb(root_mtx, 0.0f, 85.0f, 0.0f, 0, 0, 0, 12.2f, 8.2f, 12.5f, 8.5f, 12.7f, 8.7f, 3.4f, 10, 10, 15, a);
gx_draw_part(root_mtx, 0.0f, 85.0f, 8.9f, 0, 0, 0, 3.8f, 3.8f, 0.9f, trim_r, trim_g, trim_b, a);
gx_draw_part(root_mtx, 0.0f, 85.0f, 9.3f, 0, 0, 0, 2.2f, 2.2f, 0.6f, 15, 15, 22, a);
gx_draw_sculpted_limb(root_mtx, 0.0f, 80.5f, 0.0f, 400, 0, -600, 12.8f, 8.8f, 13.0f, 9.0f, 13.1f, 9.1f, 1.6f, 16, 16, 24, a);
gx_draw_ellipsoid(root_mtx, -13.2f, 80.0f, -1.5f, 0, 0, 0, 2.8f, 4.5f, 3.8f, 15, 15, 22, a);
gx_draw_ellipsoid(root_mtx,  12.8f, 79.5f, -3.5f, 0, 0, 0, 2.5f, 4.0f, 3.4f, 15, 15, 22, a);
s16 skirt_flare = (s16)(450.0f + 700.0f * rb + (is_air_attack ? 1400.0f : 0.0f));
gx_draw_tapered_part(root_mtx, -6.6f, 69.5f, 1.8f, -skirt_flare, 0, -550, 6.2f, 7.6f, 7.8f, 9.4f, 13.5f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
gx_draw_tapered_part(root_mtx,  6.6f, 69.5f, 1.8f, -skirt_flare, 0,  550, 6.2f, 7.6f, 7.8f, 9.4f, 13.5f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
gx_draw_tapered_part(root_mtx,  0.0f, 69.5f, -4.6f, skirt_flare + 350, 0, 0, 12.2f, 4.5f, 14.8f, 5.8f, 13.5f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
mDoMtx_stack_c::copy(root_mtx);
mDoMtx_stack_c::transM(0.0f, 87.0f, 0.0f);
mDoMtx_stack_c::ZXYrotM(torso_pitch, torso_yaw, torso_roll);
Mtx chest_mtx;
cMtx_copy(mDoMtx_stack_c::get(), chest_mtx);
gx_draw_sculpted_limb(chest_mtx, 0.0f, 19.5f, 0.0f, 0, 0, 0, 15.6f, 9.8f, 13.8f, 9.0f, 11.6f, 7.8f, 19.5f, tunic_r, tunic_g, tunic_b, a);
gx_draw_tapered_part(chest_mtx, 0.0f, 34.5f, 4.5f, 0, 0, 0, 7.6f, 5.4f, 2.8f, 4.2f, 5.8f, trim_r, trim_g, trim_b, a);
gx_draw_sculpted_limb(chest_mtx, 0.0f, 40.0f, 0.0f, 0, 0, 0, 7.0f, 7.0f, 7.2f, 7.2f, 7.5f, 7.5f, 3.0f, trim_r, trim_g, trim_b, a);
gx_draw_sculpted_limb(chest_mtx, 0.0f, 19.5f, 0.0f, 0, 0, -5800, 15.9f, 10.1f, 15.9f, 10.1f, 15.9f, 10.1f, 2.2f, 10, 10, 14, a);
gx_draw_part(chest_mtx, 5.5f, 25.0f, 9.8f, 0, 0, -5800, 2.4f, 2.8f, 0.8f, trim_r, trim_g, trim_b, a);
gx_draw_sculpted_limb(chest_mtx, -2.0f, 11.0f, -11.4f, 400, 0, -5400, 3.3f, 1.9f, 2.9f, 1.7f, 2.1f, 1.3f, 36.0f, 14, 14, 22, a);
gx_draw_part(chest_mtx, -2.0f, 26.0f, -11.4f, 400, 0, -5400, 3.6f, 2.4f, 2.2f, trim_r, trim_g, trim_b, a);
gx_draw_part(chest_mtx, -2.0f, -6.0f, -11.4f, 400, 0, -5400, 2.4f, 2.8f, 1.6f, trim_r, trim_g, trim_b, a); mDoMtx_stack_c::copy(chest_mtx);
    mDoMtx_stack_c::transM(0.0f, 42.5f, 0.0f);
    mDoMtx_stack_c::ZXYrotM(head_pitch, head_yaw, 0);
    Mtx head_mtx;
    cMtx_copy(mDoMtx_stack_c::get(), head_mtx);

    gx_draw_sculpted_limb(head_mtx, 0.0f, 2.8f, 0.0f, 0, 0, 0, 4.8f, 4.8f, 5.0f, 5.0f, 5.4f, 5.4f, 4.2f, skin_r, skin_g, skin_b, a);
    gx_draw_ellipsoid(head_mtx, 0.0f, 15.8f, 0.2f, 0, 0, 0, 10.6f, 11.2f, 11.2f, skin_r, skin_g, skin_b, a);
    gx_draw_ellipsoid(head_mtx, 0.0f, 10.2f, 1.8f, 1200, 0, 0, 7.6f, 6.2f, 8.6f, skin_r, skin_g, skin_b, a);
    gx_draw_tapered_part(head_mtx, 0.0f, 12.2f, 10.4f, -1100, 0, 0, 1.0f, 1.8f, 1.6f, 2.2f, 2.4f, skin_r, skin_g, skin_b, a);
    gx_draw_part(head_mtx, 0.0f, 8.2f, 9.4f, 0, 0, 0, 2.2f, 0.5f, 0.7f, 16, 14, 22, a);

    gx_draw_tapered_part(head_mtx, -11.8f, 14.2f, -0.6f, 0, -2800,  3400, 1.0f, 1.4f, 2.6f, 2.8f, 5.6f, skin_r, skin_g, skin_b, a);
    gx_draw_tapered_part(head_mtx,  11.8f, 14.2f, -0.6f, 0,  2800, -3400, 1.0f, 1.4f, 2.6f, 2.8f, 5.6f, skin_r, skin_g, skin_b, a);

    gx_draw_part(head_mtx, -4.1f, 14.8f, 10.4f, 0, -800, -700, 2.6f, 1.5f, 0.6f, 12, 10, 16, 255);
    gx_draw_part(head_mtx,  4.1f, 14.8f, 10.4f, 0,  800,  700, 2.6f, 1.5f, 0.6f, 12, 10, 16, 255);
    gx_draw_part(head_mtx, -4.0f, 14.8f, 10.6f, 0, -800, -700, 1.6f, 1.3f, 0.6f, 255, 22, 22, 255);
    gx_draw_part(head_mtx,  4.0f, 14.8f, 10.6f, 0,  800,  700, 1.6f, 1.3f, 0.6f, 255, 22, 22, 255);
    gx_draw_part(head_mtx, -4.2f, 16.8f, 10.5f, 0, -800, -1300, 3.0f, 0.6f, 0.7f, 10, 10, 14, 255);
    gx_draw_part(head_mtx,  4.2f, 16.8f, 10.5f, 0,  800,  1300, 3.0f, 0.6f, 0.7f, 10, 10, 14, 255);

    gx_draw_tapered_part(head_mtx, -5.2f, 20.2f, 8.8f, 1800, -600, -2100, 4.6f, 2.6f, 1.4f, 1.2f, 5.4f, 14, 14, 20, a);
    gx_draw_tapered_part(head_mtx,  5.2f, 20.2f, 8.8f, 1800,  600,  2100, 4.6f, 2.6f, 1.4f, 1.2f, 5.4f, 14, 14, 20, a);
    gx_draw_tapered_part(head_mtx, -1.8f, 20.6f, 9.5f, 2100, 0, -900, 2.4f, 1.8f, 0.8f, 0.8f, 4.2f, 14, 14, 20, a);
    gx_draw_tapered_part(head_mtx, -9.6f, 12.2f, 4.0f, 400, 0, -400, 1.8f, 2.6f, 0.8f, 1.2f, 6.2f, 14, 14, 20, a);
    gx_draw_tapered_part(head_mtx,  9.6f, 12.2f, 4.0f, 400, 0,  400, 1.8f, 2.6f, 0.8f, 1.2f, 6.2f, 14, 14, 20, a);
    gx_draw_sculpted_limb(head_mtx, 0.0f, 11.0f, -7.8f, -800, 0, 0, 8.8f, 3.6f, 8.2f, 3.4f, 7.2f, 3.0f, 5.5f, 14, 14, 20, a);

    s16 hat_rx = (s16)(st.hat_angle_x - (is_air_attack ? 2800.0f * std::sin(air_t * 3.14159f) : 0.0f));
    s16 hat_rz = (s16)(st.hat_angle_z);

    mDoMtx_stack_c::copy(head_mtx);
    mDoMtx_stack_c::transM(0.0f, 22.8f, -1.2f);
    mDoMtx_stack_c::ZXYrotM(-2600 + hat_rx, 0, hat_rz);
    Mtx hat_base_mtx;
    cMtx_copy(mDoMtx_stack_c::get(), hat_base_mtx);

    gx_draw_sculpted_limb(hat_base_mtx, 0.0f, 0.0f, 0.0f, 0, 0, 0, 11.2f, 11.6f, 11.6f, 12.0f, 11.3f, 11.7f, 2.8f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
    gx_draw_sculpted_limb(hat_base_mtx, 0.0f, 5.5f, -4.5f, -2200 + hat_rx / 2, 0, hat_rz / 2, 9.2f, 9.6f, 10.2f, 10.6f, 10.8f, 11.2f, 5.2f, tunic_r, tunic_g, tunic_b, a);
    gx_draw_sculpted_limb(hat_base_mtx, 0.0f, 9.0f, -15.5f, -5800 + hat_rx, 0, hat_rz, 6.4f, 6.8f, 7.6f, 8.0f, 8.8f, 9.2f, 8.5f, tunic_r, tunic_g, tunic_b, a);
    gx_draw_sculpted_limb(hat_base_mtx, 0.0f, 8.2f, -29.0f, -8600 + hat_rx, 0, hat_rz, 3.2f, 3.5f, 4.6f, 5.0f, 6.0f, 6.4f, 8.5f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);
    gx_draw_ellipsoid(hat_base_mtx, 0.0f, 6.5f, -38.5f, -9200 + hat_rx, 0, hat_rz, 2.4f, 3.6f, 2.4f, tunic_dark_r, tunic_dark_g, tunic_dark_b, a);

    s16 l_shoulder_rx = (s16)(-2400.0f - run_sin * 4200.0f * rb);
    s16 l_shoulder_ry = 0;
    s16 l_shoulder_rz = -1400;
    s16 l_elbow_rx = (s16)(-2200.0f - 1800.0f * rb);

    if (is_slashing) {
        if (self->current_move == MOVE_HELM_SPLITTER || self->current_move == MOVE_JUMP_STRIKE) {
            // Braço ergue a espada bem acima da cabeça na subida e desce em golpe vertical fulminante
            if (slash_t < 0.45f) {
                float raise_k = smooth_step(slash_t / 0.45f);
                l_shoulder_rx = (s16)(-2400.0f - raise_k * 23000.0f);
                l_elbow_rx = (s16)(-2200.0f - raise_k * 2800.0f);
            } else {
                float slam_k = smooth_step((slash_t - 0.45f) / 0.55f);
                l_shoulder_rx = (s16)(-25400.0f + slam_k * 31000.0f);
                l_elbow_rx = (s16)(-5000.0f + slam_k * 4200.0f);
            }
        } else if (self->current_move == MOVE_GREAT_SPIN) {
            l_shoulder_rx = -11000;
            l_shoulder_rz = -12000;
            l_elbow_rx = -1200;
        } else if (self->combo_step % 2 == 1) {
            l_shoulder_rx = (s16)(6500.0f - swing_curve * 22000.0f);
            l_shoulder_ry = (s16)(9000.0f - swing_curve * 18000.0f);
            l_elbow_rx = -2500;
        } else {
            l_shoulder_rx = (s16)(-13500.0f + swing_curve * 21000.0f);
            l_shoulder_ry = (s16)(-11500.0f + swing_curve * 23000.0f);
            l_elbow_rx = (s16)(-4500.0f + swing_curve * 3200.0f);
        }
    }

    mDoMtx_stack_c::copy(chest_mtx);
    mDoMtx_stack_c::transM(17.6f, 32.5f, 0.0f);
    mDoMtx_stack_c::ZXYrotM(l_shoulder_rx, l_shoulder_ry, l_shoulder_rz);
    Mtx l_upper_arm_mtx;
    cMtx_copy(mDoMtx_stack_c::get(), l_upper_arm_mtx);

    gx_draw_ellipsoid(l_upper_arm_mtx, 0.0f, -1.5f, 0.0f, 0, 0, 0, 5.4f, 5.4f, 5.4f, tunic_r, tunic_g, tunic_b, a);
    gx_draw_sculpted_limb(l_upper_arm_mtx, 0.0f, -11.5f, 0.0f, 0, 0, 0, 4.3f, 4.3f, 4.0f, 4.0f, 3.6f, 3.6f, 8.5f, trim_r, trim_g, trim_b, a);

    mDoMtx_stack_c::copy(l_upper_arm_mtx);
    mDoMtx_stack_c::transM(0.0f, -20.5f, 0.0f);
    mDoMtx_stack_c::ZXYrotM(l_elbow_rx, 0, 0);
    Mtx l_forearm_mtx;
    cMtx_copy(mDoMtx_stack_c::get(), l_forearm_mtx);

    gx_draw_ellipsoid(l_forearm_mtx, 0.0f, 0.0f, 0.0f, 0, 0, 0, 3.7f, 3.7f, 3.7f, trim_r, trim_g, trim_b, a);
    gx_draw_sculpted_limb(l_forearm_mtx, 0.0f, -7.5f, 0.0f, 0, 0, 0, 4.0f, 4.0f, 3.8f, 3.8f, 3.5f, 3.5f, 7.5f, 14, 14, 20, a);
    gx_draw_ellipsoid(l_forearm_mtx, 0.0f, -16.5f, 0.2f, 0, 0, 0, 3.8f, 3.5f, 4.2f, 20, 20, 28, a);

    mDoMtx_stack_c::copy(l_forearm_mtx);
    mDoMtx_stack_c::transM(0.0f, -17.5f, 4.0f);
    mDoMtx_stack_c::ZXYrotM(3200, 0, 0);
    Mtx sword_mtx;
    cMtx_copy(mDoMtx_stack_c::get(), sword_mtx);

    gx_draw_ellipsoid(sword_mtx, 0.0f, 0.0f, -11.2f, 0, 0, 0, 2.5f, 2.5f, 2.5f, trim_r, trim_g, trim_b, a);
    gx_draw_sculpted_limb(sword_mtx, 0.0f, 0.0f, -3.5f, 16384, 0, 0, 1.7f, 2.0f, 1.8f, 2.1f, 1.7f, 2.0f, 6.5f, 24, 20, 42, a);
    gx_draw_part(sword_mtx, 0.0f, 0.0f, 4.5f, 0, 0, 0, 10.8f, 2.4f, 2.2f, 48, 44, 76, a);
    gx_draw_part(sword_mtx, -9.8f, 0.0f, 7.4f, 0,  3200, 0, 3.4f, 2.0f, 3.0f, 48, 44, 76, a);
    gx_draw_part(sword_mtx,  9.8f, 0.0f, 7.4f, 0, -3200, 0, 3.4f, 2.0f, 3.0f, 48, 44, 76, a);
    gx_draw_ellipsoid(sword_mtx, 0.0f, 0.0f, 5.2f, 0, 0, 0, 2.0f, 2.6f, 1.4f, 220, 40, 60, 255);
    gx_draw_tapered_part(sword_mtx, 0.0f, 0.0f, 36.0f, 0, 0, 0, 2.6f, 29.0f, 2.6f, 29.0f, 1.4f, 135, 45, 210, 255);
    gx_draw_tapered_part(sword_mtx, 0.0f, 0.0f, 70.0f, 0, 0, 0, 0.2f, 5.5f, 2.6f, 5.5f, 1.2f, 175, 70, 245, 255);

    s16 r_shoulder_rx = (s16)(-1600.0f + run_sin * 4200.0f * rb - 6200.0f * gb);
    s16 r_shoulder_ry = (s16)(1200.0f - 6000.0f * gb);
    s16 r_elbow_rx = (s16)(-2200.0f - 1600.0f * rb - 4300.0f * gb);

    if (is_slashing) {
        if (self->current_move == MOVE_SHIELD_BASH) {
            r_shoulder_rx = (s16)(-4000.0f - swing_curve * 8500.0f);
            r_shoulder_ry = (s16)(-2000.0f - swing_curve * 5500.0f);
r_elbow_rx = -4000;
} else {
r_shoulder_rx = (s16)(2200.0f + swing_curve * 3500.0f);
}
}
mDoMtx_stack_c::copy(chest_mtx);
mDoMtx_stack_c::transM(-17.6f, 32.5f, 0.0f);
mDoMtx_stack_c::ZXYrotM(r_shoulder_rx, r_shoulder_ry, 1400);
Mtx r_upper_arm_mtx;
cMtx_copy(mDoMtx_stack_c::get(), r_upper_arm_mtx);
gx_draw_ellipsoid(r_upper_arm_mtx, 0.0f, -1.5f, 0.0f, 0, 0, 0, 5.4f, 5.4f, 5.4f, tunic_r, tunic_g, tunic_b, a);
gx_draw_sculpted_limb(r_upper_arm_mtx, 0.0f, -11.5f, 0.0f, 0, 0, 0, 4.3f, 4.3f, 4.0f, 4.0f, 3.6f, 3.6f, 8.5f, trim_r, trim_g, trim_b, a);
mDoMtx_stack_c::copy(r_upper_arm_mtx);
mDoMtx_stack_c::transM(0.0f, -20.5f, 0.0f);
mDoMtx_stack_c::ZXYrotM(r_elbow_rx, 0, 0);
Mtx r_forearm_mtx;
cMtx_copy(mDoMtx_stack_c::get(), r_forearm_mtx);
gx_draw_ellipsoid(r_forearm_mtx, 0.0f, 0.0f, 0.0f, 0, 0, 0, 3.7f, 3.7f, 3.7f, trim_r, trim_g, trim_b, a);
gx_draw_sculpted_limb(r_forearm_mtx, 0.0f, -7.5f, 0.0f, 0, 0, 0, 4.0f, 4.0f, 3.8f, 3.8f, 3.5f, 3.5f, 7.5f, 14, 14, 20, a);
gx_draw_ellipsoid(r_forearm_mtx, 0.0f, -16.5f, 0.2f, 0, 0, 0, 3.8f, 3.5f, 4.2f, 20, 20, 28, a);
mDoMtx_stack_c::copy(r_forearm_mtx);
mDoMtx_stack_c::transM(-3.8f, -8.5f, 4.2f);
mDoMtx_stack_c::ZXYrotM(0, 6200, 0);
Mtx shield_mtx;
cMtx_copy(mDoMtx_stack_c::get(), shield_mtx);
gx_draw_tapered_part(shield_mtx, 0.0f,  5.0f, 0.4f, 0, 0, 0, 8.5f, 1.8f, 9.6f, 1.8f, 12.0f, 22, 28, 48, 255);
gx_draw_tapered_part(shield_mtx, 0.0f, -13.0f, 0.4f, 0, 0, 0, 9.6f, 1.8f, 3.2f, 1.8f, 11.0f, 22, 28, 48, 255);
gx_draw_tapered_part(shield_mtx, -10.8f, -3.5f, -0.8f, 0, -2400, 0, 4.5f, 1.6f, 3.2f, 1.6f, 17.5f, 22, 28, 48, 255);
gx_draw_tapered_part(shield_mtx,  10.8f, -3.5f, -0.8f, 0,  2400, 0, 4.5f, 1.6f, 3.2f, 1.6f, 17.5f, 22, 28, 48, 255);
gx_draw_tapered_part(shield_mtx, 0.0f,  5.0f, -0.2f, 0, 0, 0, 14.8f, 1.3f, 16.5f, 1.3f, 12.6f, trim_r, trim_g, trim_b, 255);
gx_draw_tapered_part(shield_mtx, 0.0f, -13.2f, -0.2f, 0, 0, 0, 16.5f, 1.3f,  4.2f, 1.3f, 11.6f, trim_r, trim_g, trim_b, 255);
gx_draw_part(shield_mtx, 0.0f, -2.5f, 2.3f, 0, 0, 0, 4.8f, 5.8f, 0.6f, 120, 35, 55, 255);
gx_draw_part(shield_mtx, 0.0f,  7.5f, 2.3f, 0, 0, 0, 3.6f, 2.6f, 0.6f, trim_r, trim_g, trim_b, 255);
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
self->pose.run_blend = 0.0f;
self->pose.guard_blend = 0.0f;
self->pose.walk_cycle = (float)self->slot_index * 1.15f;
self->pose.hat_vel_x = 0.0f;
self->pose.hat_vel_z = 0.0f;
self->pose.hat_angle_x = 0.0f;
self->pose.hat_angle_z = 0.0f;
self->pose.prev_pos_x = self->current.pos.x;
self->pose.prev_pos_z = self->current.pos.z;
self->pose.prev_yaw = self->shape_angle.y;
self->current.pos.y = resolve_ground_height(self->current.pos, self->current.pos.y);
self->cc_stts.Init(100, 0xFF, self);
self->at_sph.Set(s_at_sph_src);
self->at_sph.SetStts(&self->cc_stts);
self->tg_sph.Set(s_tg_sph_src);
self->tg_sph.SetStts(&self->cc_stts);
self->tg_sph.SetTgNoHitMark(1);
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
int r = std::rand() % 10;
if (r < 6) return MOVE_BASIC_SLASH;
if (r < 8) return MOVE_JUMP_STRIKE;
return MOVE_SHIELD_BASH;
}
int roll = std::rand() % 100;
if (roll < 30) return MOVE_BASIC_SLASH;
if (roll < 48) return MOVE_JUMP_STRIKE;
if (roll < 64 && unlocked_skills >= 2) return MOVE_SHIELD_BASH;
if (roll < 80 && unlocked_skills >= 3) return MOVE_HELM_SPLITTER;
if (roll < 92 && unlocked_skills >= 4) return MOVE_MORTAL_DRAW;
if (unlocked_skills >= 7) return MOVE_GREAT_SPIN;
return MOVE_JUMP_STRIKE;
}
static void* collect_targets_cb(void* actor_ptr, void* data) {
fopAc_ac_c* actor = (fopAc_ac_c*)actor_ptr;
if (!actor) return nullptr;
daAlink_c* local_link = daAlink_getAlinkActorClass();
if (!local_link || actor == local_link) return nullptr;
if (is_actor_one_of_our_clones(actor)) return nullptr;
float dy = std::abs(actor->current.pos.y - local_link->current.pos.y);
if (dy > 450.0f) return nullptr;
TargetList* list = (TargetList*)data;
if (list->count >= MAX_TARGETS) return nullptr;
if (fopAcM_GetGroup(actor) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = (fopEn_enemy_c*)actor;
if (enemy->health > 0 && !enemy->checkDeadFlg()) {
list->items[list->count++] = actor;
}
}
return nullptr;
}
static void update_clone_spring_animation(DarkCloneActor* self) {
ClonePoseState& st = self->pose;
float target_run = self->is_moving ? 1.0f : 0.0f;
st.run_blend += (target_run - st.run_blend) * 0.22f;
float target_guard = self->is_guarding ? 1.0f : 0.0f;
st.guard_blend += (target_guard - st.guard_blend) * 0.25f;
float step_dx = self->current.pos.x - st.prev_pos_x;
float step_dz = self->current.pos.z - st.prev_pos_z;
float moved_speed = std::sqrt(step_dx * step_dx + step_dz * step_dz);
st.walk_cycle += 0.14f + moved_speed * 0.022f;
s16 yaw_delta = (s16)(self->shape_angle.y - st.prev_yaw);
float target_hat_x = -moved_speed * 135.0f + std::sin((float)self->anim_tick * 0.18f) * 450.0f;
float target_hat_z = (float)yaw_delta * 0.35f + std::cos((float)self->anim_tick * 0.15f) * 350.0f;
st.hat_vel_x = st.hat_vel_x * 0.76f + (target_hat_x - st.hat_angle_x) * 0.14f;
st.hat_vel_z = st.hat_vel_z * 0.76f + (target_hat_z - st.hat_angle_z) * 0.14f;
st.hat_angle_x += st.hat_vel_x;
st.hat_angle_z += st.hat_vel_z;
st.prev_pos_x = self->current.pos.x;
st.prev_pos_z = self->current.pos.z;
st.prev_yaw = self->shape_angle.y;
}
static void process_clone_incoming_hits(DarkCloneActor* self, daAlink_c* local_link) {
if (!self->tg_sph.ChkTgHit()) return;
fopAc_ac_c* attacker = self->tg_sph.GetTgHitAc();
self->tg_sph.ClrTgHit();
if (!attacker || attacker == local_link || is_actor_one_of_our_clones(attacker)) {
return;
}
if (self->hurt_cooldown > 0) return;
if (self->is_guarding) {
self->hurt_cooldown = 12;
if (local_link) local_link->seStartSystem(Z2SE_HIT_SHIELD_ATTACK);
return;
}
int incoming_dmg = 4;
cCcD_Obj* hit_obj = self->tg_sph.GetTgHitObj();
if (hit_obj && hit_obj->GetAtAtp() > 0) {
incoming_dmg = hit_obj->GetAtAtp();
}
self->hp = std::max(0, self->hp - incoming_dmg);
self->hurt_cooldown = 38;
self->attack_timer = 0;
cXyz hit_pos(self->current.pos.x, self->current.pos.y + 85.0f, self->current.pos.z);
dComIfGp_setHitMark(1, self, &hit_pos, &self->shape_angle, nullptr, 0);
if (local_link) local_link->seStartSystem(Z2SE_HIT_SWORD);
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
process_clone_incoming_hits(self, link);
self->is_moving = false;
if (self->stunned_timer > 0) {
self->stunned_timer--;
self->current.pos.y = resolve_ground_height(self->current.pos, link->current.pos.y);
update_clone_spring_animation(self);
return 1;
}
TargetList targets{};
targets.count = 0;
fopAcM_Search(collect_targets_cb, &targets);
fopAc_ac_c* locked_actor = dComIfGp_getAttention()->LockonTarget(0);
if (locked_actor && locked_actor != link && !is_actor_one_of_our_clones(locked_actor) && fopAcM_GetGroup(locked_actor) == fopAc_ENEMY_e) {
fopEn_enemy_c* locked_enemy = (fopEn_enemy_c*)locked_actor;
if (!locked_enemy->checkDeadFlg() && targets.count < MAX_TARGETS) {
bool already = false;
for (int i = 0; i < targets.count; ++i) {
if (targets.items[i] == locked_actor) {
already = true;
break;
}
}
if (!already) {
targets.items[targets.count++] = locked_actor;
}
}
}
if (targets.count > 1) {
std::sort(targets.items, targets.items + targets.count, [link](fopAc_ac_c* a, fopAc_ac_c* b) {
return fopAcM_searchActorDistanceXZ(link, a) < fopAcM_searchActorDistanceXZ(link, b);
});
}
int unlocked_skills = get_unlocked_hidden_skills_count();
int exact_player_damage = get_link_exact_sword_damage();
bool is_slashing = (self->attack_timer > CLONE_ATTACK_COOLDOWN - 22);
if (targets.count > 0) {
fopAc_ac_c* target = targets.items[self->slot_index % targets.count];
float dx = target->current.pos.x - self->current.pos.x;
float dz = target->current.pos.z - self->current.pos.z;
float dist = std::sqrt(dx * dx + dz * dz);
s16 desired_yaw = cM_atan2s(dx, dz);
cLib_addCalcAngleS(&self->shape_angle.y, desired_yaw, 3, 0x1800, 0x200);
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
if (self->attack_timer == CLONE_ATTACK_COOLDOWN - 12 && fopAcM_GetGroup(target) == fopAc_ENEMY_e) {
fopEn_enemy_c* enemy = (fopEn_enemy_c*)target;
if (!enemy->checkDeadFlg()) {
cXyz hit_pos(
target->current.pos.x,
target->current.pos.y + 65.0f,
target->current.pos.z
);
if (self->current_move == MOVE_SHIELD_BASH) {
enemy->onDownFlg();
enemy->speedF = -24.0f;
enemy->speed.y = 14.0f;
dComIfGp_setHitMark(2, target, &hit_pos, &self->shape_angle, nullptr, 0);
link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
} else {
int dmg = exact_player_damage;
if (self->current_move == MOVE_HELM_SPLITTER || self->current_move == MOVE_JUMP_STRIKE) {
dmg *= 2;
}
if (enemy->health > 0) {
enemy->health = std::max(0, enemy->health - dmg);
}
enemy->speedF = -18.0f;
enemy->speed.y = 12.0f;
dComIfGp_setHitMark(1, target, &hit_pos, &self->shape_angle, nullptr, 0);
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
s16 desired_yaw = cM_atan2s(dx, dz);
cLib_addCalcAngleS(&self->shape_angle.y, desired_yaw, 3, 0x1600, 0x200);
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
float target_ground_y = resolve_ground_height(self->current.pos, link->current.pos.y);
self->current.pos.y += (target_ground_y - self->current.pos.y) * 0.45f;
update_clone_spring_animation(self);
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
spawn_pos.y = resolve_ground_height(spawn_pos, link->current.pos.y);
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
