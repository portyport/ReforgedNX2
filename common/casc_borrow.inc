/* Files of the Quenching Mod that are made from the game's own (docs/nx/quenching.md#borrowed).
 *
 * Much of the mod is the game's art painted another way or stretched. A pack that is shared has none of it, only how to
 * make it from the player's own game:
 *
 *   name|=the game's file|twelve numbers    a picture: what red, green and blue become, each from red, green, blue and
 *                                           white, in 1024ths. Without the numbers the file is taken as it is.
 *   name|size|stored|offset|data file|size of the recipe
 *                                           any other file: the recipe says which bytes of which files follow each other.
 *
 * Both are done when the file's first byte is asked for. Included by casc_reader.inc. */

#define CASC_TINT_ONE 1024 // 1 in a tint's numbers
#define DDS_HEADER 128
#define DDS_WIDTH 16
#define DDS_LEVELS 28
#define DDS_CODE 84

/* A colour of a block, 5 6 5 bits, through a tint. */
static uint32_t Casc_TintColor(int32_t const *tint, uint32_t color) {
    int32_t const in[4] = { (int32_t)(color >> 11) * 255 / 31, (int32_t)(color >> 5 & 63) * 255 / 63, (int32_t)(color & 31) * 255 / 31, 255 };
    uint32_t out[3];
    FOR_LOOP(c, 3) {
        int32_t sum = CASC_TINT_ONE / 2;
        FOR_LOOP(i, 4) sum += tint[c * 4 + i] * in[i];
        out[c] = (uint32_t)MIN(MAX(sum / CASC_TINT_ONE, 0), 255);
    }
    return ((out[0] * 31 + 127) / 255) << 11 | ((out[1] * 63 + 127) / 255) << 5 | (out[2] * 31 + 127) / 255;
}

/* A DXT1 block's texels are read one way when its first colour is the greater, and another way with holes when it is
 * not. The order is put back after a tint, and the texels with it. DXT5 blocks are only read the first way. */
static void Casc_TintBlock(int32_t const *tint, uint8_t *block, bool holes) {
    uint32_t const a = block[0] | (uint32_t)block[1] << 8, b = block[2] | (uint32_t)block[3] << 8;
    uint32_t const c = Casc_TintColor(tint, a), d = Casc_TintColor(tint, b);
    bool const turned = holes && (a > b ? c < d : c > d);
    uint32_t const first = turned ? d : c, second = turned ? c : d;
    FOR_LOOP(i, 4) {
        uint8_t *texels = block + 4 + i;
        if (turned) *texels ^= a > b ? 0x55 : ~(*texels >> 1) & 0x55; /* 0 1 2 3 -> 1 0 3 2, or 1 0 2 3 with a hole */
        else if (holes && a > b && c == d) *texels = 0;                /* one colour: read the other way now, so none may be a hole */
    }
    block[0] = (uint8_t)first, block[1] = (uint8_t)(first >> 8), block[2] = (uint8_t)second, block[3] = (uint8_t)(second >> 8);
}

/* Any other file than a DXT1 or DXT5 picture stays as it is. */
static void Casc_Tint(int32_t const *tint, uint8_t *bytes, uint32_t size) {
    if (size < DDS_HEADER || memcmp(bytes, "DDS ", 4)) return;
    bool const holes = !memcmp(bytes + DDS_CODE, "DXT1", 4);
    if (!holes && memcmp(bytes + DDS_CODE, "DXT5", 4)) return;
    uint32_t const block = holes ? 8 : 16;
    for (uint32_t at = DDS_HEADER; at + block <= size; at += block) Casc_TintBlock(tint, bytes + at + block - 8, holes);
}

/* A recipe: "OWWR", the number of the game's files (up to 255), for each its size and its name with a NUL, then steps
 * to the end. All numbers are 32 bits, little-endian. */
enum { MAKE_OWN = 0, MAKE_COPY = 1, MAKE_STRETCH = 2, MAKE_BLOCKS = 3 }; /* a step's first byte */
#define MAKE_FILES 255
#define MAKE_STEP_COPY 13    // 1, file (1 byte), 3 empty, offset, size
#define MAKE_STEP_STRETCH 37 // 2, file, 3 empty, offset, points, then for x, y and z a factor and what is added
#define MAKE_STEP_BLOCKS 37  // 3, file, bytes of a block (8 or 16), 2 empty, offset, blocks, then a tint, 16 bits each
#define MAKE_STEP_OWN 5      // 0, size, the bytes

typedef struct { uint8_t *at; uint32_t size; } cascBytes_t;

static uint32_t Casc_LE(uint8_t const *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* Points of a model, each three floats, by a factor and an addition for each axis. */
static void Casc_Stretch(uint8_t *out, uint8_t const *in, uint32_t points, uint8_t const *numbers) {
    float by[6], at[3];
    memcpy(by, numbers, sizeof(by));
    for (; points--; in += sizeof(at), out += sizeof(at)) {
        memcpy(at, in, sizeof(at));
        FOR_LOOP(i, 3) at[i] = at[i] * by[i * 2] + by[i * 2 + 1];
        memcpy(out, at, sizeof(at));
    }
}

/* Blocks of a DXT1 (8 bytes) or DXT5 picture in other colours. */
static void Casc_TintBlocks(uint8_t *out, uint8_t const *in, uint32_t blocks, uint32_t block, uint8_t const *numbers) {
    int32_t tint[12];
    FOR_LOOP(i, 12) tint[i] = (int16_t)(numbers[i * 2] | numbers[i * 2 + 1] << 8);
    memcpy(out, in, (size_t)blocks * block);
    FOR_LOOP(i, blocks) Casc_TintBlock(tint, out + (size_t)i * block + block - 8, block == 8);
}

/* Follows the steps at [step, end) into `out`; false when they do not make exactly its size. */
static bool Casc_FollowRecipe(uint8_t const *step, uint8_t const *end, cascBytes_t const *files, uint32_t num_files, cascBytes_t out) {
    uint32_t done = 0;
    while (step < end) {
        uint32_t const kind = *step, left = (uint32_t)(end - step), room = out.size - done;
        uint32_t const head = kind == MAKE_OWN ? MAKE_STEP_OWN : kind == MAKE_COPY ? MAKE_STEP_COPY : MAKE_STEP_STRETCH;
        _Static_assert(MAKE_STEP_BLOCKS == MAKE_STEP_STRETCH, "one head for both");
        if (kind > MAKE_BLOCKS || left < head) return false;
        if (kind == MAKE_OWN) {
            uint32_t const size = Casc_LE(step + 1);
            if (size > left - head || size > room) return false;
            memcpy(out.at + done, step + head, size);
            step += head + size, done += size;
            continue;
        }
        uint32_t const file = step[1], offset = Casc_LE(step + 5), count = Casc_LE(step + 9);
        uint32_t const unit = kind == MAKE_STRETCH ? 3 * sizeof(float) : kind == MAKE_BLOCKS ? step[2] : 1;
        if (kind == MAKE_BLOCKS && unit != 8 && unit != 16) return false;
        if (file >= num_files || count > room / unit || offset > files[file].size || count > (files[file].size - offset) / unit) return false;
        if (kind == MAKE_COPY) memcpy(out.at + done, files[file].at + offset, count);
        else if (kind == MAKE_STRETCH) Casc_Stretch(out.at + done, files[file].at + offset, count, step + 13);
        else Casc_TintBlocks(out.at + done, files[file].at + offset, count, unit, step + 13);
        step += head, done += count * unit;
    }
    return done == out.size;
}

/* The file a recipe makes, NULL when the player's game has other files than the ones it was written for. */
static uint8_t *Casc_Make(cascStorage_t *casc, sysMutex_t *lock, uint8_t const *recipe, uint32_t size, uint32_t made) {
    cascBytes_t files[MAKE_FILES] = { 0 }, out = { NULL, made };
    uint32_t const count = size > 5 && !memcmp(recipe, "OWWR", 4) ? recipe[4] : 0;
    uint32_t at = 5;
    bool ok = count > 0;
    for (uint32_t i = 0; ok && i < count; i++) {
        uint8_t const *const name = recipe + at + 4, *const nul = at + 4 < size ? memchr(name, 0, size - at - 4) : NULL;
        cascEntry_t const *own = nul ? Casc_FindExact(casc, "", (cstring_t)name) : NULL;
        ok = own && own->size == Casc_LE(recipe + at) && own->data < CASC_MAX_DATA && (files[i].at = Casc_Load(casc, lock, own));
        if (!ok) break;
        files[i].size = own->size;
        at = (uint32_t)(nul + 1 - recipe);
    }
    ok = ok && (out.at = malloc((size_t)made + 1)) && Casc_FollowRecipe(recipe + at, recipe + size, files, count, out);
    FOR_LOOP(i, count) free(files[i].at);
    if (!ok) SAFE_DELETE(out.at, free);
    return out.at;
}

/* The bytes of a file that is made: once, for the first who asks. */
static bool Casc_MakeFile(cascFile_t *file) {
    cascBorrowed_t const *how = file->borrowed;
    cascEntry_t stored = file->entry;
    if (file->made) return true;
    if (how->recipe) stored.size = how->recipe;
    uint8_t *bytes = Casc_Load(file->casc, file->lock, &stored);
    if (bytes && how->recipe) {
        file->made = Casc_Make(file->casc, file->lock, bytes, how->recipe, file->entry.size);
        free(bytes);
        if (!file->made) fprintf(stderr, "Quenching: this game's files do not make %s\n", file->casc->names + file->entry.name);
    } else if ((file->made = bytes)) Casc_Tint(how->tint, bytes, file->entry.size);
    return file->made;
}

/* "=the game's file" or "=the game's file|twelve numbers", the rest of a line of files.txt. */
static bool Casc_ReadBorrowed(cascStorage_t *casc, cstring_t name, char *rest) {
    char *numbers = strchr(rest, '|');
    cascBorrowed_t from = { 0 };
    if (casc->num_borrowed == CASC_MOD_BORROWED) return false;
    if (numbers) *numbers++ = '\0';
    else rest[strcspn(rest, "\r\n")] = '\0';
    from.made = numbers != NULL;
    if (numbers) FOR_LOOP(i, 12) {
        char *end = numbers;
        from.tint[i] = (int32_t)MIN(MAX(strtol(numbers, &end, 10), -8 * CASC_TINT_ONE), 8 * CASC_TINT_ONE);
        if (end == numbers) return false;
        numbers = end;
    }
    for (char *c = rest; *c; c++) *c = Casc_Fold(*c);
    if (!Casc_KeepName(casc, rest, &from.source) || !Casc_AddEntry(casc, name, (cascEntry_t){ 0 })) return false;
    from.entry = ARRAY_COUNT(casc->entries) - 1;
    casc->borrowed[casc->num_borrowed++] = from;
    return true;
}

/* The entry just added is made from a recipe of `size` bytes. */
static void Casc_KeepRecipe(cascStorage_t *casc, uint32_t size) {
    if (casc->num_borrowed == CASC_MOD_BORROWED) return;
    casc->borrowed[casc->num_borrowed++] = (cascBorrowed_t){ .entry = ARRAY_COUNT(casc->entries) - 1, .recipe = size, .made = true };
}

/* Once names can be found: a borrowed file is where the game keeps it. One the game does not have is not there at all. */
static void Casc_JoinBorrowed(cascStorage_t *casc) {
    FOR_LOOP(i, casc->num_borrowed) {
        cascEntry_t *entry = casc->entries + casc->borrowed[i].entry;
        cascEntry_t const *own = casc->borrowed[i].recipe ? NULL : Casc_FindExact(casc, "", casc->names + casc->borrowed[i].source);
        if (own) entry->size = own->size, entry->encoded = own->encoded, entry->offset = own->offset, entry->data = own->data;
        else if (!casc->borrowed[i].recipe) entry->hash = ~entry->hash;
    }
}

/* How a file is made, NULL for one that is read as it is stored. */
static cascBorrowed_t const *Casc_BorrowedOf(cascStorage_t const *casc, cascEntry_t const *entry) {
    uint32_t const index = (uint32_t)(entry - casc->entries);
    FOR_LOOP(i, casc->num_borrowed)
        if (casc->borrowed[i].entry == index) return casc->borrowed[i].made ? casc->borrowed + i : NULL;
    return NULL;
}

#ifdef MPQ_TEST_API
/* For tests/test_casc_tables.c. */
void Mpq_TestTint(int32_t const *tint, uint8_t *bytes, uint32_t size) { Casc_Tint(tint, bytes, size); }
bool Mpq_TestRecipe(uint8_t const *steps, uint32_t size, uint8_t *file, uint32_t file_size, uint8_t *out, uint32_t out_size) {
    return Casc_FollowRecipe(steps, steps + size, &(cascBytes_t){ file, file_size }, 1, (cascBytes_t){ out, out_size });
}
#endif
