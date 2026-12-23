#include "mods/service.hpp"
#include "mods/svc/actor.h"
#include "mods/svc/log.hpp"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphLoader/J3DModelLoader.h"
#include "JSystem/JKernel/JKRDvdRipper.h"
#include "JSystem/JKernel/JKRHeap.h"
#include "JSystem/JKernel/JKRMemArchive.h"
#include "d/actor/d_a_alink.h"
#include "d/d_bg_s.h"
#include "d/d_bg_s_gnd_chk.h"
#include "d/d_cc_d.h"
#include "d/d_com_inf_game.h"
#include "d/d_kankyo.h"
#include "f_op/f_op_actor_mng.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_ext.h"
#include "m_Do/m_Do_mtx.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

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
static constexpr int CLONE_ATTACK_COOLDOWN = 30;
static constexpr int CLONE_ROLL_DURATION = 16;
static constexpr int CLONE_GUARD_DURATION = 22;

static constexpr u16 JOINT_HEAD = 4;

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

struct DarkCloneActor : public fopAc_ac_c {
    J3DModel* body_model;
    J3DModel* sub_models[4];
    int sub_model_count;
    dCcD_Stts cc_stts;
    dCcD_Sph at_sph;
    dCcD_Sph tg_sph;
    int slot_index;
    int hp;
    int attack_timer;
    int roll_timer;
    int roll_cooldown;
    int guard_timer;
    int hurt_cooldown;
    int anim_tick;
    float walk_cycle;
    bool is_guarding;
    bool is_moving;
    CloneMoveType current_move;
};

static ProfileName g_clone_profile = 0;
static ActorHandle g_clone_actor_handle = 0;
static ActorId g_clone_ids[MAX_CLONES] = {0};
static daAlink_c* g_last_link_instance = nullptr;
static bool g_summon_btn_was_pressed = false;

static JKRMemArchive* g_darklnk_arc = nullptr;
static J3DModelData* g_loaded_model_datas[8] = {nullptr};
static int g_loaded_model_count = 0;
static int g_loaded_body_idx = -1;
static bool g_arc_init_attempted = false;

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

// Descompressor Yaz0 nativo -> converte DarkLnk.arc comprimido em RARC puro para JKRMemArchive
static u8* decompress_yaz0_if_needed(const u8* src, size_t src_size, size_t* out_size) {
    if (!src || src_size < 16) return nullptr;

    if (src[0] == 'Y' && src[1] == 'a' && src[2] == 'z' && src[3] == '0') {
        u32 uncompressed_size = ((u32)src[4] << 24) | ((u32)src[5] << 16) | ((u32)src[6] << 8) | (u32)src[7];
        if (uncompressed_size == 0 || uncompressed_size > 16 * 1024 * 1024) return nullptr;

        u8* dst = (u8*)JKRHeap::alloc(uncompressed_size, 32, nullptr);
        if (!dst) return nullptr;

        size_t src_pos = 16;
        size_t dst_pos = 0;
        u32 valid_bit_count = 0;
        u8 curr_code_byte = 0;

        while (dst_pos < uncompressed_size && src_pos < src_size) {
            if (valid_bit_count == 0) {
                curr_code_byte = src[src_pos++];
                valid_bit_count = 8;
            }
            if ((curr_code_byte & 0x80) != 0) {
                dst[dst_pos++] = src[src_pos++];
            } else {
                if (src_pos + 1 >= src_size) break;
                u8 byte1 = src[src_pos++];
                u8 byte2 = src[src_pos++];
                u32 dist = (((u32)(byte1 & 0x0F)) << 8) | (u32)byte2;
                size_t copy_src = dst_pos - (dist + 1);
                u32 num_bytes = (u32)(byte1 >> 4);
                if (num_bytes == 0) {
                    if (src_pos >= src_size) break;
                    num_bytes = (u32)src[src_pos++] + 0x12;
                } else {
                    num_bytes += 2;
                }
                for (u32 i = 0; i < num_bytes && dst_pos < uncompressed_size; ++i) {
                    dst[dst_pos++] = dst[copy_src++];
                }
            }
            curr_code_byte <<= 1;
            valid_bit_count--;
        }
        *out_size = uncompressed_size;
        return dst;
    }

    u8* copy = (u8*)JKRHeap::alloc(src_size, 32, nullptr);
    if (!copy) return nullptr;
    std::memcpy(copy, src, src_size);
    *out_size = src_size;
    return copy;
}

static bool read_file_bytes(const char* path, std::vector<u8>& out_buf) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 16) {
        std::fclose(f);
        return false;
    }
    out_buf.resize((size_t)sz);
    size_t read_n = std::fread(out_buf.data(), 1, (size_t)sz, f);
    std::fclose(f);
    return read_n == (size_t)sz;
}

static void ensure_darklnk_archive_loaded() {
    if (g_arc_init_attempted) return;
    g_arc_init_attempted = true;

    u8* rarc_buffer = nullptr;
    size_t rarc_size = 0;

    // 1. Tenta ler pelo VFS do DVD do Dusklight
    u32 dvd_size = 0;
    void* dvd_ptr = JKRDvdToMainRam("/res/Object/DarkLnk.arc", nullptr, EXPAND_SWITCH_UNKNOWN0, 0, nullptr, JKRDvdRipper::ALLOC_DIRECTION_FORWARD, 0, nullptr, &dvd_size);
    if (dvd_ptr && dvd_size > 16) {
        rarc_buffer = decompress_yaz0_if_needed((const u8*)dvd_ptr, (size_t)dvd_size, &rarc_size);
        JKRHeap::free(dvd_ptr, nullptr);
    }

    // 2. Fallback: tenta caminhos locais do Windows caso o VFS do .dusk use pasta relativa
    if (!rarc_buffer) {
        const char* disk_paths[] = {
            "res/Object/DarkLnk.arc",
            "mods/com.custom.clones_link/res/Object/DarkLnk.arc",
            "mods/clones_link/res/Object/DarkLnk.arc",
            "DarkLnk.arc"
        };
        std::vector<u8> file_bytes;
        for (const char* p : disk_paths) {
            if (read_file_bytes(p, file_bytes)) {
                rarc_buffer = decompress_yaz0_if_needed(file_bytes.data(), file_bytes.size(), &rarc_size);
                if (rarc_buffer) break;
            }
        }
    }

    if (!rarc_buffer || rarc_size < 32) {
        return;
    }

    g_darklnk_arc = new JKRMemArchive(rarc_buffer, (u32)rarc_size, JKRMEMBREAK_FLAG_UNKNOWN1);
    if (!g_darklnk_arc) return;

    u16 max_joints = 0;
    const char* candidate_names[] = {
        "body.bmd", "face.bmd", "hands.bmd", "head.bmd",
        "/body.bmd", "/face.bmd", "/hands.bmd", "/head.bmd",
        "bmdr/body.bmd", "bmdr/face.bmd", "bmdr/hands.bmd", "bmdr/head.bmd",
        "bmdv/body.bmd", "bmdv/face.bmd", "bmdv/hands.bmd", "bmdv/head.bmd"
    };

    for (const char* name : candidate_names) {
        if (g_loaded_model_count >= 8) break;
        void* bmd_bytes = g_darklnk_arc->getResource(name);
        if (!bmd_bytes) continue;

        J3DModelData* md = J3DModelLoaderDataBase::load(bmd_bytes, 0x00240030);
        if (!md) continue;

        u16 jnum = md->getJointNum();
        if (jnum > max_joints) {
            max_joints = jnum;
            g_loaded_body_idx = g_loaded_model_count;
        }
        g_loaded_model_datas[g_loaded_model_count++] = md;
    }

    if (g_loaded_model_count == 0) {
        for (u16 idx = 0; idx < 16 && g_loaded_model_count < 8; ++idx) {
            void* bmd_bytes = g_darklnk_arc->getIdxResource(idx);
            if (!bmd_bytes) continue;

            J3DModelData* md = J3DModelLoaderDataBase::load(bmd_bytes, 0x00240030);
            if (!md) continue;

            u16 jnum = md->getJointNum();
            if (jnum > max_joints) {
                max_joints = jnum;
                g_loaded_body_idx = g_loaded_model_count;
            }
            g_loaded_model_datas[g_loaded_model_count++] = md;
        }
    }
}

static int clone_create_heap(fopAc_ac_c* actor_ptr) {
    DarkCloneActor* self = (DarkCloneActor*)actor_ptr;
    self->body_model = nullptr;
    self->sub_model_count = 0;
    for (int i = 0; i < 4; ++i) self->sub_models[i] = nullptr;

if (g_loaded_model_count == 0 || g_loaded_body_idx < 0) return 0;
self->body_model = mDoExt_J3DModel__create(g_loaded_model_datas[g_loaded_body_idx], 0x80000, 0x11000284);
if (!self->body_model) return 0;
for (int i = 0; i < g_loaded_model_count && self->sub_model_count < 4; ++i) {
if (i == g_loaded_body_idx) continue;
J3DModel* sub = mDoExt_J3DModel__create(g_loaded_model_datas[i], 0x80000, 0x11000084);
if (sub) {
self->sub_models[self->sub_model_count++] = sub;
}
}
return 1;
}
static int clone_actor_create(void* ptr) {
DarkCloneActor* self = (DarkCloneActor*)ptr;
fopAcM_ct(self, DarkCloneActor);
ensure_darklnk_archive_loaded();
fopAcM_entrySolidHeap(self, clone_create_heap, 0xA0000);
self->slot_index = (int)(fopAcM_GetParam(self) & 0xFF);
self->hp = CLONE_MAX_HP;
self->attack_timer = 0;
self->roll_timer = 0;
self->roll_cooldown = 0;
self->guard_timer = 0;
self->hurt_cooldown = 0;
self->anim_tick = 0;
self->walk_cycle = (float)self->slot_index * 1.15f;
self->is_guarding = false;
self->is_moving = false;
self->current_move = MOVE_BASIC_SLASH;
self->current.pos.y = resolve_ground_height(self->current.pos, self->current.pos.y);
self->cc_stts.Init(100, 0xFF, self);
self->at_sph.Set(s_at_sph_src);
self->at_sph.SetStts(&self->cc_stts);
self->tg_sph.Set(s_tg_sph_src);
self->tg_sph.SetStts(&self->cc_stts);
if (self->body_model) {
fopAcM_SetMtx(self, self->body_model->getBaseTRMtx());
}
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
}static int get_link_exact_sword_damage() {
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

    TargetList targets{};
    targets.count = 0;
    fopAcM_Search(collect_targets_cb, &targets);

    fopAc_ac_c* locked_actor = dComIfGp_getAttention()->LockonTarget(0);
    if (locked_actor && locked_actor != link && !is_actor_one_of_our_clones(locked_actor) && fopAcM_GetGroup(locked_actor) == fopAc_ENEMY_e) {
        fopEn_enemy_c* locked_enemy = (fopEn_enemy_c*)locked_actor;
        if (!locked_enemy->checkDeadFlg() && targets.count < MAX_TARGETS) {
            bool already = false;
            for (int i = 0; i < targets.count; ++i) {
                if (targets.items[i] == locked_actor) { already = true; break; }
            }
            if (!already) targets.items[targets.count++] = locked_actor;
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
            if (dist < fopAcM_searchActorDistanceXZ(link, target)) {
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
                    cXyz hit_pos(target->current.pos.x, target->current.pos.y + 65.0f, target->current.pos.z);
                    if (self->current_move == MOVE_SHIELD_BASH) {
                        enemy->onDownFlg();
                        enemy->speedF = -24.0f;
                        enemy->speed.y = 14.0f;
                        dComIfGp_setHitMark(2, target, &hit_pos, &self->shape_angle, nullptr, 0);
                        link->seStartSystem(Z2SE_HIT_METAL_WEAPON);
                    } else {
                        int dmg = exact_player_damage;
                        if (self->current_move == MOVE_HELM_SPLITTER || self->current_move == MOVE_JUMP_STRIKE) dmg *= 2;
                        if (enemy->health > 0) enemy->health = std::max(0, enemy->health - dmg);
                        enemy->speedF = -18.0f;
                        enemy->speed.y = 12.0f;
                        dComIfGp_setHitMark(1, target, &hit_pos, &self->shape_angle, nullptr, 0);
                        link->seStartSystem(Z2SE_HIT_SWORD);
                        if (enemy->health == 0) enemy->onDownFlg();
                    }
                }
            }
            if (self->attack_timer == 0 && !self->is_guarding) {
                self->current_move = choose_clone_technique(unlocked_skills);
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

    float target_ground_y = resolve_ground_height(self->current.pos, link->current.pos.y);self->current.pos.y += (target_ground_y - self->current.pos.y) * 0.45f;
if (self->is_moving) self->walk_cycle += 0.34f;
if (self->body_model) {
s16 render_yaw = self->shape_angle.y;
s16 pitch_x = 0;
float jump_y = 0.0f;
float lunge = 0.0f;
if (self->roll_timer > 0) {
float prog = 1.0f - ((float)self->roll_timer / (float)CLONE_ROLL_DURATION);
pitch_x = (s16)(prog * 65535.0f);
} else if (is_slashing) {
float slash_t = (float)(CLONE_ATTACK_COOLDOWN - self->attack_timer) / 22.0f;
if (self->current_move == MOVE_HELM_SPLITTER) {
jump_y = 115.0f * std::sin(slash_t * 3.14159f);
lunge = 68.0f * smooth_step(slash_t);
if (slash_t < 0.72f) pitch_x = (s16)(smooth_step(slash_t / 0.72f) * 65535.0f);
} else if (self->current_move == MOVE_JUMP_STRIKE) {
jump_y = 88.0f * std::sin(slash_t * 3.14159f);
lunge = 75.0f * smooth_step(slash_t);
pitch_x = (s16)(-2800.0f + slash_t * 5400.0f);
} else if (self->current_move == MOVE_GREAT_SPIN) {
render_yaw += (s16)(smooth_step(slash_t) * 65535.0f);
} else {
lunge = 42.0f * std::sin(slash_t * 3.14159f);
render_yaw += (s16)(std::sin(slash_t * 3.14159f) * 7500.0f);
}
} else if (self->is_moving) {
jump_y = std::abs(std::sin(self->walk_cycle)) * 5.5f;
}
cXyz draw_pos{
self->current.pos.x + lunge * cM_ssin(self->shape_angle.y),
self->current.pos.y + jump_y,
self->current.pos.z + lunge * cM_scos(self->shape_angle.y)
};
mDoMtx_stack_c::transS(draw_pos.x, draw_pos.y + 45.0f, draw_pos.z);
mDoMtx_stack_c::ZXYrotM(pitch_x, render_yaw, 0);
mDoMtx_stack_c::transM(0.0f, -45.0f, 0.0f);
mDoMtx_stack_c::scaleM(CLONE_SCALE, CLONE_SCALE, CLONE_SCALE);
self->body_model->setBaseTRMtx(mDoMtx_stack_c::get());
self->body_model->calc();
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
if (!self->body_model) return 1;
g_env_light.settingTevStruct(0, &self->current.pos, &self->tevStr);
self->tevStr.AmbCol.r = 10;
self->tevStr.AmbCol.g = 10;
self->tevStr.AmbCol.b = 16;
self->tevStr.TevColor.r = -92;
self->tevStr.TevColor.g = -92;
self->tevStr.TevColor.b = -80;
g_env_light.setLightTevColorType_MAJI(self->body_model, &self->tevStr);
mDoExt_modelEntryDL(self->body_model);
u16 body_jnum = self->body_model->getModelData()->getJointNum();
u16 head_idx = (JOINT_HEAD < body_jnum) ? JOINT_HEAD : 0;
MtxP head_mtx = self->body_model->getAnmMtx(head_idx);
for (int i = 0; i < self->sub_model_count; ++i) {
J3DModel* sub = self->sub_models[i];
if (!sub) continue;
u16 sub_jnum = sub->getModelData()->getJointNum();
if (sub_jnum == body_jnum) {
sub->setBaseTRMtx(self->body_model->getBaseTRMtx());
for (u16 j = 0; j < sub_jnum; ++j) {
cMtx_copy(self->body_model->getAnmMtx(j), sub->getAnmMtx(j));
}
} else {
sub->setBaseTRMtx(head_mtx);
for (u16 j = 0; j < sub_jnum; ++j) {
cMtx_copy(head_mtx, sub->getAnmMtx(j));
}
}
g_env_light.setLightTevColorType_MAJI(sub, &self->tevStr);
mDoExt_modelEntryDL(sub);
}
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
