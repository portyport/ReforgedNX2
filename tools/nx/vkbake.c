/* vkbake.c - compiles the renderer's shaders to SPIR-V when the Vulkan renderer is built (docs/nx/vulkan.md).
 *
 *   vkbake GLSLANG WORKDIR OUTPUT
 *
 * The renderer writes its GLSL from shader descriptors at run time. This tool is the renderer's own source with another
 * main and with graphics calls that only listen: it loads every program the renderer can load, takes the GLSL each one
 * hands over, restates its declarations for Vulkan (blocks, sets, locations), and has GLSLANG compile it. OUTPUT is C:
 * the SPIR-V, where each uniform lies, and the hash of the original text, by which the renderer finds it. */
#include "vkbake_renderer.inc" /* generated: an #include of each renderer source */

enum { BAKE_OBJECTS = 256, BAKE_ITEMS = 64, BAKE_LARGE = 64 };

typedef struct { char *decls, *defines, *body, *wrapper; bool vertex; uint64_t hash; } source_t;
typedef struct { GLuint shader[2]; struct { char name[64]; GLuint at; } attribs[BAKE_ITEMS]; uint32_t num_attribs; } program_t;
typedef struct { char type[32], name[64]; uint32_t count, offset, stride, components, columns; int block; } item_t;

static source_t sources[BAKE_OBJECTS];
static program_t programs[BAKE_OBJECTS];
static uint32_t num_sources = 1, num_programs = 1, num_stages;
static uint64_t written[BAKE_OBJECTS];
static char table[1 << 16];
static size_t table_size;
static char const *glslang, *workdir, *program_name = "?";
static FILE *out;

static void Fail(char const *what) {
    fprintf(stderr, "vkbake: %s: %s\n", program_name, what);
    exit(1);
}

static uint64_t Hash(char const *text, uint64_t hash) {
    while (*text) hash = (hash ^ (uint8_t)*text++) * 1099511628211ull;
    return hash;
}

/* --- What a uniform takes in a std140 block --- */

static void Measure(item_t *u) {
    static struct { char const *type; uint32_t components, columns; } const types[] = {
        { "float", 1, 1 }, { "vec2", 2, 1 }, { "vec3", 3, 1 }, { "vec4", 4, 1 }, { "int", 1, 1 }, { "ivec2", 2, 1 },
        { "bool", 1, 1 }, { "mat3", 3, 3 }, { "mat4", 4, 4 }, { "sampler2D", 1, 1 }, { "samplerCube", 1, 1 } };
    FOR_LOOP(i, sizeof(types) / sizeof(*types)) if (!strcmp(types[i].type, u->type)) {
        u->components = types[i].components, u->columns = types[i].columns;
        u->stride = u->count || u->columns > 1 ? 16 * u->columns : 4 * u->components;
        u->block = !strncmp(u->type, "sampler", 7) ? 2 : u->count >= BAKE_LARGE;
        return;
    }
    Fail(u->type);
}

static uint32_t Place(item_t *items, uint32_t n, int block) {
    uint32_t at = 0;
    FOR_LOOP(i, n) {
        item_t *u = items + i;
        if (u->block != block) continue;
        if (block == 2) { u->offset = at; at += MAX(u->count, 1); continue; }
        uint32_t const align = u->stride >= 12 ? 16 : u->stride;
        at = (at + align - 1) / align * align;
        u->offset = at;
        at += u->stride * MAX(u->count, 1);
    }
    return block == 2 ? at : (at + 15) / 16 * 16;
}

/* `text` holds one declaration a line, as gs_declarations writes them. */
static uint32_t Read(char const *text, char const *word, item_t *items) {
    uint32_t n = 0;
    char format[64];
    snprintf(format, sizeof(format), "%s %%31s %%63[^[;][%%u", word);
    for (char const *line = text; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        item_t item = { 0 };
        if (sscanf(line, format, item.type, item.name, &item.count) < 2) continue;
        if (n == BAKE_ITEMS) Fail("too many declarations");
        items[n++] = item;
    }
    return n;
}

static void WriteBlock(FILE *file, item_t const *items, uint32_t n, int block) {
    bool any = false;
    FOR_LOOP(i, n) any |= items[i].block == block;
    if (!any) return;
    fprintf(file, "layout(std140, set = %d, binding = 0) uniform Block%d {\n", block, block);
    FOR_LOOP(i, n) if (items[i].block == block) {
        fprintf(file, "  layout(offset = %u) %s %s", items[i].offset, items[i].type, items[i].name);
        if (items[i].count) fprintf(file, "[%u]", items[i].count);
        fputs(";\n", file);
    }
    fputs("};\n", file);
}

static uint32_t AttribLocation(program_t const *program, char const *name) {
    FOR_LOOP(i, program->num_attribs) if (!strcmp(program->attribs[i].name, name)) return program->attribs[i].at;
    Fail(name);
    return 0;
}

/* A sampler has one binding of its own, so an array of them becomes as many names: u_texture[2] is u_texture_2_. The
 * renderer's shaders index them with constants only. */
static void WriteBody(FILE *file, char const *body, item_t const *items, uint32_t n) {
    while (*body) {
        item_t const *found = NULL;
        size_t length = 0;
        FOR_LOOP(i, n) if (items[i].block == 2 && items[i].count && !strncmp(body, items[i].name, length = strlen(items[i].name)) && body[length] == '[') {
            found = items + i;
            break;
        }
        if (!found) { fputc(*body++, file); continue; }
        fprintf(file, "%s_%lu_", found->name, strtoul(body + length + 1, (char **)&body, 10));
        if (*body++ != ']') Fail("a sampler array indexed by more than a number");
    }
}

static void WriteCode(char const *path) {
    uint32_t word, n = 0;
    FILE *file = fopen(path, "rb");
    if (!file) Fail(path);
    fprintf(out, "static uint32_t const vkr_code%u[] = {", num_stages);
    while (fread(&word, 4, 1, file) == 1) fprintf(out, "%s0x%x,", n++ % 12 ? "" : "\n", word);
    fputs("\n};\n", out);
    fclose(file);
}

static void Stage(program_t const *program, source_t const *source) {
    item_t uniforms[BAKE_ITEMS], in[BAKE_ITEMS], shared[BAKE_ITEMS];
    char path[1024], command[4096];
    uint32_t attribs = 0;
    FOR_LOOP(i, num_stages) if (written[i] == source->hash) return;
    if (num_stages == BAKE_OBJECTS) Fail("too many stages");
    uint32_t const n = Read(source->decls, "uniform", uniforms);
    uint32_t const num_in = source->vertex ? Read(source->decls, "in", in) : 0;
    uint32_t num_shared = Read(source->decls, source->vertex ? "out" : "in", shared);
    FOR_LOOP(i, n) Measure(uniforms + i);
    uint32_t const small = Place(uniforms, n, 0), large = Place(uniforms, n, 1), samplers = Place(uniforms, n, 2);
    if (small > 16384 || large > 16384 || samplers > 16) Fail("more uniforms than a block holds");

    snprintf(path, sizeof(path), "%s/%03u.%s", workdir, num_stages, source->vertex ? "vert" : "frag");
    FILE *file = fopen(path, "w");
    if (!file) Fail(path);
    fprintf(file, "#version 450\n// %s\n#define gl_InstanceID gl_InstanceIndex\n%s", program_name, source->defines);
    WriteBlock(file, uniforms, n, 0);
    WriteBlock(file, uniforms, n, 1);
    FOR_LOOP(i, n) if (uniforms[i].block == 2) FOR_LOOP(k, MAX(uniforms[i].count, 1)) {
        fprintf(file, "layout(set = 2, binding = %u) uniform %s %s", uniforms[i].offset + k, uniforms[i].type, uniforms[i].name);
        if (uniforms[i].count) fprintf(file, "_%u_", k);
        fputs(";\n", file);
    }
    FOR_LOOP(i, num_in) {
        uint32_t const at = AttribLocation(program, in[i].name);
        fprintf(file, "layout(location = %u) in %s %s;\n", at, in[i].type, in[i].name);
        attribs |= 1u << at;
    }
    FOR_LOOP(i, num_shared) fprintf(file, "layout(location = %u) %s %s %s;\n", i, source->vertex ? "out" : "in", shared[i].type, shared[i].name);
    if (!source->vertex) fputs("layout(location = 0) out vec4 o_color;\n", file);
    /* OpenGL's depth runs from -w to w, Vulkan's from 0. */
    WriteBody(file, source->body, uniforms, n);
    fprintf(file, "\n%s", source->vertex ? "void main() { gl_Position = vert(); gl_Position.z = 0.5 * (gl_Position.z + gl_Position.w); }\n"
                                                          : source->wrapper);
    fclose(file);
    snprintf(command, sizeof(command), "'%s' -V --quiet --target-env vulkan1.3 -o '%s.spv' '%s'", glslang, path, path);
    fflush(NULL);
    if (system(command)) Fail(path);
    snprintf(command, sizeof(command), "%s.spv", path);
    WriteCode(command);

    fprintf(out, "static vkUniform_t const vkr_uniforms%u[] = {\n", num_stages);
    FOR_LOOP(i, n) fprintf(out, "    { \"%s\", %d, %u, %u, %u, %u, %u },\n", uniforms[i].name, uniforms[i].block, uniforms[i].components,
                           uniforms[i].columns, MAX(uniforms[i].count, 1), uniforms[i].offset, uniforms[i].stride);
    if (!n) fputs("    { \"\", 0, 0, 0, 0, 0, 0 },\n", out);
    fputs("};\n", out);
    table_size += (size_t)snprintf(table + table_size, sizeof(table) - table_size,
        "    { 0x%016llxull, \"%s.%s\", vkr_code%u, sizeof(vkr_code%u), vkr_uniforms%u, %u, 0x%x, %u, %u, %u },\n",
        (unsigned long long)source->hash, program_name, source->vertex ? "vert" : "frag", num_stages, num_stages, num_stages, n, attribs, small, large, samplers);
    if (table_size >= sizeof(table)) Fail("the table is full");
    written[num_stages++] = source->hash;
}

/* --- The calls that loading a program makes --- */

GLuint vkgl_CreateShader(GLenum kind) {
    if (num_sources == BAKE_OBJECTS) Fail("too many shaders");
    sources[num_sources].vertex = kind == GL_VERTEX_SHADER;
    return num_sources++;
}
void vkgl_DeleteShader(GLuint name) { (void)name; }
void vkgl_ShaderSource(GLuint name, GLsizei n, GLchar const *const *text, GLint const *length) {
    source_t *source = sources + name;
    (void)length;
    if (n != 6) Fail("a source that no descriptor made");
    source->hash = 14695981039346656037ull;
    FOR_LOOP(i, n) source->hash = Hash(text[i], source->hash);
    source->defines = strdup(text[1]), source->decls = strdup(text[2]), source->body = strdup(text[3]), source->wrapper = strdup(text[5]);
}
void vkgl_CompileShader(GLuint name) { (void)name; }
void vkgl_GetShaderiv(GLuint name, GLenum what, GLint *value) { (void)name, (void)what; *value = 1; }
void vkgl_GetShaderInfoLog(GLuint name, GLsizei size, GLsizei *length, GLchar *log) { (void)name, (void)size, (void)length; *log = 0; }
GLuint vkgl_CreateProgram(void) {
    if (num_programs == BAKE_OBJECTS) Fail("too many programs");
    return num_programs++;
}
void vkgl_AttachShader(GLuint program, GLuint shader) { programs[program].shader[!sources[shader].vertex] = shader; }
void vkgl_BindAttribLocation(GLuint name, GLuint index, GLchar const *attrib) {
    program_t *program = programs + name;
    snprintf(program->attribs[program->num_attribs].name, sizeof(program->attribs->name), "%s", attrib);
    program->attribs[program->num_attribs++].at = index;
}
void vkgl_LinkProgram(GLuint name) { FOR_LOOP(i, 2) Stage(programs + name, sources + programs[name].shader[i]); }
void vkgl_GetProgramiv(GLuint name, GLenum what, GLint *value) { (void)name, (void)what; *value = 1; }
void vkgl_GetProgramInfoLog(GLuint name, GLsizei size, GLsizei *length, GLchar *log) { (void)name, (void)size, (void)length; *log = 0; }
void vkgl_DeleteProgram(GLuint name) { (void)name; }
void vkgl_UseProgram(GLuint name) { (void)name; }
GLint vkgl_GetUniformLocation(GLuint name, GLchar const *uniform) { (void)name, (void)uniform; return -1; }

/* --- Every program there is --- */

static void Bake(shader_desc_t const *desc, cstring_t defines, size_t state_size) {
    shaderProg_t prog;
    memset(&prog, 0, sizeof(prog));
    void *state = calloc(1, state_size);
    program_name = desc->Name;
    R_LoadShaderState(&(shaderLoad_t){ desc, defines, &prog, state, state_size });
    free(state);
}

int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: vkbake GLSLANG WORKDIR OUTPUT\n"); return 2; }
    glslang = argv[1], workdir = argv[2];
    char part[1024];
    snprintf(part, sizeof(part), "%s.part", argv[3]);
    if (!(out = fopen(part, "w"))) Fail(part);
    fputs("/* Written by tools/nx/vkbake.c. */\n", out);

    FOR_LOOP(i, sizeof(builtin_shaders) / sizeof(*builtin_shaders))
        Bake(builtin_shaders[i].desc, R_ShaderDefines(false), sizeof(spriteState_t));
    Bake(&sd_default, R_ShaderDefines(false), sizeof(defaultState_t));
    Bake(&sd_default, R_ShaderDefinesVariant(false, true), sizeof(defaultState_t));
    Bake(&sd_shadow_splat, R_ShaderDefinesVariant(false, true), sizeof(spriteState_t));
    FOR_LOOP(i, 4) Bake(&sd_model, R_ShaderDefinesVariant(i & 1, i & 2), sizeof(modelState_t));
    Bake(&sd_ground_hd, R_ShaderDefines(false), sizeof(defaultState_t));
    FOR_LOOP(i, 2) Bake(&sd_model_hd, R_ShaderDefines(i), sizeof(modelState_t));
    Bake(&sd_fow_raycast, NULL, sizeof(fow_resources.shader.state));
    Bake(&sd_particle, R_ShaderDefines(false), sizeof(particles_resources.shader.state));
    program_name = "mark";
    R_LoadMarkShader();
    program_name = "recolor";
    R_DecalShader(&(renderDecal_t){ .recolor = true });
    program_name = "post";
    if (!R_PostLoad()) Fail("the post programs");
    texture_t const texture = { 0 };
    program_name = "wc3_shadow_splat";
    FOR_LOOP(i, 2) {
        tr.scene.mode = i ? LIGHTING_ENHANCED : LIGHTING_CLASSIC;
        R_W3ShadowShader(&texture);
    }

    /* New programs go here, at the end: a stage's number is in the list of known pipelines. */
    Bake(&sd_default, R_CasterDefines(false, false), sizeof(defaultState_t));
    FOR_LOOP(i, 4) Bake(&sd_model, R_CasterDefines(i & 1, i & 2), sizeof(modelState_t));
    for (int look = 1; look < QUENCHING_LOOKS; look++) {
        Bake(&sd_ground_hd, R_HdShaderDefines(false, look), sizeof(defaultState_t));
        FOR_LOOP(i, 2) Bake(&sd_model_hd, R_HdShaderDefines(i, look), sizeof(modelState_t));
    }

    fprintf(out, "vkStage_t const vkr_stages[] = {\n%s};\nuint32_t const vkr_num_stages = %u;\n", table, num_stages);
    if (fclose(out) || rename(part, argv[3])) Fail(argv[3]);
    printf("[vkbake] %u stages\n", num_stages);
    return 0;
}
