#include "r_mdx.h"
#include "r_mdx_classic.h"
#include "r_mdx_popcorn.h"
#include "renderer/r_local.h"

uint32_t GetModelKeyFrameSize(MODELKEYTRACKDATATYPE dataType, MODELKEYTRACKTYPE keyTrackType);

#define FOR_EACH_LIST(type, property, list) \
for (type *property = list, *next = list ? (list)->next : NULL; \
property; \
property = next, next = next ? next->next : NULL)
#define SAFE_DELETE(x, func) if (x) { func(x); (x) = NULL; }
#define SFileReadArray2(buffer, object, variable, elemsize) \
MSG_Read(buffer, &object->num_##variable, 4); \
if (object->num_##variable > 0) {object->variable = ri.MemAlloc(object->num_##variable * elemsize); \
MSG_Read(buffer, object->variable, object->num_##variable * elemsize); }

#define MODEL_READ_LIST(BLOCK, TYPE, TYPES) \
while (!FileIsAtEndOfBlock(BLOCK)) { \
    sizeBuf_t inner = FileReadBlock(BLOCK); \
    mdx##TYPE##_t *p_##TYPE = ri.MemAlloc(sizeof(mdx##TYPE##_t)); \
    Read##TYPE(&inner, p_##TYPE); \
    PUSH_BACK(mdx##TYPE##_t, p_##TYPE, model->TYPES); \
    BLOCK->readcount += inner.readcount; \
}

/* The same for the blocks whose records grew with the format's version. */
#define MODEL_READ_VERSIONED(BLOCK, TYPE, TYPES) \
while (!FileIsAtEndOfBlock(BLOCK)) { \
    sizeBuf_t inner = FileReadBlock(BLOCK); \
    mdx##TYPE##_t *p_##TYPE = ri.MemAlloc(sizeof(mdx##TYPE##_t)); \
    Read##TYPE(&inner, p_##TYPE, model->version); \
    PUSH_BACK(mdx##TYPE##_t, p_##TYPE, model->TYPES); \
    BLOCK->readcount += inner.readcount; \
}

#define MODEL_READ_ARRAY(BLOCK, TYPE, TYPES) \
model->TYPES = ri.MemAlloc(BLOCK->cursize); \
model->num_##TYPES = BLOCK->cursize / sizeof(mdx##TYPE##_t); \
MSG_Read(BLOCK, model->TYPES, BLOCK->cursize);

enum {
    ID_VERS = MAKEFOURCC('V','E','R','S'),
    ID_MODL = MAKEFOURCC('M','O','D','L'),
    ID_EVTS = MAKEFOURCC('E','V','T','S'),
    ID_GEOS = MAKEFOURCC('G','E','O','S'),
    ID_MTLS = MAKEFOURCC('M','T','L','S'),
    ID_TXAN = MAKEFOURCC('T','X','A','N'),
    ID_BONE = MAKEFOURCC('B','O','N','E'),
    ID_GEOA = MAKEFOURCC('G','E','O','A'),
    ID_HELP = MAKEFOURCC('H','E','L','P'),
    ID_CAMS = MAKEFOURCC('C','A','M','S'),
    ID_SEQS = MAKEFOURCC('S','E','Q','S'),
    ID_GLBS = MAKEFOURCC('G','L','B','S'),
    ID_PIVT = MAKEFOURCC('P','I','V','T'),
    ID_TEXS = MAKEFOURCC('T','E','X','S'),
    ID_CLID = MAKEFOURCC('C','L','I','D'),
    ID_PREM = MAKEFOURCC('P','R','E','M'),
    ID_PRE2 = MAKEFOURCC('P','R','E','2'),
    ID_RIBB = MAKEFOURCC('R','I','B','B'),
    ID_ATCH = MAKEFOURCC('A','T','C','H'),
    ID_LITE = MAKEFOURCC('L','I','T','E'),
    ID_CORN = MAKEFOURCC('C','O','R','N'),
    ID_FAFX = MAKEFOURCC('F','A','F','X'),
    ID_BPOS = MAKEFOURCC('B','P','O','S'),
    ID_VRTX = MAKEFOURCC('V','R','T','X'),
    ID_NRMS = MAKEFOURCC('N','R','M','S'),
    ID_UVBS = MAKEFOURCC('U','V','B','S'),
    ID_PTYP = MAKEFOURCC('P','T','Y','P'),
    ID_PCNT = MAKEFOURCC('P','C','N','T'),
    ID_PVTX = MAKEFOURCC('P','V','T','X'),
    ID_GNDX = MAKEFOURCC('G','N','D','X'),
    ID_MTGC = MAKEFOURCC('M','T','G','C'),
    ID_UVAS = MAKEFOURCC('U','V','A','S'),
    ID_MATS = MAKEFOURCC('M','A','T','S'),
    ID_TANG = MAKEFOURCC('T','A','N','G'),
    ID_SKIN = MAKEFOURCC('S','K','I','N'),
    ID_LAYS = MAKEFOURCC('L','A','Y','S'),
    ID_KGAO = MAKEFOURCC('K','G','A','O'),
    ID_KGAC = MAKEFOURCC('K','G','A','C'),
    ID_KGTR = MAKEFOURCC('K','G','T','R'),
    ID_KGRT = MAKEFOURCC('K','G','R','T'),
    ID_KGSC = MAKEFOURCC('K','G','S','C'),
    ID_KEVT = MAKEFOURCC('K','E','V','T'),
    ID_KCTR = MAKEFOURCC('K','C','T','R'),
    ID_KTTR = MAKEFOURCC('K','T','T','R'),
    ID_KCRL = MAKEFOURCC('K','C','R','L'),
    ID_KMTE = MAKEFOURCC('K','M','T','E'),
    ID_KMTA = MAKEFOURCC('K','M','T','A'),
    ID_KMTF = MAKEFOURCC('K','M','T','F'),
    ID_KFC3 = MAKEFOURCC('K','F','C','3'),
    ID_KFCA = MAKEFOURCC('K','F','C','A'),
    ID_KFTC = MAKEFOURCC('K','F','T','C'),
    ID_KTAT = MAKEFOURCC('K','T','A','T'),
    ID_KTAR = MAKEFOURCC('K','T','A','R'),
    ID_KTAS = MAKEFOURCC('K','T','A','S'),
    ID_KP2V = MAKEFOURCC('K','P','2','V'),
    ID_KP2E = MAKEFOURCC('K','P','2','E'),
    ID_KP2W = MAKEFOURCC('K','P','2','W'),
    ID_KP2N = MAKEFOURCC('K','P','2','N'),
    ID_KP2S = MAKEFOURCC('K','P','2','S'),
    ID_KP2L = MAKEFOURCC('K','P','2','L'),
    ID_KP2G = MAKEFOURCC('K','P','2','G'),
    ID_KP2R = MAKEFOURCC('K','P','2','R'),
    ID_KPEE = MAKEFOURCC('K','P','E','E'),
    ID_KPEG = MAKEFOURCC('K','P','E','G'),
    ID_KPLN = MAKEFOURCC('K','P','L','N'),
    ID_KPLT = MAKEFOURCC('K','P','L','T'),
    ID_KPEL = MAKEFOURCC('K','P','E','L'),
    ID_KPES = MAKEFOURCC('K','P','E','S'),
    ID_KPEV = MAKEFOURCC('K','P','E','V'),
    ID_KATV = MAKEFOURCC('K','A','T','V'),
    ID_KLAV = MAKEFOURCC('K','L','A','V'),
    ID_KLAC = MAKEFOURCC('K','L','A','C'),
    ID_KLAI = MAKEFOURCC('K','L','A','I'),
    ID_KLBC = MAKEFOURCC('K','L','B','C'),
    ID_KLBI = MAKEFOURCC('K','L','B','I'),
    ID_KLAS = MAKEFOURCC('K','L','A','S'),
    ID_KLAE = MAKEFOURCC('K','L','A','E'),
    ID_KRHA = MAKEFOURCC('K','R','H','A'),
    ID_KRHB = MAKEFOURCC('K','R','H','B'),
    ID_KRAL = MAKEFOURCC('K','R','A','L'),
    ID_KRCO = MAKEFOURCC('K','R','C','O'),
    ID_KRTX = MAKEFOURCC('K','R','T','X'),
    ID_KRVS = MAKEFOURCC('K','R','V','S'),
};

typedef struct {
    uint32_t header;
    uint32_t size;
    uint32_t start;
} tFileBlock_t;

uint32_t R_ModelFindBiggestGroup(mdxGeoset_t const *geoset) {
    if (!geoset || !geoset->matrixGroupSizes || geoset->num_matrixGroupSizes <= 0) {
        return 0;
    }
    uint32_t biggest = 0;
    FOR_LOOP(i, geoset->num_matrixGroupSizes) {
        biggest = MAX(geoset->matrixGroupSizes[i], biggest);
    }
    return biggest;
}


typedef blockReadCode_t (*blockReaderFunc_t)(sizeBuf_t *sb, void *model);

typedef struct {
    uint32_t block_id;
    blockReaderFunc_t read;
} blockReader_t;

blockReadCode_t MSG_ReadBlock(sizeBuf_t *buffer, blockReader_t const *readers, void *data) {
    uint32_t blockHeader;
    while (MSG_Read(buffer, &blockHeader, 4)) {
        sizeBuf_t block;
        memset(&block, 0, sizeof(sizeBuf_t));
        MSG_Read(buffer, &block.cursize, 4);
        block.data = buffer->data + buffer->readcount;
        for (blockReader_t const *br = readers; br->read; br++) {
            if (br->block_id != blockHeader)
                continue;
            if (br->read(&block, data) != BLOCKREAD_OK)
                return BLOCKREAD_ERROR;
            buffer->readcount += block.cursize;
            goto next_block;
        }
        buffer->readcount += block.cursize;;
        PrintTag(blockHeader);
    next_block:
        continue;
    }
    return BLOCKREAD_OK;
}

int MSG_Read(sizeBuf_t *buffer, void *dest, uint32_t bytes) {
    if (buffer->readcount + bytes > buffer->cursize)
        return 0;
    memcpy(dest, (char *)buffer->data + buffer->readcount, bytes);
    buffer->readcount += bytes;
    return bytes;
}

int MSG_ReadLong(sizeBuf_t *buffer) {
    uint32_t value = 0;
    MSG_Read(buffer, &value, 4);
    return value;
}

int MSG_ReadByte(sizeBuf_t *buffer) {
    uint32_t value = 0;
    MSG_Read(buffer, &value, 1);
    return value;
}

sizeBuf_t FileReadBlock(sizeBuf_t *buffer) {
    sizeBuf_t buf;
    buf.data = buffer->data + buffer->readcount;
    buf.readcount = 0;
    buf.cursize = 4;
    buf.cursize = MSG_ReadLong(&buf);
    return buf;
}

int FileIsAtEndOfBlock(sizeBuf_t *sb) {
    return sb->readcount >= sb->cursize;
}

void ReadGeosetMatrices(sizeBuf_t *buffer, mdxGeoset_t *geoset, uint32_t version) {
    SFileReadArray2(buffer, geoset, matrices, sizeof(int));
    MSG_Read(buffer, &geoset->materialID, sizeof(int));
    MSG_Read(buffer, &geoset->group, sizeof(int));
    MSG_Read(buffer, &geoset->selectable, sizeof(int));
    if (version >= MDX_VERSION_REFORGED) {
        mdxObjectName_t name; /* the artist's name of the mesh */
        MSG_Read(buffer, &geoset->lod, sizeof(uint32_t));
        MSG_Read(buffer, &name, sizeof(name));
        geoset->name_hash = MDLX_MeshNameHash((char const *)&name, sizeof(name));
    }
    MSG_Read(buffer, &geoset->default_bounds, sizeof(mdxBounds_t));
    SFileReadArray2(buffer, geoset, bounds, sizeof(mdxBounds_t));
}

/* SKIN: per vertex four indices into the geoset's MATS and four weights that add up to 255. The count is of numbers,
 * eight a vertex; they are bytes up to version 1200 and 16-bit in the files of 3.0. */
static void ReadGeosetSkin(sizeBuf_t *buffer, mdxGeoset_t *geoset, uint32_t version) {
    uint32_t const count = MSG_ReadLong(buffer), size = version > MDX_VERSION_BYTE_SKIN ? 2 : 1;
    size_t const remain = buffer->cursize - buffer->readcount;
    uint8_t const *from = (uint8_t const *)buffer->data + buffer->readcount;
    if (count > remain / size || count != (uint32_t)geoset->num_vertices * MDX_SKIN_NUMBERS) {
        fprintf(stderr, "MDX: invalid SKIN of %u numbers (%d vertices)\n", count, geoset->num_vertices);
        geoset->num_texcoordChannels = -1; /* refused, as a bad UVBS is */
        buffer->readcount = buffer->cursize;
        return;
    }
    SAFE_DELETE(geoset->skin, ri.MemFree);
    if (!count) return;
    geoset->skin = ri.MemAlloc(count * sizeof(*geoset->skin));
    FOR_LOOP(i, count) {
        if (size == 1) geoset->skin[i] = from[i];
        else memcpy(geoset->skin + i, from + i * 2, 2);
    }
    buffer->readcount += count * size;
}

void ReadGeoset(sizeBuf_t *buffer, mdxGeoset_t *geoset, uint32_t version) {
    uint32_t header, uvset = 0;
    while (MSG_Read(buffer, &header, 4)) {
        switch (header) {
            case ID_VRTX: SFileReadArray2(buffer, geoset, vertices, sizeof(vec3_t)); break;
            case ID_NRMS: SFileReadArray2(buffer, geoset, normals, sizeof(vec3_t)); break;
            case ID_UVBS: {
                uint32_t count = MSG_ReadLong(buffer), sets = MAX(1, geoset->num_texcoordChannels);
                size_t bytes = (size_t)count * sizeof(vec2_t), remain = buffer->cursize - buffer->readcount;
                if (uvset >= sets || count != geoset->num_vertices || bytes > remain ||
                    sets - uvset > 1 + remain / (2 * sizeof(uint32_t)) || (!uvset && bytes && sets > remain / bytes)) {
                    fprintf(stderr, "MDX: invalid UVBS channel %u (%u vertices, %u channels)\n", uvset, count, sets);
                    geoset->num_texcoordChannels = -1;
                    buffer->readcount = buffer->cursize;
                    return;
                }
                /* Cave models have UV0 for the cliff and UV1 for their alpha-key overlay. The old reader
                 * replaced UV0 with each UVBS, leaking its allocation and streaking the cliff layer. */
                if (!uvset) {
                    geoset->num_texcoord = count;
                    geoset->texcoord = bytes ? ri.MemAlloc(bytes * sets) : NULL;
                }
                if (bytes) MSG_Read(buffer, geoset->texcoord + (size_t)uvset * count, bytes);
                uvset++;
                break;
            }
            case ID_PTYP: SFileReadArray2(buffer, geoset, primitiveTypes, sizeof(int)); break;
            case ID_PCNT: SFileReadArray2(buffer, geoset, primitiveCounts, sizeof(int)); break;
            case ID_PVTX: SFileReadArray2(buffer, geoset, triangles, sizeof(short)); break;
            case ID_GNDX: SFileReadArray2(buffer, geoset, vertexGroups, sizeof(char)); break;
            case ID_MTGC: SFileReadArray2(buffer, geoset, matrixGroupSizes, sizeof(int)); break;
            case ID_UVAS: MSG_Read(buffer, &geoset->num_texcoordChannels, sizeof(int)); break;
            case ID_MATS: ReadGeosetMatrices(buffer, geoset, version); break;
            case ID_TANG: SFileReadArray2(buffer, geoset, tangents, sizeof(vec4_t)); break;
            case ID_SKIN: ReadGeosetSkin(buffer, geoset, version); if (geoset->num_texcoordChannels < 0) return; break;
            default:
                PrintTag(header);
                break;
        }
    }
    if (geoset->num_vertices && uvset != MAX(1, geoset->num_texcoordChannels)) {
        fprintf(stderr, "MDX: geoset has %u UVBS channels, expected %d\n", uvset, geoset->num_texcoordChannels);
        geoset->num_texcoordChannels = -1;
    }
}

void ReadKeyTrack(sizeBuf_t *buffer, MODELKEYTRACKDATATYPE dataType, mdxKeyTrack_t **output) {
    uint32_t keyframeCount = MSG_ReadLong(buffer);
    MODELKEYTRACKTYPE keyTrackType = MSG_ReadLong(buffer);
    uint32_t globalSeqId = MSG_ReadLong(buffer);
    uint32_t const dataSize = GetModelKeyFrameSize(dataType, keyTrackType) * keyframeCount;
    *output = ri.MemAlloc(sizeof(mdxKeyTrack_t) + dataSize);
    (*output)->keyframeCount = keyframeCount;
    (*output)->datatype = dataType;
    (*output)->linetype = keyTrackType;
    (*output)->globalSeqId = globalSeqId;
    MSG_Read(buffer, (*output)->values, dataSize);
}

/* Version 1100 on: a list of textures, each with the shader's slot it goes to and its own flipbook. The colour's, slot
 * 0, is what a layer had before; the first of two for a slot stays. */
static void ReadLayerTextures(sizeBuf_t *buffer, mdxMaterialLayer_t *layer) {
    layer->shader = MSG_ReadLong(buffer);
    uint32_t const count = MSG_ReadLong(buffer);
    bool taken[MDX_LAYER_SLOTS] = { false };
    for (uint32_t i = 0; i < count && buffer->readcount < buffer->cursize; i++) {
        uint32_t const texture = MSG_ReadLong(buffer), slot = MSG_ReadLong(buffer);
        uint32_t tag = 0;
        mdxKeyTrack_t *flipbook = NULL;
        if (buffer->cursize - buffer->readcount >= 4) memcpy(&tag, buffer->data + buffer->readcount, 4);
        if (tag == ID_KMTF) buffer->readcount += 4, ReadKeyTrack(buffer, TDATA_INT1, &flipbook);
        if (slot < MDX_LAYER_SLOTS && !taken[slot]) {
            taken[slot] = true;
            layer->slots[slot] = texture;
            if (!slot) { layer->textureId = texture; layer->flipbook = flipbook; flipbook = NULL; }
        }
        SAFE_DELETE(flipbook, ri.MemFree);
    }
}

void ReadMaterialLayer(sizeBuf_t *buffer, mdxMaterialLayer_t *layer, uint32_t version) {
    uint32_t blockHeader;
    MSG_Read(buffer, &layer->blendMode, 4);
    MSG_Read(buffer, &layer->flags, 4);
    MSG_Read(buffer, &layer->textureId, 4);
    MSG_Read(buffer, &layer->transformId, 4);
    MSG_Read(buffer, &layer->coordId, 4);
    MSG_Read(buffer, &layer->staticAlpha, 4);
    layer->emissive = 1;
    memset(layer->slots, 0xff, sizeof(layer->slots));
    if (version >= MDX_VERSION_REFORGED) MSG_Read(buffer, &layer->emissive, 4);
    if (version >= MDX_VERSION_FRESNEL) {
        MSG_Read(buffer, &layer->fresnelColor, sizeof(vec3_t));
        MSG_Read(buffer, &layer->fresnelOpacity, 4);
        MSG_Read(buffer, &layer->fresnelTeamColor, 4);
    }
    if (version >= MDX_VERSION_LAYER_TEXTURES) ReadLayerTextures(buffer, layer);
    else layer->slots[MDX_SLOT_COLOR] = layer->textureId;
    while (MSG_Read(buffer, &blockHeader, 4)) {
        switch (blockHeader) {
            case ID_KMTA: ReadKeyTrack(buffer, TDATA_FLOAT1, &layer->alpha); break;
            case ID_KMTF: ReadKeyTrack(buffer, TDATA_INT1, &layer->flipbook); break;
            case ID_KMTE: ReadKeyTrack(buffer, TDATA_FLOAT1, &layer->emissiveTrack); break;
            case ID_KFC3: ReadKeyTrack(buffer, TDATA_FLOAT3, &layer->fresnelColorTrack); break;
            case ID_KFCA: ReadKeyTrack(buffer, TDATA_FLOAT1, &layer->fresnelOpacityTrack); break;
            case ID_KFTC: ReadKeyTrack(buffer, TDATA_FLOAT1, &layer->fresnelTeamColorTrack); break;
            default:
                PrintTag(blockHeader);
                break;
        }
    }
}

static void MDLX_FreeLayer(mdxMaterialLayer_t *layer) {
    SAFE_DELETE(layer->alpha, ri.MemFree);
    SAFE_DELETE(layer->flipbook, ri.MemFree);
    SAFE_DELETE(layer->emissiveTrack, ri.MemFree);
    SAFE_DELETE(layer->fresnelColorTrack, ri.MemFree);
    SAFE_DELETE(layer->fresnelOpacityTrack, ri.MemFree);
    SAFE_DELETE(layer->fresnelTeamColorTrack, ri.MemFree);
}

/* Before version 1100 the HD shader's textures are layers of their own, one for each slot in the slots' order, under the
 * shader's name. The first has the terms; the others become its slots and are not drawn. */
static void MDLX_JoinHdLayers(mdxMaterial_t *material, cstring_t shader) {
    if (strncmp(shader, "Shader_HD_", 10) || material->num_layers < MDX_LAYER_SLOTS) return;
    for (uint32_t slot = 1; slot < MDX_LAYER_SLOTS; slot++) {
        material->layers[0].slots[slot] = material->layers[slot].textureId;
        MDLX_FreeLayer(material->layers + slot);
    }
    material->layers[0].shader = MDX_SHADER_HD;
    material->num_layers -= MDX_LAYER_SLOTS - 1;
    memmove(material->layers + 1, material->layers + MDX_LAYER_SLOTS, (material->num_layers - 1) * sizeof(*material->layers));
}

void ReadMaterialLayers(sizeBuf_t *buffer, mdxMaterial_t *material, uint32_t version) {
    if (!(material->num_layers = MSG_ReadLong(buffer)))
        return;
    material->layers = ri.MemAlloc(sizeof(mdxMaterialLayer_t) * material->num_layers);
    FOR_LOOP(layerID, material->num_layers) {
        sizeBuf_t layer = FileReadBlock(buffer);
        ReadMaterialLayer(&layer, &material->layers[layerID], version);
        buffer->readcount += layer.readcount;
    }
}

void ReadMaterial(sizeBuf_t *buffer, mdxMaterial_t *material, uint32_t version) {
    uint32_t blockHeader;
    mdxObjectName_t shader = ""; /* its name; the layers carry a number instead from version 1100 on */
    material->priority = MSG_ReadLong(buffer);
    material->flags = MSG_ReadLong(buffer);
    if (version >= MDX_VERSION_REFORGED && version < MDX_VERSION_LAYER_TEXTURES) MSG_Read(buffer, &shader, sizeof(shader));
    while (MSG_Read(buffer, &blockHeader, 4)) {
        switch (blockHeader) {
            case ID_LAYS: ReadMaterialLayers(buffer, material, version); MDLX_JoinHdLayers(material, shader); break;
            case ID_KMTE: ReadKeyTrack(buffer, TDATA_FLOAT1, &material->emission); break;
            case ID_KMTA: ReadKeyTrack(buffer, TDATA_FLOAT1, &material->alpha); break;
            case ID_KMTF: ReadKeyTrack(buffer, TDATA_INT1, &material->flipbook); break;
            default:
                PrintTag(blockHeader);
                return;
        }
    };
}

void ReadTextureAnim(sizeBuf_t *buffer, mdxTextureAnim_t *textureAnim) {
    uint32_t blockHeader;
    while (MSG_Read(buffer, &blockHeader, 4)) {
        switch (blockHeader) {
            case ID_KTAT: ReadKeyTrack(buffer, TDATA_FLOAT3, &textureAnim->translation); break;
            case ID_KTAR: ReadKeyTrack(buffer, TDATA_FLOAT4, &textureAnim->rotation); break;
            case ID_KTAS: ReadKeyTrack(buffer, TDATA_FLOAT3, &textureAnim->scale); break;
            default:
                PrintTag(blockHeader);
                break;
        }
    }
}

void ReadNode(sizeBuf_t *buffer, mdxNode_t *node, uint32_t blockSize) {
    uint32_t blockEnd = buffer->readcount + blockSize;
    MSG_Read(buffer, &node->name, sizeof(mdxObjectName_t));
    node->node_id = MSG_ReadLong(buffer);
    node->parent_id = MSG_ReadLong(buffer);
    node->flags = MSG_ReadLong(buffer);
    
    while (buffer->readcount < blockEnd) {
        uint32_t blockHeader = 0; /* a short read leaves 0, which no block tag matches */
        MSG_Read(buffer, &blockHeader, 4);
        switch (blockHeader) {
            case ID_KGTR: ReadKeyTrack(buffer, TDATA_FLOAT3, &node->translation); break;
            case ID_KGRT: ReadKeyTrack(buffer, TDATA_FLOAT4, &node->rotation); break;
            case ID_KGSC: ReadKeyTrack(buffer, TDATA_FLOAT3, &node->scale); break;
            default:
                PrintTag(blockHeader);
                break;
        }
    }
}

void MSG_ReadOverflow(sizeBuf_t *buffer, void *dest, uint32_t bytes) {
    buffer->cursize += bytes;
    MSG_Read(buffer, dest, bytes);
}

void ReadBone(sizeBuf_t *buffer, mdxBone_t *bone) {
    ReadNode(buffer, &bone->node, buffer->cursize - buffer->readcount);
    MSG_ReadOverflow(buffer, &bone->geoset_id, sizeof(uint32_t));
    MSG_ReadOverflow(buffer, &bone->geoset_animation_id, sizeof(uint32_t));
}

void ReadHelper(sizeBuf_t *buffer, mdxHelper_t *helper) {
    ReadNode(buffer, &helper->node, buffer->cursize - buffer->readcount);
}

void ReadCollisionShape(sizeBuf_t *buffer, mdxCollisionShape_t *cs) {
    ReadNode(buffer, &cs->node, buffer->cursize - buffer->readcount);
    MSG_ReadOverflow(buffer, &cs->type, sizeof(uint32_t));
    /* Retail 1.29.2 ReadCLID (0x90c354) / ConvertCLID (0x914140):
     * 0=Box (24B), 1=Cylinder (20B: base, height, radius), 2=Sphere (16B), 3=Plane (8B: width, height). */
    switch (cs->type) {
        case SHAPETYPE_BOX:
            MSG_ReadOverflow(buffer, &cs->vertex[0], sizeof(vec3_t));
            MSG_ReadOverflow(buffer, &cs->vertex[1], sizeof(vec3_t));
            break;
        case SHAPETYPE_CYLINDER: {
            float height = 0.0f;
            MSG_ReadOverflow(buffer, &cs->vertex[0], sizeof(vec3_t));
            MSG_ReadOverflow(buffer, &height, sizeof(float));
            MSG_ReadOverflow(buffer, &cs->radius, sizeof(float));
            cs->vertex[1] = (vec3_t){ cs->vertex[0].x, cs->vertex[0].y, cs->vertex[0].z + height };
            break;
        }
        case SHAPETYPE_SPHERE:
            MSG_ReadOverflow(buffer, &cs->vertex[0], sizeof(vec3_t));
            MSG_ReadOverflow(buffer, &cs->radius, sizeof(float));
            break;
        case SHAPETYPE_PLANE:
            MSG_ReadOverflow(buffer, &cs->vertex[0].x, sizeof(float));
            MSG_ReadOverflow(buffer, &cs->vertex[0].y, sizeof(float));
            break;
        default:
            break;
    }
}

#define MSG_READ(buffer_t, VAR) \
MSG_Read(buffer_t, &VAR, sizeof(VAR));

/* Parse Classic PREM model-emitter data without folding it into PRE2 billboard semantics. */
void ReadParticleEmitter1(sizeBuf_t *buffer, mdxParticleEmitter1_t *pe) {
    uint32_t emitterSize = MSG_ReadLong(buffer), header;
    ReadNode(buffer, &pe->node, emitterSize - sizeof(emitterSize));
    MSG_READ(buffer, pe->EmissionRate);
    MSG_READ(buffer, pe->Gravity);
    MSG_READ(buffer, pe->Longitude);
    MSG_READ(buffer, pe->Latitude);
    MSG_Read(buffer, pe->path, sizeof(pe->path));
    pe->path[sizeof(pe->path) - 1] = '\0';
    MSG_READ(buffer, pe->LifeSpan);
    MSG_READ(buffer, pe->Speed);
    while (MSG_Read(buffer, &header, 4)) {
        switch (header) {
            case ID_KPEE: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.EmissionRate); break;
            case ID_KPEG: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Gravity); break;
            case ID_KPLN: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Longitude); break;
            case ID_KPLT: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Latitude); break;
            case ID_KPEL: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.LifeSpan); break;
            case ID_KPES: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Speed); break;
            case ID_KPEV: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Visibility); break;
            default: PrintTag(header); break;
        }
    }
}

void ReadParticleEmitter(sizeBuf_t *buffer, mdxParticleEmitter_t *pe) {
    uint32_t emitterSize = MSG_ReadLong(buffer), header;
    ReadNode(buffer, &pe->node, emitterSize - sizeof(emitterSize));
    MSG_READ(buffer, pe->Speed);
    MSG_READ(buffer, pe->Variation);
    MSG_READ(buffer, pe->Latitude);
    MSG_READ(buffer, pe->Gravity);
    MSG_READ(buffer, pe->LifeSpan);
    MSG_READ(buffer, pe->EmissionRate);
    MSG_READ(buffer, pe->Length);
    MSG_READ(buffer, pe->Width);
    MSG_READ(buffer, pe->FilterMode);
    if (pe->FilterMode >= MDX_PRE2_FILTER_COUNT) {
        fprintf(stderr, "MDX: ParticleEmitter2 '%s' has unsupported FilterMode %u; using Blend\n",
                pe->node.name, pe->FilterMode);
        pe->FilterMode = MDX_PRE2_FILTER_BLEND;
    }
    MSG_READ(buffer, pe->Rows);
    MSG_READ(buffer, pe->Columns);
    MSG_READ(buffer, pe->FrameFlags);
    MSG_READ(buffer, pe->TailLength);
    MSG_READ(buffer, pe->Time);
    MSG_READ(buffer, pe->SegmentColor);
    MSG_READ(buffer, pe->Alpha);
    MSG_READ(buffer, pe->ParticleScaling);
    /* MDX particle sizes are authored as small ParticleScaling floats; the
       shared R_DrawParticles pipeline used to render every particle at 2x, so
       the original game read these at 2x.  Commit 97a52d18 dropped the global
       `*2.0` when M2 moved to per-emitter size_value_scale curves, halving MDX
       particles.  Bake the 2x back in at load time so WC3 sizes match the
       original while the shared pipeline stays scale-agnostic. */
    FOR_LOOP(i, 3) pe->ParticleScaling[i] *= 2.0f;
    MSG_READ(buffer, pe->LifeSpanUVAnim);
    MSG_READ(buffer, pe->DecayUVAnim);
    MSG_READ(buffer, pe->TailUVAnim);
    MSG_READ(buffer, pe->TailDecayUVAnim);
    MSG_READ(buffer, pe->TextureID);
    MSG_READ(buffer, pe->Squirt);
    MSG_READ(buffer, pe->PriorityPlane);
    MSG_READ(buffer, pe->ReplaceableId);
    while (MSG_Read(buffer, &header, 4)) {
        switch (header) {
            case ID_KP2V: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Visibility); break;
            case ID_KP2E: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.EmissionRate); break;
            case ID_KP2W: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Width); break;
            case ID_KP2N: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Length); break;
            case ID_KP2S: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Speed); break;
            case ID_KP2L: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Latitude); break;
            case ID_KP2G: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Gravity); break;
            case ID_KP2R: ReadKeyTrack(buffer, TDATA_FLOAT1, &pe->keytracks.Variation); break;
            default:
                PrintTag(header);
                break;
        }
    }
}

void ReadRibbonEmitter(sizeBuf_t *buffer, mdxRibbonEmitter_t *ribbon) {
    uint32_t emitterSize = MSG_ReadLong(buffer), header;
    ReadNode(buffer, &ribbon->node, emitterSize - sizeof(emitterSize));
    MSG_READ(buffer, ribbon->heightAbove);
    MSG_READ(buffer, ribbon->heightBelow);
    MSG_READ(buffer, ribbon->alpha);
    MSG_READ(buffer, ribbon->color);
    MSG_READ(buffer, ribbon->lifespan);
    MSG_READ(buffer, ribbon->textureSlot);
    MSG_READ(buffer, ribbon->emissionRate);
    MSG_READ(buffer, ribbon->rows);
    MSG_READ(buffer, ribbon->columns);
    MSG_READ(buffer, ribbon->materialId);
    MSG_READ(buffer, ribbon->gravity);
    while (MSG_Read(buffer, &header, 4)) {
        switch (header) {
            case ID_KRVS: ReadKeyTrack(buffer, TDATA_FLOAT1, &ribbon->keytracks.Visibility); break;
            case ID_KRHA: ReadKeyTrack(buffer, TDATA_FLOAT1, &ribbon->keytracks.HeightAbove); break;
            case ID_KRHB: ReadKeyTrack(buffer, TDATA_FLOAT1, &ribbon->keytracks.HeightBelow); break;
            case ID_KRAL: ReadKeyTrack(buffer, TDATA_FLOAT1, &ribbon->keytracks.Alpha); break;
            case ID_KRCO: ReadKeyTrack(buffer, TDATA_FLOAT3, &ribbon->keytracks.Color); break;
            case ID_KRTX: ReadKeyTrack(buffer, TDATA_INT1, &ribbon->keytracks.TextureSlot); break;
            default:
                PrintTag(header);
                break;
        }
    }
}

void ReadCamera(sizeBuf_t *buffer, mdxCamera_t *camera) {
    uint32_t blockHeader;
    MSG_Read(buffer, &camera->name, sizeof(mdxObjectName_t));
    MSG_Read(buffer, &camera->pivot, sizeof(vec3_t));
    MSG_Read(buffer, &camera->fieldOfView, sizeof(float));
    MSG_Read(buffer, &camera->farClip, sizeof(float));
    MSG_Read(buffer, &camera->nearClip, sizeof(float));
    MSG_Read(buffer, &camera->targetPivot, sizeof(vec3_t));
    while (MSG_Read(buffer, &blockHeader, 4)) {
        switch (blockHeader) {
            case ID_KCTR: ReadKeyTrack(buffer, TDATA_FLOAT3, &camera->translation); break;
            case ID_KTTR: ReadKeyTrack(buffer, TDATA_FLOAT3, &camera->targetTranslation); break;
            case ID_KCRL: ReadKeyTrack(buffer, TDATA_FLOAT1, &camera->roll); break;
            default:
                break;
        }
    }
}

void ReadEvent(sizeBuf_t *buffer, mdxEvent_t *event) {
    ReadNode(buffer, &event->node, buffer->cursize - buffer->readcount);
    uint32_t blockHeader = 0; /* a short read leaves 0, which is not ID_KEVT */
    MSG_ReadOverflow(buffer, &blockHeader, 4);
    if (blockHeader == ID_KEVT) {
        MSG_ReadOverflow(buffer, &event->num_keys, sizeof(uint32_t));
        MSG_ReadOverflow(buffer, &event->globalSeqId, sizeof(uint32_t));
        event->keys = ri.MemAlloc(event->num_keys * sizeof(uint32_t));
        MSG_ReadOverflow(buffer, event->keys, event->num_keys * sizeof(uint32_t));
    } else {
        PrintTag(blockHeader);
    }
}

void ReadAttachment(sizeBuf_t *buffer, mdxAttachment_t *attachment) {
    uint32_t attachmentSize = MSG_ReadLong(buffer), header;
    ReadNode(buffer, &attachment->node, attachmentSize - sizeof(attachmentSize));
    MSG_Read(buffer, attachment->path, MODEL_ATTACHMENT_PATH_LENGTH);
    MSG_ReadLong(buffer);
    attachment->attachmentID = MSG_ReadLong(buffer);
    while (MSG_Read(buffer, &header, 4)) {
        switch (header) {
            case ID_KATV:
                ReadKeyTrack(buffer, TDATA_FLOAT1, &attachment->Visibility);
                break;
            default:
                PrintTag(header);
                break;
        }
    }
}

void ReadLight(sizeBuf_t *buffer, mdxLight_t *light, uint32_t version) {
    uint32_t lightSize = MSG_ReadLong(buffer), header;
    ReadNode(buffer, &light->node, lightSize - sizeof(lightSize));
    MSG_READ(buffer, light->type);
    if (version > MDX_VERSION_BYTE_SKIN) MSG_ReadLong(buffer); /* 0 in every file of 3.0 */
    MSG_READ(buffer, light->AttenuationStart);
    MSG_READ(buffer, light->AttenuationEnd);
    MSG_READ(buffer, light->Color);
    MSG_READ(buffer, light->Intensity);
    MSG_READ(buffer, light->AmbColor);
    MSG_READ(buffer, light->AmbIntensity);
    light->shade = MDLX_LIGHT_SHADE;
    if (version > MDX_VERSION_BYTE_SKIN) { MSG_READ(buffer, light->shade); MSG_READ(buffer, light->falloff); }
    while (MSG_Read(buffer, &header, 4)) {
        switch (header) {
            case ID_KLAV:
                ReadKeyTrack(buffer, TDATA_FLOAT1, &light->keytracks.Visibility);
                break;
            case ID_KLAC: ReadKeyTrack(buffer, TDATA_FLOAT3, &light->keytracks.Color); break;
            case ID_KLAI: ReadKeyTrack(buffer, TDATA_FLOAT1, &light->keytracks.Intensity); break;
            case ID_KLBC: ReadKeyTrack(buffer, TDATA_FLOAT3, &light->keytracks.AmbColor); break;
            case ID_KLBI:
                ReadKeyTrack(buffer, TDATA_FLOAT1, &light->keytracks.AmbIntensity);
                break;
            case ID_KLAS: ReadKeyTrack(buffer, TDATA_FLOAT1, &light->keytracks.AttenuationStart); break;
            case ID_KLAE: ReadKeyTrack(buffer, TDATA_FLOAT1, &light->keytracks.AttenuationEnd); break;
            default:
                PrintTag(header);
                break;
        }
    }

}

void ReadGeosetAnim(sizeBuf_t *buffer, mdxGeosetAnim_t *geosetAnim) {
    uint32_t blockHeader;
    MSG_Read(buffer, geosetAnim, 24);
    while (MSG_Read(buffer, &blockHeader, 4)) {
        switch (blockHeader) {
            case ID_KGAO: ReadKeyTrack(buffer, TDATA_FLOAT1, &geosetAnim->alphas); break;
            case ID_KGAC: ReadKeyTrack(buffer, TDATA_FLOAT3, &geosetAnim->colors); break;
            default:
                PrintTag(blockHeader);
                break;
        }
    };
}

mdxNode_t *MDLX_GetModelNodeWithObjectID(mdxModel_t *model, uint32_t objectID) {
    if (objectID == -1) {
        return NULL;
    }
    FOR_EACH_LIST(mdxBone_t, bone, model->bones) {
        if (bone->node.node_id == objectID) {
            return &bone->node;
        }
    }
    FOR_EACH_LIST(mdxHelper_t, helper, model->helpers) {
        if (helper->node.node_id == objectID) {
            return &helper->node;
        }
    }
    return NULL;
}

blockReadCode_t MDLX_ReadMODL(sizeBuf_t *sb, mdxModel_t *model) {
    MSG_Read(sb, &model->info, sizeof(mdxInfo_t));
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadVERS(sizeBuf_t *sb, mdxModel_t *model) {
    model->version = MSG_ReadLong(sb);
    if (model->version != MDX_VERSION_CLASSIC && (model->version < MDX_VERSION_REFORGED || model->version > MDX_VERSION_LAST)) {
        fprintf(stderr, "Usupported MDLX version %d\n", model->version);
        return BLOCKREAD_ERROR;
    } else {
        return BLOCKREAD_OK;
    }
}

blockReadCode_t MDLX_ReadEVTS(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, Event, events);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadGEOS(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_VERSIONED(sb, Geoset, geosets);
    FOR_EACH_LIST(mdxGeoset_t, geo, model->geosets)
        if (geo->num_texcoordChannels < 0) return BLOCKREAD_ERROR;
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadMTLS(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_VERSIONED(sb, Material, materials);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadTXAN(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, TextureAnim, textureAnims);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadBONE(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, Bone, bones);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadGEOA(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, GeosetAnim, geosetAnims);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadHELP(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, Helper, helpers);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadCLID(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, CollisionShape, collisionShapes);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadCAMS(sizeBuf_t *sb, mdxModel_t *model) {
    while (!FileIsAtEndOfBlock(sb)) {
        sizeBuf_t inner = FileReadBlock(sb);
        /* The files of 3.0 keep a flag, always 3, in the size's top byte. */
        if (model->version > MDX_VERSION_BYTE_SKIN) inner.cursize &= 0xffffff;
        if (inner.cursize < 4 || inner.cursize > sb->cursize - sb->readcount) return BLOCKREAD_ERROR;
        mdxCamera_t *camera = ri.MemAlloc(sizeof(mdxCamera_t));
        ReadCamera(&inner, camera);
        PUSH_BACK(mdxCamera_t, camera, model->cameras);
        sb->readcount += inner.cursize;
    }
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadSEQS(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_ARRAY(sb, Sequence, sequences);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadGLBS(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_ARRAY(sb, GlobalSequence, globalSequences);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadPIVT(sizeBuf_t *sb, mdxModel_t *model) {
    typedef vec3_t mdxVec3_t;
    MODEL_READ_ARRAY(sb, Vec3, pivots);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadTEXS(sizeBuf_t *sb, mdxModel_t *model) {
    // MODEL_READ_ARRAY(sb, Texture, textures);
    // TEXS records are fixed 268-byte file records; mdxTexture_t also carries runtime texid state.
    model->num_textures = sb->cursize / MDX_TEXTURE_RECORD_SIZE;
    if (model->num_textures <= 0) {
        return BLOCKREAD_OK;
    }

    model->textures = ri.MemAlloc(sizeof(mdxTexture_t) * model->num_textures);
    FOR_LOOP(i, model->num_textures) {
        mdxTexture_t *texture = &model->textures[i];
        if (!MSG_Read(sb, &texture->replaceableID, sizeof(uint32_t)) ||
            !MSG_Read(sb, texture->path, MDX_TEXTURE_PATH_LENGTH) ||
            !MSG_Read(sb, &texture->nWrapping, sizeof(uint32_t))) {
            return BLOCKREAD_ERROR;
        }
        texture->path[MDX_TEXTURE_PATH_LENGTH - 1] = '\0';
        texture->texid = -1;
    }
    return BLOCKREAD_OK;
}

/* Decode the PREM list as ParticleEmitter1 records; r_mdx_prem.c emits their model particles. */
blockReadCode_t MDLX_ReadPREM(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, ParticleEmitter1, emitters1);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadPRE2(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, ParticleEmitter, emitters);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadRIBB(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, RibbonEmitter, ribbons);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadATCH(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_LIST(sb, Attachment, attachments);
    return BLOCKREAD_OK;
}

blockReadCode_t MDLX_ReadLITE(sizeBuf_t *sb, mdxModel_t *model) {
    MODEL_READ_VERSIONED(sb, Light, lights);
    return BLOCKREAD_OK;
}

static void ReadPopcorn(sizeBuf_t *buffer, mdxPopcorn_t *corn) {
    uint32_t const size = (uint32_t)MSG_ReadLong(buffer), node = 4 + size;
    if (size < 4 + sizeof(mdxObjectName_t) + 12 || node + 32 + sizeof(corn->path) + sizeof(corn->states) > buffer->cursize) return;
    ReadNode(buffer, &corn->node, size - 4);
    buffer->readcount = node;
    MSG_Read(buffer, &corn->lifespan, sizeof(float));
    MSG_Read(buffer, &corn->rate, sizeof(float));
    MSG_Read(buffer, &corn->speed, sizeof(float));
    MSG_Read(buffer, corn->color, sizeof(corn->color));
    MSG_ReadLong(buffer); /* a replaceable texture, 0 in all of 3.0.1 but one whose program is missing */
    MSG_Read(buffer, corn->path, sizeof(corn->path));
    MSG_Read(buffer, corn->states, sizeof(corn->states));
    corn->path[sizeof(corn->path) - 1] = corn->states[sizeof(corn->states) - 1] = '\0';
    while (buffer->readcount + 16 <= buffer->cursize) {
        mdxKeyTrack_t *other = NULL;
        switch (MSG_ReadLong(buffer)) {
            case MAKEFOURCC('K','P','P','E'): ReadKeyTrack(buffer, TDATA_FLOAT1, &corn->rates); break;
            case MAKEFOURCC('K','P','P','A'): ReadKeyTrack(buffer, TDATA_FLOAT1, &corn->alphas); break;
            case MAKEFOURCC('K','P','P','V'): ReadKeyTrack(buffer, TDATA_FLOAT1, &corn->visibility); break;
            case MAKEFOURCC('K','P','P','C'): ReadKeyTrack(buffer, TDATA_FLOAT3, &other); break;
            case MAKEFOURCC('K','P','P','L'): case MAKEFOURCC('K','P','P','S'): ReadKeyTrack(buffer, TDATA_FLOAT1, &other); break;
            default: return;
        }
        SAFE_DELETE(other, ri.MemFree); /* no model of 3.0.1 has one */
    }
}

/* PopcornFX emitters. */
blockReadCode_t MDLX_ReadCORN(sizeBuf_t *sb, mdxModel_t *model) {
    while (!FileIsAtEndOfBlock(sb)) {
        sizeBuf_t inner = FileReadBlock(sb);
        inner.cursize = MAX(4, MIN(inner.cursize, sb->cursize - sb->readcount));
        mdxPopcorn_t *corn = ri.MemAlloc(sizeof(*corn));
        ReadPopcorn(&inner, corn);
        if (!model->hero_glow && !strcasecmp(corn->path, HERO_GLOW_PATH)) model->hero_glow = corn;
        PUSH_BACK(mdxPopcorn_t, corn, model->popcorn);
        sb->readcount += inner.cursize;
    }
    return BLOCKREAD_OK;
}

blockReader_t R_MDLX[] = {
    { ID_VERS, (blockReaderFunc_t)MDLX_ReadVERS },
    { ID_MODL, (blockReaderFunc_t)MDLX_ReadMODL },
    { ID_EVTS, (blockReaderFunc_t)MDLX_ReadEVTS },
    { ID_GEOS, (blockReaderFunc_t)MDLX_ReadGEOS },
    { ID_MTLS, (blockReaderFunc_t)MDLX_ReadMTLS },
    { ID_TXAN, (blockReaderFunc_t)MDLX_ReadTXAN },
    { ID_BONE, (blockReaderFunc_t)MDLX_ReadBONE },
    { ID_GEOA, (blockReaderFunc_t)MDLX_ReadGEOA },
    { ID_HELP, (blockReaderFunc_t)MDLX_ReadHELP },
    { ID_CAMS, (blockReaderFunc_t)MDLX_ReadCAMS },
    { ID_SEQS, (blockReaderFunc_t)MDLX_ReadSEQS },
    { ID_GLBS, (blockReaderFunc_t)MDLX_ReadGLBS },
    { ID_PIVT, (blockReaderFunc_t)MDLX_ReadPIVT },
    { ID_TEXS, (blockReaderFunc_t)MDLX_ReadTEXS },
    { ID_CLID, (blockReaderFunc_t)MDLX_ReadCLID },
    { ID_PREM, (blockReaderFunc_t)MDLX_ReadPREM },
    { ID_PRE2, (blockReaderFunc_t)MDLX_ReadPRE2 },
    { ID_RIBB, (blockReaderFunc_t)MDLX_ReadRIBB },
    { ID_ATCH, (blockReaderFunc_t)MDLX_ReadATCH },
    { ID_LITE, (blockReaderFunc_t)MDLX_ReadLITE },
    { ID_CORN, (blockReaderFunc_t)MDLX_ReadCORN },
    { ID_FAFX, (blockReaderFunc_t)MDLX_ReadFAFX },
    { ID_BPOS, (blockReaderFunc_t)MDLX_ReadBPOS },
    { 0 },
};

mdxBounds_t MDX_CalculateBounds(mdxModel_t const *model) {
    mdxBounds_t b = { 0 };
    bool have_vertices = false;
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets) {
        FOR_LOOP(i, geoset->num_vertices) {
            vec3_t const *vertex = geoset->vertices+i;
            have_vertices = true;
            b.box.min.x = MIN(vertex->x, b.box.min.x);
            b.box.min.y = MIN(vertex->y, b.box.min.y);
            b.box.min.z = MIN(vertex->z, b.box.min.z);
            b.box.max.x = MAX(vertex->x, b.box.max.x);
            b.box.max.y = MAX(vertex->y, b.box.max.y);
            b.box.max.z = MAX(vertex->z, b.box.max.z);
        }
    }
    /* Particle-only MDX models have no geoset vertices to measure. Their
     * MODL extents still describe the space occupied by PRE2 emitters and
     * must be retained so the world and model frustum cullers don't reject
     * the effect at the emitter anchor. */
    if (!have_vertices) {
        b = model->info.bounds;
        if (!isfinite(b.radius) || !isfinite(b.box.min.x) || !isfinite(b.box.min.y) ||
            !isfinite(b.box.min.z) || !isfinite(b.box.max.x) || !isfinite(b.box.max.y) ||
            !isfinite(b.box.max.z) || b.box.min.x > b.box.max.x ||
            b.box.min.y > b.box.max.y || b.box.min.z > b.box.max.z) {
            return (mdxBounds_t){ 0 };
        }
        if (b.radius <= 0.0f) {
            vec3_t const half_extent = {
                (b.box.max.x - b.box.min.x) * 0.5f,
                (b.box.max.y - b.box.min.y) * 0.5f,
                (b.box.max.z - b.box.min.z) * 0.5f,
            };
            b.radius = Vector3_len(&half_extent);
        }
        return b;
    }
    b.radius = MAX(b.radius, b.box.max.x - b.box.min.x);
    b.radius = MAX(b.radius, b.box.max.y - b.box.min.y);
    b.radius = MAX(b.radius, b.box.max.z - b.box.min.z);
    return b;
}

/* Register a node in the model's sparse node table and compact node list.  The
 * compact list lets MDLX_BindBoneMatrices iterate only the nodes a model
 * actually has instead of scanning all MDX_MAX_NODES slots every frame. */
static void MDLX_AddNode(mdxModel_t *model, mdxNode_t *node) {
    if (node->node_id >= MDX_MAX_NODES) {
        return;
    }
    if (!model->nodes[node->node_id]) {
        model->nodes[node->node_id] = node;
        model->node_list[model->num_nodes++] = node;
    }
}

/* Material indices are used by both the loader and renderer. Keep this lookup
 * beside model loading so headless loader tests do not depend on geoset draw
 * code just to resolve a model-owned material pointer. */
mdxMaterial_t *MDLX_MaterialAt(mdxModel_t const *model, uint32_t id) {
    mdxMaterial_t *material = model ? model->materials : NULL;
    for (; material && id > 0; id--)
        material = material->next;
    return material;
}

/* Load time: lay out each geoset's slice of an instance palette and decide whether the model can share
 * instanced draws at all. Light nodes make lighting per entity, ribbons need their pose in the alpha pass,
 * and texture animations and flipbooks make a layer's UVs or texture per entity. */
/* Sum max translation amplitude and max scale across bone/helper nodes so ray picking's
 * broadphase AABB never clips animated/hovering meshes whose MODL/SEQS extents are stale. */
static void MDLX_BakePickMotion(mdxModel_t *model) {
    model->pick_motion_pad = 0.0f;
    model->pick_scale = 1.0f;
    model->has_bone_rotation = false;
    FOR_LOOP(i, model->num_nodes) {
        mdxNode_t const *node = model->node_list[i];
        if ((node->rotation && node->rotation->keyframeCount > 0) || node == model->aim_node) model->has_bone_rotation = true;
        if (node->translation && node->translation->datatype == TDATA_FLOAT3) {
            uint32_t const stride = GetModelKeyFrameSize(node->translation->datatype, node->translation->linetype);
            float max_mag = 0.0f;
            FOR_LOOP(k, node->translation->keyframeCount) {
                vec3_t v;
                memcpy(&v, (char const *)node->translation->values + k * stride + sizeof(int), sizeof(v));
                if (isfinite(v.x) && isfinite(v.y) && isfinite(v.z)) {
                    float const mag = Vector3_len(&v);
                    if (mag > max_mag) max_mag = mag;
                }
            }
            model->pick_motion_pad += max_mag;
        }
        if (node->scale && node->scale->datatype == TDATA_FLOAT3) {
            uint32_t const stride = GetModelKeyFrameSize(node->scale->datatype, node->scale->linetype);
            FOR_LOOP(k, node->scale->keyframeCount) {
                vec3_t v;
                memcpy(&v, (char const *)node->scale->values + k * stride + sizeof(int), sizeof(v));
                if (isfinite(v.x) && isfinite(v.y) && isfinite(v.z)) {
                    float const s = MAX(fabsf(v.x), MAX(fabsf(v.y), fabsf(v.z)));
                    if (s > model->pick_scale) model->pick_scale = s;
                }
            }
        }
    }
}

void MDLX_PrepareInstancing(mdxModel_t *model) {
    MDLX_MeasureDetail(model);
    uint32_t ofs = 0, index = 0;
    bool ok = model->geosets && !model->lights && !model->ribbons;
    MDLX_ForgetTrsModel(model);
    /* Billboarded nodes face the camera through each instance's own transform; so do their descendants. */
    model->num_view_nodes = 0;
    model->num_trs_nodes = 0;
    model->aim_node = NULL;
    FOR_LOOP(i, model->num_nodes) {
        mdxNode_t *node = model->node_list[i];
        if (!model->aim_node && !strncasecmp(node->name, MDX_AIM_BONE, sizeof(node->name))) model->aim_node = node;
        node->flags &= ~(MDLXNODE_ViewDependent | MDLXNODE_CachedTrs);
        mdxNode_t const *up = node;
        for (uint32_t steps = 0; up && steps < MDX_MAX_NODES; steps++) { /* bounded: a parent cycle ends it */
            if (up->flags & MDLXNODE_FacesCamera) { node->flags |= MDLXNODE_ViewDependent; break; }
            up = up->parent_id < MDX_MAX_NODES ? model->nodes[up->parent_id] : NULL;
        }
        if (node->flags & MDLXNODE_ViewDependent) model->view_node_list[model->num_view_nodes++] = (uint16_t)i;
        if ((node->translation || node->rotation || node->scale) &&
            (!node->translation || node->translation->globalSeqId == UINT32_MAX) &&
            (!node->rotation || node->rotation->globalSeqId == UINT32_MAX) &&
            (!node->scale || node->scale->globalSeqId == UINT32_MAX)) {
            node->flags |= MDLXNODE_CachedTrs;
            model->trs_node_list[model->num_trs_nodes++] = (uint16_t)i;
        }
    }
    model->view_palette = false;
    uint32_t total_layers = 0;
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets) {
        geoset->index = index++;
        geoset->palette_ofs = ofs;
        /* MDLX_BindGeosetMatrixPalette binds MIN(count, BZ_BONE_PALETTE_MAX); keep one entry for a
         * geoset without a palette so its skin index 0 still reads an (identity) matrix. */
        ofs += MAX(1u, MIN((uint32_t)MAX(geoset->num_matrixPalette, 0), (uint32_t)BZ_BONE_PALETTE_MAX));
        mdxMaterial_t const *material = geoset->material ? geoset->material : MDLX_MaterialAt(model, (uint32_t)geoset->materialID);
        if (material) total_layers += (uint32_t)material->num_layers;
        FOR_LOOP(i, MAX(geoset->num_matrixPalette, 0)) FOR_LOOP(n, geoset->matrixPalette[i].count) {
            int const id = MDX_PaletteNodes(geoset, &geoset->matrixPalette[i])[n];
            if (id >= 0 && id < MDX_MAX_NODES && model->nodes[id] && (model->nodes[id]->flags & MDLXNODE_ViewDependent))
                model->view_palette = true;
        }
    }
    bool has_alpha = false;
    model->has_hd_material = false;
    FOR_EACH_LIST(mdxMaterial_t, material, model->materials) {
        has_alpha |= MDLX_IsBlendedMaterial(material);
        FOR_LOOP(i, material->num_layers) {
            mdxMaterialLayer_t const *layer = &material->layers[i];
            model->has_hd_material |= layer->shader == MDX_SHADER_HD;
            if (layer->transformId != UINT32_MAX || layer->flipbook || MDLX_HdLayerMoves(layer) ||
                layer->textureId >= (uint32_t)model->num_textures)
                ok = false;
        }
    }
    model->has_alpha_material = has_alpha;
    model->has_render_attachments = false;
    FOR_EACH_LIST(mdxAttachment_t, attachment, model->attachments) {
        if (attachment->path[0]) { model->has_render_attachments = true; break; }
    }
    model->has_global_events = false;
    FOR_EACH_LIST(mdxEvent_t, event, model->events) {
        if (event->globalSeqId != UINT32_MAX) { model->has_global_events = true; break; }
    }
    model->has_replaceable_11 = false;
    if (model->textures) FOR_LOOP(i, model->num_textures) {
        if (model->textures[i].replaceableID == 11) { model->has_replaceable_11 = true; break; }
    }
    MDLX_BakePickMotion(model);
    model->flags_baked = true;
    model->palette_size = ofs;
    model->instance_worst_texels = MDX_INSTANCE_MATRIX_TEXELS * (1 + ofs) +
        MDX_INSTANCE_RECORD_TEXELS * total_layers;
    model->instanced = ok;
}

/* Pure-CPU MDLX parse and structural wiring (no GL calls, no texture registration); safe on worker threads. */
mdxModel_t *R_ParseModelMDLX_CPU(void *data, uint32_t size) {
    mdxModel_t *model = ri.MemAlloc(sizeof(mdxModel_t));
    sizeBuf_t buffer = { .data = data, .cursize = size, .readcount = 4 };
    if (MSG_ReadBlock(&buffer, R_MDLX, model) != BLOCKREAD_OK) {
        MDLX_FreeParsedCPU(model);
        ri.MemFree(model);
        return NULL;
    }
    MDLX_LoadPopcorn(model);
    if (model->hero_glow && !model->plays_popcorn) MDLX_AddHeroGlow(model);
    FOR_EACH_LIST(mdxBone_t, bone, model->bones) MDLX_AddNode(model, &bone->node);
    FOR_EACH_LIST(mdxHelper_t, helper, model->helpers) MDLX_AddNode(model, &helper->node);
    FOR_EACH_LIST(mdxCollisionShape_t, shape, model->collisionShapes) MDLX_AddNode(model, &shape->node);
    FOR_EACH_LIST(mdxParticleEmitter1_t, emitter, model->emitters1) MDLX_AddNode(model, &emitter->node);
    FOR_EACH_LIST(mdxParticleEmitter_t, emitter, model->emitters) MDLX_AddNode(model, &emitter->node);
    FOR_EACH_LIST(mdxRibbonEmitter_t, ribbon, model->ribbons) MDLX_AddNode(model, &ribbon->node);
    FOR_EACH_LIST(mdxAttachment_t, attachment, model->attachments) MDLX_AddNode(model, &attachment->node);
    FOR_EACH_LIST(mdxLight_t, light, model->lights) MDLX_AddNode(model, &light->node);
    FOR_EACH_LIST(mdxEvent_t, event, model->events) MDLX_AddNode(model, &event->node);
    if (model->plays_popcorn) FOR_EACH_LIST(mdxPopcorn_t, corn, model->popcorn) MDLX_AddNode(model, &corn->node);
    FOR_EACH_LIST(mdxGeosetAnim_t, geosetAnim, model->geosetAnims) {
        mdxGeoset_t *geoset = model->geosets;
        for (uint32_t geosetID = geosetAnim->geosetId; geoset && geosetID > 0; geosetID--)
            geoset = geoset->next;
        if (geoset) geoset->geosetAnim = geosetAnim;
    }
    /* Rendering visits each geoset in multiple passes; keep its material
     * pointer after parsing instead of walking the MTLS linked list per draw. */
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets)
        geoset->material = MDLX_MaterialAt(model, (uint32_t)geoset->materialID);
    MDLX_PairLevels(model);
    MDX_SplitGeosets(model); /* geosets are found by their place in the file above, and nowhere after */
    model->bounds = MDX_CalculateBounds(model);
    MDLX_BoundPopcorn(model);
    return model;
}

mdxModel_t *R_LoadModelMDLX(void *data, uint32_t size) {
    mdxModel_t *model = R_ParseModelMDLX_CPU(data, size);
    if (!model) return NULL;
    FOR_LOOP(i, model->num_textures) {
        mdxTexture_t *tex = model->textures + i;
        if (!tex->path[0]) {
            tex->texid = -1;
            continue;
        }
        tex->texid = R_RegisterTextureFile(tex->path);
        texture_t const *loaded = R_FindTextureByID(tex->texid);
        tex->resolved = loaded;
        R_SetTextureWrap(loaded, tex->nWrapping & 0x1, tex->nWrapping & 0x2);
    }
    MDX_BuildBuffers(model);
    MDLX_PrepareInstancing(model);
    MDLX_SharePopcorn(model);
    return model;
}

void MDLX_ReleaseModelNode(mdxNode_t *node) {
    SAFE_DELETE(node->translation, ri.MemFree);
    SAFE_DELETE(node->rotation, ri.MemFree);
    SAFE_DELETE(node->scale, ri.MemFree);
}

void MDLX_ReleaseModelGeoset(mdxGeoset_t *geoset) {
    if (geoset->vaos) R_Call(glDeleteVertexArrays, ARRAY_COUNT(geoset->vaos), geoset->vaos);
    SAFE_DELETE(geoset->vaos, ri.MemFree);
    SAFE_DELETE(geoset->matrixPalette, ri.MemFree);

    SAFE_DELETE(geoset->next, MDLX_ReleaseModelGeoset);
    SAFE_DELETE(geoset->coarse, MDLX_ReleaseModelGeoset);
    SAFE_DELETE(geoset->vertices, ri.MemFree);
    SAFE_DELETE(geoset->normals, ri.MemFree);
    SAFE_DELETE(geoset->tangents, ri.MemFree);
    SAFE_DELETE(geoset->skin, ri.MemFree);
    SAFE_DELETE(geoset->texcoord, ri.MemFree);
    SAFE_DELETE(geoset->matrices, ri.MemFree);
    SAFE_DELETE(geoset->primitiveTypes, ri.MemFree);
    SAFE_DELETE(geoset->primitiveCounts, ri.MemFree);
    SAFE_DELETE(geoset->triangles, ri.MemFree);
    SAFE_DELETE(geoset->vertexGroups, ri.MemFree);
    SAFE_DELETE(geoset->matrixGroupSizes, ri.MemFree);
    SAFE_DELETE(geoset->bounds, ri.MemFree);
    SAFE_DELETE(geoset, ri.MemFree);
}

void MDLX_ReleaseModelMaterial(mdxMaterial_t *material) {
    SAFE_DELETE(material->next, MDLX_ReleaseModelMaterial);
    if (material->layers) {
        FOR_LOOP(i, material->num_layers) {
            MDLX_FreeLayer(material->layers + i);
        }
        ri.MemFree(material->layers);
    }
    SAFE_DELETE(material->emission, ri.MemFree);
    SAFE_DELETE(material->alpha, ri.MemFree);
    SAFE_DELETE(material->flipbook, ri.MemFree);
    SAFE_DELETE(material, ri.MemFree);
}

void MDLX_ReleaseModelTextureAnim(mdxTextureAnim_t *textureAnim) {
    SAFE_DELETE(textureAnim->next, MDLX_ReleaseModelTextureAnim);
    SAFE_DELETE(textureAnim->translation, ri.MemFree);
    SAFE_DELETE(textureAnim->rotation, ri.MemFree);
    SAFE_DELETE(textureAnim->scale, ri.MemFree);
    SAFE_DELETE(textureAnim, ri.MemFree);
}

void MDLX_ReleaseModelBone(mdxBone_t *bone) {
    MDLX_ReleaseModelNode(&bone->node);
    SAFE_DELETE(bone->next, MDLX_ReleaseModelBone);
    SAFE_DELETE(bone, ri.MemFree);
}

void MDLX_ReleaseModelGeosetAnim(mdxGeosetAnim_t *geosetAnim) {
    SAFE_DELETE(geosetAnim->next, MDLX_ReleaseModelGeosetAnim);
    SAFE_DELETE(geosetAnim->alphas, ri.MemFree);
    SAFE_DELETE(geosetAnim->colors, ri.MemFree);
    SAFE_DELETE(geosetAnim, ri.MemFree);
}

void MDLX_ReleaseModelHelper(mdxHelper_t *helper) {
    MDLX_ReleaseModelNode(&helper->node);
    SAFE_DELETE(helper->next, MDLX_ReleaseModelHelper);
    SAFE_DELETE(helper, ri.MemFree);
}

static void MDLX_ReleaseModelCollisionShape(mdxCollisionShape_t *shape) {
    MDLX_ReleaseModelNode(&shape->node);
    SAFE_DELETE(shape->next, MDLX_ReleaseModelCollisionShape);
    SAFE_DELETE(shape, ri.MemFree);
}

void MDLX_ReleaseModelLight(mdxLight_t *light) {
    MDLX_ReleaseModelNode(&light->node);
    SAFE_DELETE(light->next, MDLX_ReleaseModelLight);
    SAFE_DELETE(light->keytracks.Visibility, ri.MemFree);
    SAFE_DELETE(light->keytracks.Color, ri.MemFree);
    SAFE_DELETE(light->keytracks.Intensity, ri.MemFree);
    SAFE_DELETE(light->keytracks.AmbColor, ri.MemFree);
    SAFE_DELETE(light->keytracks.AmbIntensity, ri.MemFree);
    SAFE_DELETE(light->keytracks.AttenuationStart, ri.MemFree);
    SAFE_DELETE(light->keytracks.AttenuationEnd, ri.MemFree);
    SAFE_DELETE(light, ri.MemFree);
}

void MDLX_ReleaseModelEvent(mdxEvent_t *event) {
    MDLX_ReleaseModelNode(&event->node);
    SAFE_DELETE(event->next, MDLX_ReleaseModelEvent);
    SAFE_DELETE(event->keys, ri.MemFree);
    SAFE_DELETE(event, ri.MemFree);
}

/* Release a PREM linked list and every animation track owned by each emitter. */
void MDLX_ReleaseModelParticleEmitter1(mdxParticleEmitter1_t *emitter) {
    if (!emitter) return;
    MDLX_ReleaseModelNode(&emitter->node);
    SAFE_DELETE(emitter->keytracks.EmissionRate, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Gravity, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Longitude, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Latitude, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.LifeSpan, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Speed, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Visibility, ri.MemFree);
    SAFE_DELETE(emitter->next, MDLX_ReleaseModelParticleEmitter1);
    ri.MemFree(emitter);
}

void MDLX_ReleaseModelRibbon(mdxRibbonEmitter_t *ribbon) {
    MDLX_ReleaseModelNode(&ribbon->node);
    SAFE_DELETE(ribbon->next, MDLX_ReleaseModelRibbon);
    SAFE_DELETE(ribbon->keytracks.Visibility, ri.MemFree);
    SAFE_DELETE(ribbon->keytracks.HeightAbove, ri.MemFree);
    SAFE_DELETE(ribbon->keytracks.HeightBelow, ri.MemFree);
    SAFE_DELETE(ribbon->keytracks.Alpha, ri.MemFree);
    SAFE_DELETE(ribbon->keytracks.Color, ri.MemFree);
    SAFE_DELETE(ribbon->keytracks.TextureSlot, ri.MemFree);
    SAFE_DELETE(ribbon, ri.MemFree);
}

static void MDLX_ReleaseModelParticleEmitter(mdxParticleEmitter_t *emitter) {
    MDLX_ReleaseModelNode(&emitter->node);
    SAFE_DELETE(emitter->next, MDLX_ReleaseModelParticleEmitter);
    SAFE_DELETE(emitter->keytracks.Visibility, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.EmissionRate, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Width, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Length, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Speed, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Latitude, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Gravity, ri.MemFree);
    SAFE_DELETE(emitter->keytracks.Variation, ri.MemFree);
    ri.MemFree(emitter);
}

static void MDLX_ReleaseModelAttachment(mdxAttachment_t *attachment) {
    MDLX_ReleaseModelNode(&attachment->node);
    SAFE_DELETE(attachment->next, MDLX_ReleaseModelAttachment);
    SAFE_DELETE(attachment->Visibility, ri.MemFree);
    ri.MemFree(attachment);
}

static void MDLX_ReleaseModelCamera(mdxCamera_t *camera) {
    SAFE_DELETE(camera->next, MDLX_ReleaseModelCamera);
    SAFE_DELETE(camera->translation, ri.MemFree);
    SAFE_DELETE(camera->roll, ri.MemFree);
    SAFE_DELETE(camera->targetTranslation, ri.MemFree);
    ri.MemFree(camera);
}

void MDLX_ReleaseRibbonStates(mdxRibbonInstance_t *state) {
    SAFE_DELETE(state->next, MDLX_ReleaseRibbonStates);
    SAFE_DELETE(state->trails, ri.MemFree);
    SAFE_DELETE(state, ri.MemFree);
}

/* GPU geometry and palettes can belong to a terrain-fitted copy whose authored arrays are borrowed. */
void MDX_ReleaseBuffers(mdxModel_t *model) {
    FOR_EACH_MESH(geo, model) {
        if (geo->vaos) R_Call(glDeleteVertexArrays, ARRAY_COUNT(geo->vaos), geo->vaos);
        SAFE_DELETE(geo->vaos, ri.MemFree);
        ARRAY_COUNT(geo->vaos) = 0;
        SAFE_DELETE(geo->matrixPalette, ri.MemFree);
        geo->num_matrixPalette = 0;
    }
    if (model->buffers[0] || model->buffers[1] || model->buffers[BZ_MDX_UV_BUFFER] || model->buffers[BZ_MDX_TANGENT_BUFFER])
        R_Call(glDeleteBuffers, BZ_MDX_BUFFER_COUNT, model->buffers);
    memset(model->buffers, 0, sizeof(model->buffers));
}

/* Release only CPU-side parsed MDX structures without touching GL or main-thread registries. */
void MDLX_FreeParsedCPU(mdxModel_t *model) {
    if (!model) return;
    SAFE_DELETE(model->face, MDLX_FreeFace);
    SAFE_DELETE(model->ribbon_states, MDLX_ReleaseRibbonStates);
    SAFE_DELETE(model->ribbons, MDLX_ReleaseModelRibbon);
    SAFE_DELETE(model->emitters1, MDLX_ReleaseModelParticleEmitter1);
    SAFE_DELETE(model->emitters, MDLX_ReleaseModelParticleEmitter);
    SAFE_DELETE(model->attachments, MDLX_ReleaseModelAttachment);
    SAFE_DELETE(model->cameras, MDLX_ReleaseModelCamera);
    SAFE_DELETE(model->geosets, MDLX_ReleaseModelGeoset);
    SAFE_DELETE(model->materials, MDLX_ReleaseModelMaterial);
    SAFE_DELETE(model->textureAnims, MDLX_ReleaseModelTextureAnim);
    SAFE_DELETE(model->bones, MDLX_ReleaseModelBone);
    SAFE_DELETE(model->geosetAnims, MDLX_ReleaseModelGeosetAnim);
    SAFE_DELETE(model->helpers, MDLX_ReleaseModelHelper);
    SAFE_DELETE(model->collisionShapes, MDLX_ReleaseModelCollisionShape);
    SAFE_DELETE(model->lights, MDLX_ReleaseModelLight);
    SAFE_DELETE(model->events, MDLX_ReleaseModelEvent);
    SAFE_DELETE(model->textures, ri.MemFree);
    SAFE_DELETE(model->sequences, ri.MemFree);
    SAFE_DELETE(model->globalSequences, ri.MemFree);
    SAFE_DELETE(model->pivots, ri.MemFree);
    SAFE_DELETE(model->classic_sequences, ri.MemFree);
    model->hero_glow = NULL;
    SAFE_DELETE(model->popcorn, MDLX_ReleasePopcorn);
}

void MDLX_Release(mdxModel_t *model) {
    if (!model) return;
    SAFE_DELETE(model->classic, R_ReleaseModel);
    MDLX_ForgetPopcorn(model);
    MDLX_ReleaseSprites(model);
    MDLX_ForgetRibbonModel(model); /* drop registry entry and entity-less orphans before their model dies */
    MDLX_ForgetTrsModel(model);
    FOR_EACH_LIST(mdxParticleEmitter_t, emitter, model->emitters) MDLX_ForgetEmitterAccumulators(emitter);
    FOR_EACH_LIST(mdxParticleEmitter1_t, emitter, model->emitters1) MDLX_ForgetEmitterAccumulators(emitter);
    MDX_ReleaseBuffers(model);
    MDLX_FreeParsedCPU(model);
}
