#include <stdatomic.h>
#include <stdio.h>
#include "cpu.h"
#include "host.h"
#include "input.h"
#include "platform/platform.h"
#include "hooks.h"
#include "player.h"

extern void f_70006ba86c(Cpu *);
enum { BUTTON_A = 1, BUTTON_B = 2, BUTTON_Y = 8,
       BUTTON_TAB = (1 << 6) | (1 << 7), BUTTON_MENU = (1 << 10) | (1 << 11) };
enum { MAP_CLOSED, MAP_STAMP, MAP_CONFIRM, MAP_NO_HEIGHT, MAP_AIR_CONFIRM, MAP_CURSOR,
       MAP_RECOVERED, MAP_NEARBY, MAP_OFFSET_CONFIRM };

static _Atomic int map_state;
static _Atomic unsigned map_frame_ms, map_stamp_open;
static _Atomic unsigned selected_layer;
static _Atomic unsigned selected_xy[2];
static _Atomic unsigned close_stage;
static _Atomic unsigned estimated_landing_distance;
static _Atomic unsigned landing_recovered_ms;
static _Atomic unsigned landing_nearby_ms;
static int map_prepare_actor_move(uint64_t actor, const float xyz[3], float matrix[12]) {
    if (!actor || !mem_guest_readable(actor + 0x2c0, 36)) return 0;
    for (int row = 0; row < 3; row++) {
        if (!isfinite(xyz[row])) return 0;
        memcpy(&matrix[row*4], (const void *)(uintptr_t)(actor+0x2c0+12*row), 12);
        matrix[row*4+3] = xyz[row] + (row == 1 ? 1.0f : 0.0f);
    }
    return 1;
}

static void map_queue_actor_move(Cpu *current, uint64_t actor, const float matrix[12]) {
    Cpu call = *current;
    call.sp -= 64;
    memcpy((void *)(uintptr_t)call.sp, matrix, 12 * sizeof *matrix);
    call.x[0] = actor;
    call.x[1] = call.sp;
    call.x[2] = 0;
    f_70006ba86c(&call);
}

static int map_move_player(Cpu *current, const float xyz[3]) {
    uint64_t player = map_player();
    float player_matrix[12];
    if (!map_prepare_actor_move(player, xyz, player_matrix)) return 0;
    map_queue_actor_move(current, player, player_matrix);
    return 1;
}
static float from_bits(uint32_t bits) {
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static int map_recent(unsigned t) {
    unsigned updated = atomic_load(&map_frame_ms);
    return updated && t - updated <= 175;
}

static long height_cell_index(int grid_x, int grid_z) {
    int block_x = grid_x / 100;
    int block_z = grid_z / 100;
    return (block_z * 12 + block_x) * 10000L + (grid_z % 100) * 100 + grid_x % 100;
}

static int read_height_cell(FILE *file, unsigned layer_index, int grid_x, int grid_z, float *height) {
    if ((unsigned)grid_x >= 1200 || (unsigned)grid_z >= 1000) return 0;
    long index = (layer_index * 1200000L + height_cell_index(grid_x, grid_z)) * 4;
    return fseek(file, index, SEEK_SET) == 0
        && fread(height, sizeof *height, 1, file) == 1 && isfinite(*height);
}

static int read_height(unsigned layer, float x, float z, float *height, float nearby[3],
                       float search_radius) {
    if (layer > 2 || !isfinite(x) || !isfinite(z) || x < -6000 || x >= 6000 || z < -5000 || z >= 5000)
        return 0;
    int grid_x = (int)((x + 6000) / 10);
    int grid_z = (int)((z + 5000) / 10);
    unsigned layer_index = layer == 1 ? 0 : layer == 0 ? 1 : 2;
    FILE *file = fopen("totk-mod-data/map-travel/heights.bin", "rb");
    if (!file) return 0;
    int ok = read_height_cell(file, layer_index, grid_x, grid_z, height);
    if (ok) {
        // Samples lie at cell centers. Stay with the center height near gaps or cliffs.
        float dx = (x - (10.0f * grid_x - 5995.0f)) / 10.0f;
        float dz = (z - (10.0f * grid_z - 4995.0f)) / 10.0f;
        int next_x = grid_x + (dx < 0.0f ? -1 : 1);
        int next_z = grid_z + (dz < 0.0f ? -1 : 1);
        float along_x, along_z, diagonal;
        if (read_height_cell(file, layer_index, next_x, grid_z, &along_x) &&
            read_height_cell(file, layer_index, grid_x, next_z, &along_z) &&
            read_height_cell(file, layer_index, next_x, next_z, &diagonal)) {
            float low = fminf(fminf(*height, along_x), fminf(along_z, diagonal));
            float high = fmaxf(fmaxf(*height, along_x), fmaxf(along_z, diagonal));
            if (high - low <= 10.0f) {
                float u = fabsf(dx), v = fabsf(dz);
                *height = (1.0f - v) * ((1.0f - u) * *height + u * along_x) +
                          v * ((1.0f - u) * along_z + u * diagonal);
            }
        }
    }
    if (!ok && layer != 0) {
        // Only bridge a missing ground sample when nearby terrain surrounds it at a similar height.
        float neighbors[4];
        ok = read_height_cell(file, layer_index, grid_x - 1, grid_z, &neighbors[0])
          && read_height_cell(file, layer_index, grid_x + 1, grid_z, &neighbors[1])
          && read_height_cell(file, layer_index, grid_x, grid_z - 1, &neighbors[2])
          && read_height_cell(file, layer_index, grid_x, grid_z + 1, &neighbors[3]);
        if (ok) {
            float low = fminf(fminf(neighbors[0], neighbors[1]), fminf(neighbors[2], neighbors[3]));
            float high = fmaxf(fmaxf(neighbors[0], neighbors[1]), fmaxf(neighbors[2], neighbors[3]));
            ok = high - low <= 6.0f;
            if (ok) *height = high;
        }
    }
    if (nearby) {
        float best_dist_sq = search_radius * search_radius;
        int cells = (int)ceilf(search_radius / 10.0f);
        for (int nz = grid_z - cells; nz <= grid_z + cells; nz++) {
            for (int nx = grid_x - cells; nx <= grid_x + cells; nx++) {
                if (nx == grid_x && nz == grid_z) continue;
                float sample_x = 10.0f * nx - 5995.0f;
                float sample_z = 10.0f * nz - 4995.0f;
                float dx = sample_x - x, dz = sample_z - z;
                float dist_sq = dx * dx + dz * dz;
                if (dist_sq >= best_dist_sq) continue;
                float center;
                if (!read_height_cell(file, layer_index, nx, nz, &center) ||
                    (ok && fabsf(center - *height) > 12.0f)) continue;
                int flat = 1;
                for (int j = -1; j <= 1 && flat; j++) {
                    for (int i = -1; i <= 1 && flat; i++) {
                        float sample;
                        flat = read_height_cell(file, layer_index, nx + i, nz + j, &sample) &&
                               fabsf(sample - center) <= 5.0f;
                    }
                }
                if (!flat) continue;
                best_dist_sq = dist_sq;
                nearby[0] = sample_x;
                nearby[1] = center;
                nearby[2] = sample_z;
            }
        }
    }
    fclose(file);
    return ok;
}

static int is_world_map_point(float x, float z) {
    return x >= -5000.0f && x <= 5000.0f && z >= -4000.0f && z <= 4000.0f;
}

#include "map_navmesh.h"

static void read_distant_depth_landing(float x, float z, float nearby[3]) {
    if (!is_world_map_point(x, z)) return;
    const long count = 1200000;
    float *grid = malloc(count * sizeof *grid);
    if (!grid) return;
    FILE *file = fopen("totk-mod-data/map-travel/heights.bin", "rb");
    int loaded = file && fseek(file, 2 * count * (long)sizeof *grid, SEEK_SET) == 0 &&
                 fread(grid, sizeof *grid, count, file) == (size_t)count;
    if (file) fclose(file);
    if (!loaded) {
        free(grid);
        return;
    }
    float best = INFINITY;
    for (int gz = 101; gz < 899; gz++) {
        float sample_z = 10.0f * gz - 4995.0f;
        float dz = sample_z - z;
        if (dz * dz >= best) continue;
        for (int gx = 101; gx < 1099; gx++) {
            float sample_x = 10.0f * gx - 5995.0f;
            float dx = sample_x - x;
            float distance = dx * dx + dz * dz;
            if (distance >= best) continue;
            float center = grid[height_cell_index(gx, gz)];
            if (!isfinite(center) || center >= -120.0f) continue;
            int flat = 1;
            for (int j = -1; j <= 1 && flat; j++) {
                for (int i = -1; i <= 1 && flat; i++)
                    flat = fabsf(grid[height_cell_index(gx + i, gz + j)] - center) <= 5.0f;
            }
            if (!flat) continue;
            best = distance;
            nearby[0] = sample_x;
            nearby[1] = center;
            nearby[2] = sample_z;
        }
    }
    free(grid);
}

void mod_map_guide(Cpu *c) {
    if (!frame_step_world_us() || c->x[30] != 0x7001032c1cull) return;
    uint64_t map = c->x[0];
    atomic_store(&selected_layer, LD32(map + 0x2c0));
    atomic_store(&selected_xy[0], LD32(map + 0x2d0));
    atomic_store(&selected_xy[1], LD32(map + 0x2d4));
    int closed = MAP_CLOSED;
    atomic_compare_exchange_strong(&map_state, &closed, MAP_STAMP);
}

void mod_map_accept(Cpu *c) {
    (void)c;
    if (atomic_load(&map_state) == MAP_STAMP)
        atomic_store(&map_state, MAP_CLOSED);
}

int mod_ui_visible(void) {
    unsigned t = (unsigned)(frame_step_world_us() / 1000);
    if (atomic_load(&close_stage)) return MAP_CLOSED;
    if (!map_recent(t)) {
        unsigned recovered = atomic_load(&landing_recovered_ms);
        if (recovered && t - recovered < 3600) return MAP_RECOVERED;
        unsigned nearby = atomic_load(&landing_nearby_ms);
        return nearby && t - nearby < 3600 ? MAP_NEARBY : MAP_CLOSED;
    }
    int state = atomic_load(&map_state);
    return state == MAP_CLOSED ? MAP_CURSOR : state;
}

unsigned mod_estimated_landing_distance(void) {
    return atomic_load(&estimated_landing_distance);
}

void mod_pad(Cpu *c, uint64_t *buttons) {
    static _Atomic uint64_t prior, consumed;
    static float destination[3], departure[3], nearby[3];
    static float exact_destination[3];
    static unsigned landing_started_ms, landing_attempt_ms, landing_stable_ms;
    static float landing_stable_y;
    static int landing_adjusted;
    static int destination_is_air, exact_only;
    static unsigned destination_layer;
    uint64_t raw = *buttons;
    uint64_t pressed = raw & ~atomic_exchange(&prior, raw);
    uint64_t held = atomic_fetch_and(&consumed, raw) & raw;
    *buttons &= ~held;
    pressed &= ~held;
    unsigned t = (unsigned)(frame_step_world_us() / 1000);
    if (!t) return;
    if (landing_started_ms) {
        float xyz[3];
        if (mod_player_position(xyz) && isfinite(xyz[1])) {
            const unsigned elapsed = t - landing_started_ms;
            const unsigned attempt_elapsed = t - landing_attempt_ms;
            const float dx = xyz[0] - destination[0], dz = xyz[2] - destination[2];
            // The native move is queued, so position can still show the previous target.
            if (attempt_elapsed >= 750 && dx * dx + dz * dz > 144.0f) {
                landing_started_ms = 0;
            } else if (attempt_elapsed >= 1000 && xyz[1] < destination[1] - 85.0f) {
                // Collision can finish streaming after the player first falls through.
                float retry[3] = {destination[0], destination[1] + 25.0f, destination[2]};
                if (!exact_only && !landing_adjusted && elapsed >= 4200 && !isfinite(nearby[1])) {
                    float height;
                    read_height(destination_layer, destination[0], destination[2],
                                &height, nearby, 75.0f);
                    if (isfinite(nearby[1]))
                        rt_log("mods: expanded landing search found %.2f %.2f %.2f",
                               nearby[0], nearby[1], nearby[2]);
                }
                if (!exact_only && !landing_adjusted && elapsed >= 4200 && isfinite(nearby[1]) &&
                    map_move_player(c, nearby)) {
                    memcpy(destination, nearby, sizeof destination);
                    landing_adjusted = 1;
                    landing_attempt_ms = t;
                    landing_stable_ms = 0;
                    rt_log("mods: testing nearby landing at %.2f %.2f %.2f", nearby[0], nearby[1], nearby[2]);
                } else if (!landing_adjusted && elapsed < 9500 && map_move_player(c, retry)) {
                    landing_attempt_ms = t;
                    landing_stable_ms = 0;
                    rt_log("mods: retrying landing at %.2f %.2f %.2f", retry[0], retry[1], retry[2]);
                } else {
                    landing_started_ms = 0;
                    int returned = map_move_player(c, departure);
                    if (returned) atomic_store(&landing_recovered_ms, t);
                    rt_log("mods: landing recovery fell to %.2f; departure=%.2f %.2f %.2f returned=%d",
                           xyz[1], departure[0], departure[1], departure[2], returned);
                }
            } else if (attempt_elapsed >= 1500) {
                if (!landing_stable_ms || fabsf(xyz[1] - landing_stable_y) > 0.35f) {
                    landing_stable_ms = t;
                    landing_stable_y = xyz[1];
                } else if (t - landing_stable_ms >= 650) {
                    landing_started_ms = 0;
                    if (landing_adjusted) atomic_store(&landing_nearby_ms, t);
                    if (landing_adjusted)
                        rt_log("mods: %slanding settled at %.2f %.2f %.2f",
                               landing_adjusted ? "nearby " : "", xyz[0], xyz[1], xyz[2]);
                }
            }
        } else if (t - landing_started_ms > 12000) {
            landing_started_ms = 0;
        }
    }
    unsigned stage = atomic_load(&close_stage);
    if (stage) {
        const unsigned elapsed = t + 1 - stage;
        unsigned was_stamp = atomic_load(&map_stamp_open);
        *buttons = (elapsed < 110 || (elapsed >= 330 && elapsed < 440 && (was_stamp || map_recent(t))))
                 ? BUTTON_B : 0;
        if (elapsed >= 680) {
            if (!atomic_compare_exchange_strong(&close_stage, &stage, 0)) return;
            int has_departure = mod_player_position(departure) && isfinite(departure[1]);
            int moved = map_move_player(c, destination);
            if (moved) {
                atomic_store(&landing_recovered_ms, 0);
                atomic_store(&landing_nearby_ms, 0);
            }
            landing_started_ms = moved && has_departure && !destination_is_air ? t : 0;
            landing_attempt_ms = t;
            landing_stable_ms = 0;
            landing_adjusted = atomic_exchange(&estimated_landing_distance, 0) != 0;
            rt_log("mods: travel target=%.2f %.2f %.2f moved=%d",
                   destination[0], destination[1], destination[2], moved);
        }
        return;
    }
    if (!map_recent(t)) {
        atomic_store(&map_state, MAP_CLOSED);
        return;
    }
    int fallback = atomic_load(&map_stamp_open) ? MAP_STAMP : MAP_CLOSED;
    switch (atomic_load(&map_state)) {
    case MAP_CLOSED:
        if (pressed & BUTTON_Y) {
            landing_started_ms = 0;
            atomic_store(&map_state, MAP_CONFIRM);
            atomic_fetch_or(&consumed, BUTTON_Y);
            *buttons &= ~BUTTON_Y;
        }
        break;
    case MAP_STAMP:
        if (pressed & BUTTON_Y) {
            landing_started_ms = 0;
            atomic_store(&map_state, MAP_CONFIRM);
            atomic_fetch_or(&consumed, BUTTON_Y);
        }
        else if (pressed & (BUTTON_B | BUTTON_TAB | BUTTON_MENU)) atomic_store(&map_state, MAP_CLOSED);
        *buttons &= ~BUTTON_Y;
        break;
    case MAP_NO_HEIGHT:
        *buttons = 0;
        if (pressed & BUTTON_B) {
            atomic_store(&map_state, fallback);
            atomic_fetch_or(&consumed, BUTTON_B);
        }
        break;
    case MAP_AIR_CONFIRM:
    case MAP_OFFSET_CONFIRM:
        *buttons = 0;
        if (pressed & BUTTON_B) {
            atomic_store(&map_state, fallback);
            atomic_fetch_or(&consumed, BUTTON_B);
        }
        else if (pressed & BUTTON_A) {
            atomic_fetch_or(&consumed, BUTTON_A);
            atomic_store(&map_state, MAP_CLOSED);
            atomic_store(&close_stage, t + 1);
        } else if (atomic_load(&map_state) == MAP_OFFSET_CONFIRM && (pressed & BUTTON_Y)) {
            atomic_fetch_or(&consumed, BUTTON_Y);
            memcpy(destination, exact_destination, sizeof destination);
            destination_is_air = destination_layer == 0;
            exact_only = 1;
            rt_log("mods: exact map point above terrain estimate %.2f %.2f %.2f",
                   destination[0], destination[1], destination[2]);
            atomic_store(&estimated_landing_distance, 0);
            atomic_store(&map_state, MAP_CLOSED);
            atomic_store(&close_stage, t + 1);
        }
        break;
    case MAP_CONFIRM:
        *buttons = 0;
        if (pressed & BUTTON_B) {
            atomic_store(&map_state, fallback);
            atomic_fetch_or(&consumed, BUTTON_B);
        }
        else if (pressed & BUTTON_A) {
            atomic_fetch_or(&consumed, BUTTON_A);
            const unsigned layer = atomic_load(&selected_layer);
            destination_layer = layer;
            exact_only = 0;
            destination[0] = from_bits(atomic_load(&selected_xy[0]));
            destination[2] = -from_bits(atomic_load(&selected_xy[1]));
            rt_log("mods: map confirm layer=%u x=%.2f z=%.2f", layer, destination[0], destination[2]);
            atomic_store(&estimated_landing_distance, 0);
            nearby[1] = NAN;
            int has_height = read_height(layer, destination[0], destination[2],
                                         &destination[1], nearby, 35.0f);
            float nearby_nav[3] = {NAN, NAN, NAN};
            if (!has_height &&
                read_nav_landing(layer, destination[0], destination[2], &destination[1],
                                 nearby_nav)) {
                has_height = 1;
                rt_log("mods: navigation mesh landing height=%.2f layer=%u", destination[1], layer);
            }
            if (!has_height && !isfinite(nearby[1]))
                read_height(layer, destination[0], destination[2], &destination[1], nearby, 75.0f);
            if (!has_height && (layer == 1 || layer == 2) && !isfinite(nearby[1])) {
                read_height(layer, destination[0], destination[2], &destination[1], nearby, 500.0f);
                if (layer == 2 && !isfinite(nearby[1]))
                    read_distant_depth_landing(destination[0], destination[2], nearby);
            }
            if (has_height) {
                destination_is_air = 0;
                atomic_store(&map_state, MAP_CLOSED);
                atomic_store(&close_stage, t + 1);
            } else if (isfinite(nearby_nav[1]) || isfinite(nearby[1])) {
                const int nav = isfinite(nearby_nav[1]);
                const float *landing = nav ? nearby_nav : nearby;
                const float offset = hypotf(landing[0] - destination[0], landing[2] - destination[2]);
                const unsigned distance = (unsigned)ceilf(offset);
                const float clearance = nav ? 3.0f : (layer != 0 && offset < 75.0f ? 8.0f : 30.0f);
                exact_destination[0] = destination[0];
                exact_destination[1] = landing[1] + clearance;
                exact_destination[2] = destination[2];
                destination_is_air = 0;
                memcpy(destination, landing, sizeof destination);
                atomic_store(&estimated_landing_distance, distance);
                rt_log("mods: offset landing offer distance=%u xyz=%.2f %.2f %.2f navmesh=%d",
                       distance, destination[0], destination[1], destination[2], nav);
                atomic_store(&map_state, MAP_OFFSET_CONFIRM);
            } else if (layer <= 2 && is_world_map_point(destination[0], destination[2])) {
                float surface_height;
                destination_is_air = layer != 2;
                exact_only = 1;
                if (layer == 2) {
                    destination[1] = -480.0f;
                } else {
                    destination[1] = read_height(1, destination[0], destination[2], &surface_height, NULL, 0.0f)
                                   ? fmaxf(800.0f, surface_height + 200.0f) : 1200.0f;
                }
                atomic_store(&map_state, MAP_AIR_CONFIRM);
            } else {
                atomic_store(&map_state, MAP_NO_HEIGHT);
            }
        }
        break;
    }
}
int mod_player_position(float xyz[3]) {
    uint64_t player = map_player();
    if (!player || !mem_guest_readable(player + 0x2b4, 12)) return 0;
    memcpy(xyz, (void *)(uintptr_t)(player + 0x2b4), 12);
    return isfinite(xyz[0]) && isfinite(xyz[2]);
}
void mod_map_frame(Cpu *c) {
    unsigned now = (unsigned)(frame_step_world_us() / 1000);
    if (!now) return;
    uint64_t map = c->x[0];
    uint64_t box = map_read_ptr(map + 0x248);
    uint64_t animation = box ? map_read_ptr(box + 0x20) : 0;
    unsigned box_state = animation && mem_guest_readable(animation + 0x91, 1)
                       ? LD8(animation + 0x91) : 0;
    int stamp = box_state == 1 || box_state == 2;
    atomic_store(&map_stamp_open, stamp);
    int previous = atomic_load(&map_state);
    if (previous == MAP_CLOSED || previous == MAP_STAMP) {
        atomic_store(&selected_layer, LD32(map + 0x2c0));
        atomic_store(&selected_xy[0], LD32(map + 0x2d0));
        atomic_store(&selected_xy[1], LD32(map + 0x2d4));
        if (previous == MAP_STAMP && !stamp)
            atomic_compare_exchange_strong(&map_state, &previous, MAP_CLOSED);
    }
    atomic_store(&map_frame_ms, now);
}
