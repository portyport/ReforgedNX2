/*
 * cl_movie_files.c - which files a pre-rendered movie is made of, and its captions
 * (docs/games/warcraft-3/pre-rendered-movies.md, "3.0.1's movies").
 */
#include "cl_movie_files.h"

static uint32_t const movie_widths[] = { 640, 1280, 1920 };

/* Where the name of `path` starts, after its folder, and how long it is without its ending. */
static cstring_t CL_MovieStem(cstring_t path, int *length) {
    cstring_t stem = path, dot;
    for (cstring_t it = path; *it; it++) if (*it == '\\' || *it == '/') stem = it + 1;
    dot = strrchr(stem, '.');
    *length = dot ? (int)(dot - stem) : (int)strlen(stem);
    return stem;
}

bool CL_MovieVideoFile(cstring_t path, uint32_t width, string_t out, size_t size) {
    int const count = sizeof(movie_widths) / sizeof(*movie_widths);
    int length, best = 0;
    cstring_t const stem = CL_MovieStem(path, &length);

    snprintf(out, size, "%s", path);
    if (FS_FileExists(out)) return true;
    while (best < count - 1 && movie_widths[best] < width) best++;
    for (int i = 0; i < count; i++) { /* the best, the smaller ones, then the larger ones */
        uint32_t const wide = movie_widths[i <= best ? best - i : i];
        snprintf(out, size, "%.*s%.*s_%u.avi", (int)(stem - path), path, length, stem, wide);
        if (FS_FileExists(out)) return true;
    }
    return false;
}

void CL_MovieSideFile(cstring_t path, cstring_t folder, cstring_t ending, string_t out, size_t size) {
    int length;
    cstring_t const stem = CL_MovieStem(path, &length);
    snprintf(out, size, "%.*s%s\\%.*s%s", (int)(stem - path), path, folder, length, stem, ending);
}

static bool CL_CaptionTimes(cstring_t line, clCaption_t *out) {
    unsigned t[8];
    if (sscanf(line, "%u:%u:%u%*[,.]%u --> %u:%u:%u%*[,.]%u", t, t + 1, t + 2, t + 3, t + 4, t + 5, t + 6, t + 7) != 8) return false;
    out->from = ((t[0] * 60 + t[1]) * 60 + t[2]) * 1000 + t[3];
    out->to = ((t[4] * 60 + t[5]) * 60 + t[6]) * 1000 + t[7];
    return true;
}

/* A block is a number, the times and lines of text up to an empty one. */
clCaption_t *CL_ParseCaptions(cstring_t text, uint32_t *count) {
    clCaption_t *list = NULL, *now = NULL;
    uint32_t room = 0;

    *count = 0;
    for (cstring_t line = text; line && *line;) {
        size_t const whole = strcspn(line, "\n");
        size_t length = whole;
        clCaption_t times;
        while (length && strchr(" \t\r", line[length - 1])) length--;
        if (!length) {
            now = NULL;
        } else if (CL_CaptionTimes(line, &times)) {
            if (*count == room) {
                clCaption_t *more = realloc(list, (room = room ? room * 2 : 32) * sizeof(*list));
                if (!more) return free(list), *count = 0, NULL;
                list = more;
            }
            now = list + (*count)++;
            now->from = times.from, now->to = times.to, now->text[0] = '\0';
        } else if (now) {
            size_t const used = strlen(now->text);
            snprintf(now->text + used, sizeof(now->text) - used, "%s%.*s", used ? "\n" : "", (int)length, line);
        }
        line += whole + (line[whole] == '\n');
    }
    return list;
}

clCaption_t const *CL_CaptionAt(clCaption_t const *captions, uint32_t count, uint32_t ms) {
    FOR_LOOP(i, count) if (ms >= captions[i].from && ms < captions[i].to) return captions + i;
    return NULL;
}

bool CL_MovieTakeName(string_t list, string_t out, size_t size) {
    while (*list) {
        size_t const length = strcspn(list, ";"), rest = length + (list[length] == ';');
        snprintf(out, size, "%.*s", (int)length, list);
        memmove(list, list + rest, strlen(list + rest) + 1);
        if (*out) return true;
    }
    return false;
}

#ifdef BZ_TESTS
#include "shared/test.h"
TEST(client_movie, the_files_beside_a_movie_and_a_list_of_names) {
    PATHSTR out;
    char list[] = "Movies\\A.mpq;;Movies\\B.mpq";
    CL_MovieSideFile("Movies\\HumanEd.mpq", "Captions", ".srt", out, sizeof(out));
    T_STREQ(out, "Movies\\Captions\\HumanEd.srt");
    CL_MovieSideFile("Movies/ArthasIllidanFight.avi", "Audio", ".ogg", out, sizeof(out));
    T_STREQ(out, "Movies/Audio\\ArthasIllidanFight.ogg");
    T_ASSERT(CL_MovieTakeName(list, out, sizeof(out)));
    T_STREQ(out, "Movies\\A.mpq");
    T_ASSERT(CL_MovieTakeName(list, out, sizeof(out)));
    T_STREQ(out, "Movies\\B.mpq");
    T_ASSERT(!CL_MovieTakeName(list, out, sizeof(out)));
}

TEST(client_movie, captions_keep_their_times_and_lines) {
    uint32_t count;
    clCaption_t *list = CL_ParseCaptions("1\r\n00:00:04,468 --> 00:00:07,801\r\nOne\r\ntwo \r\n\r\n"
                                         "2\n01:02:03,004 --> 01:02:04,000\nLast", &count);
    T_EQ(count, 2u);
    T_EQ(list[0].from, 4468u);
    T_EQ(list[0].to, 7801u);
    T_STREQ(list[0].text, "One\ntwo");
    T_EQ(list[1].from, 3723004u);
    T_STREQ(list[1].text, "Last");
    T_ASSERT(!CL_CaptionAt(list, count, 4467));
    T_ASSERT(CL_CaptionAt(list, count, 4468) == list);
    T_ASSERT(!CL_CaptionAt(list, count, 7801));
    free(list);
    T_ASSERT(!CL_ParseCaptions("", &count) && !count);
}
#endif
