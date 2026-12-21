static HookAction on_link_draw_pre(ModContext*, void*, void*, void*) {
    daAlink_c* link = daAlink_getAlinkActorClass();
    if (!link || get_active_clone_count() == 0 || !link->mpLinkModel) {
        return HOOK_CONTINUE;
    }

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

    for (int i = 0; i < MAX_CLONES; ++i) {
        const LinkClone& clone = g_clones[i];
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

        // Desenha o corpo completo do clone (corpo, cabeça, rosto e mãos) usando modelDraw nativo
        link->mpLinkModel->setBaseTRMtx(clone_root_mtx);
        link->setWaterDropColor(&dark_tint);
        link->modelDraw(link->mpLinkModel, 0);
        if (link->mpLinkFaceModel) link->modelDraw(link->mpLinkFaceModel, 0);
        if (link->mpLinkHatModel)  link->modelDraw(link->mpLinkHatModel, 0);
        if (link->mpLinkHandModel) link->modelDraw(link->mpLinkHandModel, 0);
        link->setWaterDropColor(&normal_tint);

        // Desenha espada, bainha e escudo do clone (que já apareceram perfeitamente!)
        if (link->mSwordModel) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(-28.0f, 75.0f, 35.0f);
            if (clone.attack_timer > CLONE_ATTACK_COOLDOWN - 12) {
                mDoMtx_stack_c::XrotM(0x4000);
            }
            link->mSwordModel->setBaseTRMtx(mDoMtx_stack_c::get());
            mDoExt_modelUpdateDL(link->mSwordModel);
        }

        if (link->mSheathModel) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(0.0f, 95.0f, -18.0f);
            link->mSheathModel->setBaseTRMtx(mDoMtx_stack_c::get());
            mDoExt_modelUpdateDL(link->mSheathModel);
        }

        if (link->mShieldModel) {
            mDoMtx_stack_c::copy(clone_root_mtx);
            mDoMtx_stack_c::transM(28.0f, 80.0f, 25.0f);
            link->mShieldModel->setBaseTRMtx(mDoMtx_stack_c::get());
            mDoExt_modelUpdateDL(link->mShieldModel);
        }
    }

    link->setWaterDropColor(&normal_tint);
    link->mpLinkModel->setBaseTRMtx(orig_link_mtx);
    if (link->mSwordModel)  link->mSwordModel->setBaseTRMtx(orig_sword_mtx);
    if (link->mSheathModel) link->mSheathModel->setBaseTRMtx(orig_sheath_mtx);
    if (link->mShieldModel) link->mShieldModel->setBaseTRMtx(orig_shield_mtx);

    return HOOK_CONTINUE;
}
