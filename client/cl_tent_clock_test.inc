static size2_t tent_clock_window(void) { return MAKE(size2_t, 1024, 768); }

/* A snapshot sets cl.time back to its server time, up to a tick behind the clock that stamped an event read before it
 * in the same packet. The unsigned age then wrapped and the event ended on its first frame (#2903). */
TEST(client_tent, a_floating_text_outlives_the_clock_stepping_back) {
    static floatingText_t saved[MAX_FLOATING_TEXTS];
    uint32_t const old = cl.time;
    refExport_t const saved_re = re;
    uint8_t buf[128];
    sizeBuf_t sb = { .data = buf, .maxsize = sizeof(buf) };

    memcpy(saved, tents.texts, sizeof(saved));
    memset(tents.texts, 0, sizeof(saved));
    re.GetWindowSize = tent_clock_window;
    MSG_WriteByte(&sb, TE_FLOATING_TEXT);
    MSG_WritePos(&sb, &(vec3_t){ 0 });
    MSG_WriteString(&sb, "+9");
    MSG_WriteLong(&sb, -1);
    MSG_WriteShort(&sb, 1);
    MSG_WriteLong(&sb, 3000);
    MSG_WriteLong(&sb, 2000);
    MSG_WriteFloat(&sb, 0.0f);
    MSG_WriteFloat(&sb, 0.03f);
    cl.time = 2109;
    CL_ParseTEnt(&sb);
    cl.time = 2100;
    CL_DrawTEnts();
    T_ASSERT(tents.texts[0].active);
    cl.time = 5108;
    CL_DrawTEnts();
    T_ASSERT(tents.texts[0].active);
    cl.time = 5109;
    CL_DrawTEnts();
    T_ASSERT(!tents.texts[0].active);
    memcpy(tents.texts, saved, sizeof(saved));
    re = saved_re;
    cl.time = old;
}

TEST(client_tent, an_indicator_and_a_marker_outlive_the_clock_stepping_back) {
    static uint8_t saved[sizeof(tents)];
    model_t model = { 0 };
    moveConfirmation_t const confirmation = { .timespamp = 2109 };
    renderEntity_t ent = { .number = 42 };
    uint32_t const old = cl.time;

    memcpy(saved, &tents, sizeof(tents));
    memset(&tents, 0, sizeof(tents));
    indicator_lookup.valid = false;
    cl.time = 2109;
    CL_TestReceiveIndicator(42, 0xff070605u);
    cl.time = 2100;
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 5);
    T_EQ(CL_BuildConfirmationEntity(&confirmation, &model).frame, 0);
    memcpy(&tents, saved, sizeof(tents));
    indicator_lookup.valid = false;
    cl.time = old;
}
