#pragma once

#include "fs.h"
#include <zstd.h>

static uint32_t nav_u32(const uint8_t *data) {
    uint32_t value;
    memcpy(&value, data, sizeof value);
    return value;
}

static uint32_t nav_section_size(const uint8_t *data) {
    return ((uint32_t)(data[0] & 0x3f) << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | data[3];
}

static const uint8_t *nav_section(const uint8_t *data, size_t size, const char type[4],
                                  size_t *payload_size) {
    while (size >= 8) {
        unsigned length = nav_section_size(data);
        if (length < 8 || length > size) break;
        if (!memcmp(data + 4, type, 4)) {
            *payload_size = length - 8;
            return data + 8;
        }
        data += length;
        size -= length;
    }
    return NULL;
}

static uint8_t *read_map_rom(const char *path, size_t *length) {
    uint64_t handle;
    if (romfs_open(&handle, path, FS_OPEN_READ)) return NULL;
    int64_t size;
    uint8_t *data = NULL;
    if (!romfs_size(&size, handle) && size > 0 && size <= 32 * 1024 * 1024) {
        data = malloc((size_t)size);
        uint64_t read_size;
        if (data && (romfs_read(&read_size, handle, 0, data, (uint64_t)size) ||
                     read_size != (uint64_t)size)) {
            free(data);
            data = NULL;
        }
        if (data) *length = (size_t)size;
    }
    romfs_close(handle);
    return data;
}

static ZSTD_DDict *map_nav_dictionary(unsigned id) {
    static ZSTD_DDict *dictionary;
    static unsigned cached_id;
    if (dictionary && cached_id == id) return dictionary;
    size_t compressed_size;
    uint8_t *compressed = read_map_rom("content:/Pack/ZsDic.pack.zs", &compressed_size);
    if (!compressed) return NULL;
    unsigned long long capacity = ZSTD_getFrameContentSize(compressed, compressed_size);
    uint8_t *archive = capacity >= 32 && capacity <= 32 * 1024 * 1024 ? malloc((size_t)capacity) : NULL;
    size_t size = archive ? ZSTD_decompress(archive, (size_t)capacity, compressed, compressed_size) : 0;
    free(compressed);
    if (!archive) return NULL;
    ZSTD_DDict *loaded = NULL;
    if (!ZSTD_isError(size) && size >= 32 && !memcmp(archive, "SARC", 4) &&
        !memcmp(archive + 20, "SFAT", 4) && archive[6] == 0xff && archive[7] == 0xfe) {
        unsigned data_start = nav_u32(archive + 12);
        unsigned count = archive[26] | ((unsigned)archive[27] << 8);
        if (data_start >= 32 + count * 16 && data_start <= size) {
            for (unsigned i = 0; i < count && !loaded; i++) {
                const uint8_t *node = archive + 32 + 16 * i;
                unsigned first = nav_u32(node + 8), last = nav_u32(node + 12);
                if (last <= first || last > size - data_start) continue;
                const uint8_t *raw = archive + data_start + first;
                if (ZSTD_getDictID_fromDict(raw, last - first) == id)
                    loaded = ZSTD_createDDict(raw, last - first);
            }
        }
    }
    free(archive);
    if (loaded) {
        ZSTD_freeDDict(dictionary);
        dictionary = loaded;
        cached_id = id;
    }
    return loaded;
}

static const uint8_t *nav_array(const uint8_t *data, size_t data_size,
                                const uint8_t *item, uint32_t type, unsigned stride,
                                unsigned *count) {
    if (nav_u32(item) != type) return NULL;
    unsigned start = nav_u32(item + 4);
    unsigned entries = nav_u32(item + 8);
    if (!entries || start > data_size || entries > (data_size - start) / stride) return NULL;
    *count = entries;
    return data + start;
}

static void nav_vertex(const uint8_t *vertices, unsigned index, float xyz[3]) {
    memcpy(xyz, vertices + 16ull * index, 3 * sizeof *xyz);
}

static float nav_sample(const uint8_t *raw, size_t size, float world_x, float world_z,
                        unsigned layer, float nearby[3]) {
    if (size < 52 || memcmp(raw, "Phive\0\1\0", 8)) return NAN;
    unsigned origin = nav_u32(raw + 16), tag_name = nav_u32(raw + 28);
    if (origin > size || size - origin < 52 || tag_name < 4 || tag_name >= origin) return NAN;
    const unsigned tag_start = tag_name - 4;
    float x = world_x - from_bits(nav_u32(raw + origin + 16));
    float y_offset = from_bits(nav_u32(raw + origin + 32));
    float z = world_z - from_bits(nav_u32(raw + origin + 48));
    size_t tag_size, data_size, index_size, item_size;
    const uint8_t *tag = nav_section(raw + tag_start, origin - tag_start, "TAG0", &tag_size);
    if (!tag) return NAN;
    const uint8_t *data = nav_section(tag, tag_size, "DATA", &data_size);
    const uint8_t *index = nav_section(tag, tag_size, "INDX", &index_size);
    if (!data || !index) return NAN;
    const uint8_t *items = nav_section(index, index_size, "ITEM", &item_size);
    if (!items || item_size < 12 * 12) return NAN;
    // Havok 20220100 hkaiNavMesh faces, edges and vertices in the 1.2.1 world tiles.
    unsigned face_count, edge_count, vertex_count;
    const uint8_t *faces = nav_array(data, data_size, items + 9 * 12, 0x2000000f, 12, &face_count);
    const uint8_t *edges = nav_array(data, data_size, items + 10 * 12, 0x20000011, 20, &edge_count);
    const uint8_t *vertices = nav_array(data, data_size, items + 11 * 12, 0x20000013, 16, &vertex_count);
    if (!faces || !edges || !vertices) return NAN;

    float highest = -INFINITY;
    float closest_sq = 1.0f;
    for (unsigned i = 0; i < face_count; i++) {
        const uint8_t *face = faces + 12ull * i;
        unsigned first = nav_u32(face), count = face[8] | ((unsigned)face[9] << 8);
        if (count < 3 || first >= edge_count || count > edge_count - first) continue;
        const uint8_t *edge = edges + 20ull * first;
        unsigned a_index = nav_u32(edge), b_index = nav_u32(edge + 20);
        if (a_index >= vertex_count || b_index >= vertex_count) continue;
        float a[3], b[3];
        nav_vertex(vertices, a_index, a);
        nav_vertex(vertices, b_index, b);
        float center[3] = {0};
        unsigned valid = 0;
        for (; valid < count; valid++) {
            const unsigned vertex = nav_u32(edge + 20ull * valid);
            if (vertex >= vertex_count) break;
            float p[3];
            nav_vertex(vertices, vertex, p);
            for (unsigned axis = 0; axis < 3; axis++) center[axis] += p[axis];
        }
        if (valid != count) continue;
        for (unsigned axis = 0; axis < 3; axis++) center[axis] /= count;

        float previous[3];
        memcpy(previous, a, sizeof previous);
        // Offer an inset point on the nearest walkable face when the cursor is just outside it.
        for (unsigned j = 1; j <= count; j++) {
            unsigned next_index = j == count ? a_index : nav_u32(edge + 20ull * j);
            if (next_index >= vertex_count) break;
            float next[3];
            nav_vertex(vertices, next_index, next);
            float dx = next[0] - previous[0], dz = next[2] - previous[2];
            float length_sq = dx * dx + dz * dz;
            if (length_sq > 0.000001f) {
                float t = ((x - previous[0]) * dx + (z - previous[2]) * dz) / length_sq;
                t = fmaxf(0.0f, fminf(t, 1.0f));
                float edge_x = previous[0] + dx * t;
                float edge_z = previous[2] + dz * t;
                float offset_x = edge_x - x, offset_z = edge_z - z;
                float distance_sq = offset_x * offset_x + offset_z * offset_z;
                float y = previous[1] + t * (next[1] - previous[1]);
                if (distance_sq < closest_sq && y + y_offset > -1100.0f &&
                    y + y_offset < (layer == 2 ? -120.0f : 900.0f)) {
                    closest_sq = distance_sq;
                    float center_distance = hypotf(center[0] - edge_x, center[2] - edge_z);
                    float inset = fminf(1.0f, 0.5f / fmaxf(center_distance, 0.001f));
                    nearby[0] = world_x + offset_x + inset * (center[0] - edge_x);
                    nearby[1] = y_offset + y + inset * (center[1] - y);
                    nearby[2] = world_z + offset_z + inset * (center[2] - edge_z);
                }
            }
            memcpy(previous, next, sizeof previous);
        }
        for (unsigned j = 2; j < count; j++) {
            unsigned c_index = nav_u32(edge + 20ull * j);
            if (c_index >= vertex_count) break;
            float c[3];
            nav_vertex(vertices, c_index, c);
            float ux = b[0] - a[0], uz = b[2] - a[2];
            float vx = c[0] - a[0], vz = c[2] - a[2];
            float det = ux * vz - uz * vx;
            if (fabsf(det) > 0.000001f) {
                float dx = x - a[0], dz = z - a[2];
                float u = (dx * vz - dz * vx) / det;
                float v = (ux * dz - uz * dx) / det;
                if (u >= -0.00001f && v >= -0.00001f && u + v <= 1.00001f) {
                    float y = y_offset + a[1] + u * (b[1] - a[1]) + v * (c[1] - a[1]);
                    if (y > -1100.0f && y < (layer == 2 ? -120.0f : 900.0f))
                        highest = fmaxf(highest, y);
                }
            }
            memcpy(b, c, sizeof b);
        }
    }
    return highest;
}

static int read_nav_landing(unsigned layer, float x, float z, float *height, float nearby[3]) {
    if ((layer != 1 && layer != 2) || !is_world_map_point(x, z)) return 0;
    const unsigned tile_x = x == 5000.0f ? 39 : (unsigned)((x + 5000.0f) / 250.0f);
    const unsigned tile_z = z == 4000.0f ? 31 : (unsigned)((z + 4000.0f) / 250.0f);
    char path[112];
    snprintf(path, sizeof path, "content:/Phive/StitchedNavMesh/%s/X%u_Z%u.Nin_NX_NVN.bphnm.zs",
             layer == 2 ? "MinusField" : "MainField", tile_x, tile_z);
    size_t compressed_size;
    uint8_t *compressed = read_map_rom(path, &compressed_size);
    if (!compressed) return 0;
    unsigned long long capacity = ZSTD_getFrameContentSize(compressed, compressed_size);
    uint8_t *raw = capacity >= 52 && capacity <= 32 * 1024 * 1024 ? malloc((size_t)capacity) : NULL;
    unsigned id = ZSTD_getDictID_fromFrame(compressed, compressed_size);
    ZSTD_DDict *dictionary = raw && id ? map_nav_dictionary(id) : NULL;
    size_t size = 0;
    if (raw && dictionary) {
        ZSTD_DCtx *decoder = ZSTD_createDCtx();
        if (decoder) {
            size = ZSTD_decompress_usingDDict(decoder, raw, (size_t)capacity, compressed,
                                             compressed_size, dictionary);
            ZSTD_freeDCtx(decoder);
        }
    } else if (raw && !id) {
        size = ZSTD_decompress(raw, (size_t)capacity, compressed, compressed_size);
    }
    free(compressed);
    float y = raw && !ZSTD_isError(size) ? nav_sample(raw, size, x, z, layer, nearby) : NAN;
    free(raw);
    if (!isfinite(y)) return 0;
    *height = y;
    return 1;
}
