/* A stop, hide and resume are updates to one label. A reused id starts from its own anchor. */
static void motion_update(uint32_t generation, float speed, bool remove) {
    uint8_t buf[128];
    sizeBuf_t sb = { .data = buf, .maxsize = sizeof(buf) };
    MSG_WriteByte(&sb, TE_TEXT_TAG);
    MSG_WriteShort(&sb, 4);
    MSG_WriteLong(&sb, generation);
    MSG_WriteByte(&sb, !remove);
    if (!remove) {
        MSG_WriteLong(&sb, 1);
        MSG_WritePos(&sb, &(vec3_t){ 0 });
        MSG_WriteLong(&sb, -1);
        MSG_WriteFloat(&sb, 0);
        MSG_WriteString(&sb, "HOLD");
        MSG_WriteLong(&sb, -1);
        MSG_WriteShort(&sb, 1);
        MSG_WriteFloat(&sb, 0.02f);
        MSG_WriteLong(&sb, speed ? 3000 : 0);
        MSG_WriteLong(&sb, speed ? 2000 : 0);
        MSG_WriteFloat(&sb, speed);
        MSG_WriteFloat(&sb, -speed);
        MSG_WriteByte(&sb, !speed);
    }
    CL_ParseTEnt(&sb);
}

TEST(client_tent, a_stopped_label_keeps_its_motion_across_hide_and_resume) {
    static floatingText_t saved[MAX_FLOATING_TEXTS];
    uint32_t old = cl.time;
    memcpy(saved, tents.texts, sizeof(saved));
    memset(tents.texts, 0, sizeof(saved));
    cl.time = 100;
    motion_update(1, 0.05f, false);
    cl.time += 2000;
    motion_update(1, 0, false);
    motion_update(1, 0, true);
    T_ASSERT(!tents.texts[0].active);
    T_ASSERT(CL_AllocFloatingText() != &tents.texts[0]);
    cl.time += 6000;
    motion_update(1, 0.05f, false);
    T_EQ(tents.texts[0].starttime, 100u);
    T_FEQ(tents.texts[0].offset.x, 0.1f, 0.0001f);
    T_FEQ(tents.texts[0].offset.y, -0.1f, 0.0001f);
    T_EQ(tents.texts[0].updated, cl.time);
    T_EQ(tents.texts[0].lifetime, 3000u);
    motion_update(2, 0.05f, false);
    T_FEQ(tents.texts[0].offset.x, 0, 0.0001f);
    T_EQ(tents.texts[0].starttime, cl.time);
    memcpy(tents.texts, saved, sizeof(saved));
    cl.time = old;
}
