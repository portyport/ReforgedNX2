/* vk_shader.c - programs. The renderer builds the GLSL of its shaders from their descriptors as it does for OpenGL;
 * tools/nx/vkbake.c compiled the same texts to SPIR-V when the engine was built, and a hash of the text finds them. */
#ifdef BZ_VULKAN
#include "vk_local.h"
#include "vk_shaders.inc" /* build/.../obj/vk/, from the bake */

typedef struct { bool live; bool vertex; uint64_t hash; vkStage_t const *stage; } shader_t;
static shader_t *shaders;
static uint32_t num_shaders;

uint64_t VKR_Hash(void const *data, size_t size, uint64_t seed) {
    uint8_t const *at = data;
    while (size--) seed = (seed ^ *at++) * 1099511628211ull;
    return seed;
}

GLuint vkgl_CreateShader(GLenum kind) {
    uint32_t i = 1;
    while (i < num_shaders && shaders[i].live) i++;
    VKR_FIT(shaders, num_shaders, i);
    shaders[i] = (shader_t){ .live = true, .vertex = kind == GL_VERTEX_SHADER };
    return i;
}
void vkgl_DeleteShader(GLuint name) { if (name && name < num_shaders) shaders[name].live = false; }

void vkgl_ShaderSource(GLuint name, GLsizei n, GLchar const *const *text, GLint const *length) {
    uint64_t hash = VKR_HASH_SEED;
    (void)length;
    FOR_LOOP(i, n) hash = VKR_Hash(text[i], strlen(text[i]), hash);
    shaders[name].hash = hash;
}

void vkgl_CompileShader(GLuint name) {
    shader_t *shader = shaders + name;
    FOR_LOOP(i, vkr_num_stages) if (vkr_stages[i].hash == shader->hash) shader->stage = vkr_stages + i;
}

void vkgl_GetShaderiv(GLuint name, GLenum what, GLint *value) {
    *value = what == GL_COMPILE_STATUS ? shaders[name].stage != NULL : 256;
}
void vkgl_GetShaderInfoLog(GLuint name, GLsizei size, GLsizei *length, GLchar *log) {
    int const n = snprintf(log, (size_t)size, "no SPIR-V was built for this %s shader (hash %016llx): add its descriptor and "
                           "defines to tools/nx/vkbake.c", shaders[name].vertex ? "vertex" : "fragment", (unsigned long long)shaders[name].hash);
    if (length) *length = n;
}

GLuint vkgl_CreateProgram(void) {
    uint32_t i = 1;
    while (i < vkr.num_programs && vkr.programs[i].live) i++;
    VKR_FIT(vkr.programs, vkr.num_programs, i);
    memset(vkr.programs + i, 0, sizeof(*vkr.programs));
    vkr.programs[i].live = true;
    return i;
}

void vkgl_AttachShader(GLuint program, GLuint shader) { vkr.programs[program].shader[!shaders[shader].vertex] = shader; }
/* The build wrote each attribute's location into the vertex shader. */
void vkgl_BindAttribLocation(GLuint program, GLuint index, GLchar const *name) { (void)program, (void)index, (void)name; }

void vkgl_LinkProgram(GLuint name) {
    vkProgram_t *program = vkr.programs + name;
    FOR_LOOP(i, 2) {
        vkStage_t const *stage = program->shader[i] ? shaders[program->shader[i]].stage : NULL;
        if (!stage) return;
        program->stage[i] = stage;
        VKR_Check(vkCreateShaderModule(vkr.device, &(VkShaderModuleCreateInfo){ .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                  .codeSize = stage->bytes, .pCode = stage->code }, NULL, &program->module[i]), "vkCreateShaderModule");
    }
    /* Both stages declare every uniform, so the vertex stage's list is the program's. */
    vkStage_t const *stage = program->stage[0];
    uint32_t large = 0;
    program->data[VKR_BLOCK_SMALL] = calloc(1, MAX(stage->small, 16));
    program->data[VKR_BLOCK_LARGE] = calloc(1, MAX(stage->large, 16));
    if (!program->data[0] || !program->data[1]) VKR_Check(VK_ERROR_OUT_OF_HOST_MEMORY, "a program's uniforms");
    FOR_LOOP(i, stage->num_uniforms) large += stage->uniforms[i].block == VKR_BLOCK_LARGE;
    program->one_large = large == 1;
    program->filled[VKR_BLOCK_SMALL] = stage->small, program->filled[VKR_BLOCK_LARGE] = program->one_large ? 0 : stage->large;
    program->dirty[0] = program->dirty[1] = true;
    program->linked = true;
}

void vkgl_GetProgramiv(GLuint name, GLenum what, GLint *value) {
    *value = what == GL_LINK_STATUS ? vkr.programs[name].linked : 64;
}
void vkgl_GetProgramInfoLog(GLuint name, GLsizei size, GLsizei *length, GLchar *log) {
    int const n = snprintf(log, (size_t)size, "program %u lacks a stage", name);
    if (length) *length = n;
}

void vkgl_DeleteProgram(GLuint name) {
    if (!name || name >= vkr.num_programs || !vkr.programs[name].live) return;
    vkProgram_t *program = vkr.programs + name;
    FOR_LOOP(i, 2) { /* a module is needed only while a pipeline is made */
        if (program->module[i]) vkDestroyShaderModule(vkr.device, program->module[i], NULL);
        free(program->data[i]);
    }
    memset(program, 0, sizeof(*program));
    if (vkr.program == name) vkr.program = 0;
}

void vkgl_UseProgram(GLuint name) { vkr.program = name < vkr.num_programs ? name : 0; }

GLint vkgl_GetUniformLocation(GLuint name, GLchar const *uniform) {
    vkStage_t const *stage = vkr.programs[name].stage[0];
    if (stage) FOR_LOOP(i, stage->num_uniforms) if (!strcmp(stage->uniforms[i].name, uniform)) return (GLint)i;
    return -1;
}

static void SetUniform(GLint loc, GLsizei n, void const *values) {
    vkProgram_t *program = vkr.programs + vkr.program;
    if (loc < 0 || !vkr.program || !program->linked || (uint32_t)loc >= program->stage[0]->num_uniforms) return;
    vkUniform_t const *u = program->stage[0]->uniforms + loc;
    uint8_t const *from = values;
    uint32_t const row = u->components * 4u, count = MIN((uint32_t)n, u->count);
    if (u->block == VKR_BLOCK_SAMPLER) {
        memcpy(&program->units[u->offset], values, count * sizeof(int32_t));
        return;
    }
    FOR_LOOP(i, count) FOR_LOOP(c, u->columns) {
        memcpy(program->data[u->block] + u->offset + i * u->stride + c * 16u, from, row);
        from += row;
    }
    if (u->block == VKR_BLOCK_LARGE && program->one_large) program->filled[VKR_BLOCK_LARGE] = u->offset + count * u->stride;
    program->dirty[u->block] = true;
}

void vkgl_Uniform1fv(GLint loc, GLsizei n, GLfloat const *v) { SetUniform(loc, n, v); }
void vkgl_Uniform2fv(GLint loc, GLsizei n, GLfloat const *v) { SetUniform(loc, n, v); }
void vkgl_Uniform3fv(GLint loc, GLsizei n, GLfloat const *v) { SetUniform(loc, n, v); }
void vkgl_Uniform4fv(GLint loc, GLsizei n, GLfloat const *v) { SetUniform(loc, n, v); }
void vkgl_Uniform1iv(GLint loc, GLsizei n, GLint const *v) { SetUniform(loc, n, v); }
void vkgl_Uniform2iv(GLint loc, GLsizei n, GLint const *v) { SetUniform(loc, n, v); }
void vkgl_UniformMatrix3fv(GLint loc, GLsizei n, GLboolean transpose, GLfloat const *v) { (void)transpose; SetUniform(loc, n, v); }
void vkgl_UniformMatrix4fv(GLint loc, GLsizei n, GLboolean transpose, GLfloat const *v) { (void)transpose; SetUniform(loc, n, v); }

void VKR_ShutdownPrograms(void) {
    FOR_LOOP(i, vkr.num_programs) vkgl_DeleteProgram(i);
    free(vkr.programs), free(shaders);
    vkr.programs = NULL, shaders = NULL, vkr.num_programs = num_shaders = 0;
}
#endif
