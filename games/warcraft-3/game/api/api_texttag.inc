/* 1.29.2 keeps 100 text tags. Once all are taken CreateTextTag returns null and the script runs on: a floating
 * text spam that outruns the fades loses texts, never the thread. This used to raise a runtime error that ended
 * the calling thread; now the full pool is logged once and null comes back. */
uint32_t CreateTextTag(jass_t *j) {
    static bool warned;
    texttag_t *tag = G_AllocTextTag();
    if (!tag && !warned)
        warned = true, fprintf(stderr, "CreateTextTag: all %d text tags are in use; returning null\n", MAX_TEXTTAGS);
    return tag ? jass_pushlighthandle(j, tag, "texttag") : jass_pushnullhandle(j, "texttag");
}

uint32_t DestroyTextTag(jass_t *j) {
    G_FreeTextTag(jass_checkhandle(j, 1, "texttag"));
    return 0;
}

uint32_t SetTextTagText(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    cstring_t text = jass_checkstring(j, 2);
    float height = jass_checknumber(j, 3);
    if (tag && tag->inuse) {
        /* A text past MAX_TEXTTAG_TEXT keeps its first bytes, and says so: 1.29.2 drew all of it. */
        size_t const len = strlcpy(tag->text, G_LevelString(text ? text : ""), sizeof(tag->text));
        if (len >= sizeof(tag->text))
            fprintf(stderr, "WC3 texttag: a %zu-byte text keeps its first %zu bytes\n", len, sizeof(tag->text) - 1);
        tag->height = height;
        tag->has_text = true;
        G_TextTagPresentation(tag, false);
    }
    return 0;
}

uint32_t SetTextTagColor(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    int32_t r = jass_checkinteger(j, 2), g = jass_checkinteger(j, 3);
    int32_t b = jass_checkinteger(j, 4), a = jass_checkinteger(j, 5);
    if (tag && tag->inuse) {
        tag->color = multiboard_color(r, g, b, a);
        G_TextTagPresentation(tag, false);
    }
    return 0;
}

uint32_t SetTextTagPos(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    float height_offset = jass_checknumber(j, 4);
    if (tag && tag->inuse) {
        tag->unit = NULL;
        tag->x = x;
        tag->y = y;
        tag->height_offset = height_offset;
        tag->has_position = true;
        G_TextTagPresentation(tag, false);
    }
    return 0;
}

uint32_t SetTextTagPosUnit(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    edict_t *unit = jass_checkhandle(j, 2, "unit");
    float height_offset = jass_checknumber(j, 3);
    if (tag && tag->inuse) {
        tag->unit = unit;
        tag->height_offset = height_offset;
        if (unit) {
            tag->x = unit->s.origin.x;
            tag->y = unit->s.origin.y;
        }
        tag->has_position = unit != NULL;
        G_TextTagPresentation(tag, false);
    }
    return 0;
}

uint32_t SetTextTagVelocity(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    float xvel = jass_checknumber(j, 2), yvel = jass_checknumber(j, 3);
    if (tag && tag->inuse) {
        tag->xvel = xvel;
        tag->yvel = yvel;
        G_TextTagPresentation(tag, false);
    }
    return 0;
}

uint32_t SetTextTagVisibility(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    bool visible = jass_checkboolean(j, 2);
    G_SetTextTagVisible(tag, currentplayer, visible);
    return 0;
}

/* Keep the authored velocity and lifetime for resume, including edits made while held. */
uint32_t SetTextTagSuspended(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    bool suspended = jass_checkboolean(j, 2);
    if (tag && tag->inuse && tag->suspended != suspended) {
        tag->suspended = suspended;
        G_TextTagPresentation(tag, false);
    }
    return 0;
}

uint32_t SetTextTagPermanent(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    bool permanent = jass_checkboolean(j, 2);
    if (tag && tag->inuse) {
        tag->permanent = permanent;
        G_TextTagPresentation(tag, false);
    }
    return 0;
}

uint32_t SetTextTagAge(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    float age = jass_checknumber(j, 2);
    if (tag && tag->inuse) {
        tag->age = age;
        G_TextTagPresentation(tag, false);
    }
    return 0;
}

uint32_t SetTextTagLifespan(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    float lifespan = jass_checknumber(j, 2);
    if (tag && tag->inuse) {
        tag->lifespan = lifespan;
        G_TextTagPresentation(tag, false);
    }
    return 0;
}

uint32_t SetTextTagFadepoint(jass_t *j) {
    texttag_t *tag = jass_checkhandle(j, 1, "texttag");
    float fadepoint = jass_checknumber(j, 2);
    if (tag && tag->inuse) {
        tag->fadepoint = fadepoint;
        G_TextTagPresentation(tag, false);
    }
    return 0;
}
