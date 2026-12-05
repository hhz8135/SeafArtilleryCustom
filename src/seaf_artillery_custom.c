#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "hellforge_mod.h"
#include "hellforge_components.h"
#include "hellforge_content.h"
#include "hellforge_functions.h"
#include "always_artillery.h"
#include "seaf_plan.h"

#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <string.h>

#if HF_MOD_SDK_VERSION != 20
#error SeafArtilleryCustom requires HellForge SDK 20
#endif

#define BUILD "25480438"
#define LOADER UINT64_C(0xA3D5F183F8A2B768)
#define LOADER_UNIT UINT64_C(0x9A61CD939A7E0256)
#define UNIT_RESOURCE_TYPE UINT64_C(0xE0A48D0BE9A7453F)
#define INI_NAME L"\\SeafArtilleryCustom.ini"

/* Placement patches the request's translation XYZ in-place for the duration of
 * SpawnEntity and restores the caller's bytes immediately after spawn_next. */
enum {
    INFO_POSE = 8,
    INFO_POS = INFO_POSE + SEAF_POSITION * (int)sizeof(float),
    RACK_LIMIT = 8,
    SPAWN_LOG_LIMIT = 12
};
_Static_assert(INFO_POSE + SEAF_MAT_FLOATS * sizeof(float) == 0x48, "SpawnInfo pose layout");
_Static_assert(INFO_POS == 0x38, "SpawnInfo translation offset");

typedef struct {
    uint32_t entity;
    unsigned slot;
    float pose[SEAF_MAT_FLOATS];
    bool has_pose;
    bool has_loading_floor;
} Rack;

typedef struct {
    void *manager;
    Rack racks[RACK_LIMIT];
    unsigned rack_count;
    float objectives[RACK_LIMIT][3];
    unsigned objective_count;
    unsigned early_slots;
    unsigned logged;
    unsigned shell_logs;
    float early_origin[3];
    bool early_origin_known;
    bool early_ambiguous;
    bool rack_overflow;
} Mission;

typedef struct {
    float original[3];
    float target[3];
    bool relocated;
} Placement;

static const HfApi *hf;
static HfMod *mod;
static SeafConfig config;
static Mission mission;
static HfFn_SpawnEntity spawn_next;
static HfFn_ChangeState state_next;
static HfFn_EntityDescriptor describe;
static HfFn_CanGetResource can_get_resource;
static _Thread_local Rack *active_rack;

enum {
    LOG_LOADER = 1u << 0, LOG_OBJECTIVE = 1u << 1, LOG_TERMINAL = 1u << 2,
    LOG_NO_POSE = 1u << 3, LOG_NO_LOADER = 1u << 4, LOG_GEOMETRY = 1u << 5,
    LOG_ASSET = 1u << 6, LOG_UNCONFIRMED = 1u << 7, LOG_SLOT = 1u << 8,
    LOG_RACK_LIMIT = 1u << 9, LOG_NON_AUTHORITY = 1u << 10, LOG_READONLY_INFO = 1u << 11,
    LOG_UNKNOWN_FLOOR = 1u << 12
};

static bool first_log(unsigned flag)
{
    if (mission.logged & flag) return false;
    mission.logged |= flag;
    return true;
}

static bool read_at(const void *address, void *out, size_t bytes)
{
    const uintptr_t at = (uintptr_t)address;
    return at && bytes <= UINTPTR_MAX - at && hf->read(at, out, bytes) == 0;
}

static bool range_writable(const void *address, size_t bytes)
{
    const uintptr_t at = (uintptr_t)address;
    if (!at || bytes > UINTPTR_MAX - at) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(address, &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT) return false;
    if ((mbi.Protect & PAGE_GUARD) ||
        !(mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)))
        return false;
    const uintptr_t base = (uintptr_t)mbi.BaseAddress;
    return at >= base && (at - base) <= mbi.RegionSize && bytes <= mbi.RegionSize - (at - base);
}

static bool read_spawn_pose(const uint8_t *info, float pose[SEAF_MAT_FLOATS])
{
    const uintptr_t at = (uintptr_t)info;
    return at && at <= UINTPTR_MAX - INFO_POSE &&
           read_at((const void *)(at + INFO_POSE), pose, SEAF_MAT_FLOATS * sizeof *pose) &&
           seaf_valid_pose(pose);
}

static const char *read_config(void)
{
    wchar_t path[MAX_PATH];
    const wchar_t suffix[] = L"\\CowboyBingus\\Helldivers2" INI_NAME;
    const wchar_t filename[] = INI_NAME;
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", path, ARRAYSIZE(path));
    HANDLE file = INVALID_HANDLE_VALUE;
    const char *source = "local_app_data";
    if (length && length <= ARRAYSIZE(path) - ARRAYSIZE(suffix)) {
        memcpy(path + length, suffix, sizeof suffix);
        file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (file == INVALID_HANDLE_VALUE) {
        source = "mod_folder";
        const char *folder = hf->mod_folder(mod);
        const int chars = folder && *folder ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                                                  folder, -1, path, ARRAYSIZE(path)) : 0;
        if (chars > 1 && (size_t)(chars - 1) <= ARRAYSIZE(path) - ARRAYSIZE(filename)) {
            memcpy(path + chars - 1, filename, sizeof filename);
            file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        }
    }
    if (file == INVALID_HANDLE_VALUE) return "built_in";
    char bytes[SEAF_INI_LIMIT + 1];
    DWORD got = 0;
    const bool read = ReadFile(file, bytes, sizeof bytes, &got, NULL) != 0;
    CloseHandle(file);
    if (!read || !seaf_parse_ini(&config, bytes, got))
        hf->log(mod, "stage=config reason=invalid_ini source=%s", source);
    return source;
}

static bool mission_phase(uint32_t state)
{
    return state == HF_STATE_PREPARE_MISSION || state == HF_STATE_MISSION;
}

static void change_state(void *game, uint32_t state, void *data)
{
    const uint32_t previous = hf->game_state(mod);
    /* The native enter handler can spawn the objective before the next tick. */
    if (state == HF_STATE_PREPARE_MISSION || !mission_phase(state) || !mission_phase(previous))
        mission = (Mission){0};
    state_next(game, state, data);
    if (!mission_phase(state)) mission = (Mission){0};
}

typedef struct {
    uint64_t resource;
    uint32_t entity;
    uint32_t unit;
} EntityIdentity;

static bool entity_identity(uint32_t entity, EntityIdentity *out)
{
    if (!describe) describe = hf_fn_EntityDescriptor(mod);
    return describe && entity && entity != UINT32_MAX && read_at(describe(entity), out, sizeof *out) &&
           out->entity == entity && out->resource;
}

static float distance_xy_squared(const float a[3], const float b[3])
{
    const float dx = a[0] - b[0], dy = a[1] - b[1];
    return dx * dx + dy * dy;
}

static void remember_objective(const float pos[3])
{
    if (mission.objective_count >= RACK_LIMIT) return;
    for (unsigned i = 0; i < mission.objective_count; ++i)
        if (distance_xy_squared(mission.objectives[i], pos) < 0.01f &&
            fabsf(mission.objectives[i][2] - pos[2]) < 0.10f) return;
    memcpy(mission.objectives[mission.objective_count++], pos, sizeof mission.objectives[0]);
}

static bool has_loading_floor(const float loader[SEAF_MAT_FLOATS])
{
    unsigned matched = 0;
    for (unsigned i = 0; i < mission.objective_count; ++i)
        if (seaf_has_loading_floor(loader, mission.objectives[i])) ++matched;
    return matched == 1;
}

static Rack *remember_rack(uint32_t entity)
{
    if (!entity || entity == UINT32_MAX) return NULL;
    for (unsigned i = 0; i < mission.rack_count; ++i)
        if (mission.racks[i].entity == entity) return &mission.racks[i];
    if (mission.rack_count == RACK_LIMIT) {
        mission.rack_overflow = true;
        if (first_log(LOG_RACK_LIMIT)) hf->log(mod, "stage=loader reason=tracking_limit");
        return NULL;
    }
    Rack *rack = &mission.racks[mission.rack_count++];
    *rack = (Rack){.entity = entity};
    return rack;
}

static Rack *nearest_rack(const float source[3])
{
    if (mission.rack_overflow) return NULL;
    Rack *closest = NULL;
    float best = 55.0f * 55.0f, second = best + 1000.0f;
    for (unsigned i = 0; i < mission.rack_count; ++i) {
        Rack *rack = &mission.racks[i];
        if (!rack->has_pose) continue;
        const float *point = rack->pose + SEAF_POSITION;
        if (fabsf(point[2] - source[2]) > SEAF_MAX_HEIGHT_DELTA) continue;
        const float distance = distance_xy_squared(source, point);
        if (distance < best) {
            if (closest) second = best;
            best = distance;
            closest = rack;
        } else if (distance < second) {
            second = distance;
        }
    }
    if (second - best < 64.0f || !closest) return NULL;
    if (mission.rack_count == 1 && !closest->slot && mission.early_origin_known && !mission.early_ambiguous &&
        distance_xy_squared(mission.early_origin, closest->pose + SEAF_POSITION) <= 55.0f * 55.0f)
        closest->slot = mission.early_slots;
    return closest;
}

static unsigned shell_slot(Rack *rack, const float *position)
{
    if (rack) {
        const unsigned slot = rack->slot;
        if (slot < SEAF_MAX_SHELLS * SEAF_TYPE_COUNT) ++rack->slot;
        return slot;
    }
    if (mission.rack_count || !position || mission.early_ambiguous) return UINT_MAX;
    if (!mission.early_origin_known) {
        memcpy(mission.early_origin, position, sizeof mission.early_origin);
        mission.early_origin_known = true;
    } else if (distance_xy_squared(mission.early_origin, position) > 55.0f * 55.0f) {
        mission.early_ambiguous = true;
        return UINT_MAX;
    }
    const unsigned slot = mission.early_slots;
    if (slot < SEAF_MAX_SHELLS * SEAF_TYPE_COUNT) ++mission.early_slots;
    return slot;
}

static uint64_t resource_unit(uint64_t resource)
{
    /* UnitComponentData provides the unit resource for the entity. */
    uint32_t stride = 0;
    uint64_t unit;
    const uintptr_t record = hf->component_record("UnitComponentData", resource, &stride);
    if (stride != sizeof(HfUnit) || !read_at((const void *)record, &unit, sizeof unit)) return 0;
    return unit;
}

static void log_shell(uint32_t entity, SeafType original, SeafType selected, unsigned slot,
                      bool remote, const Placement *move)
{
    if (mission.shell_logs >= SPAWN_LOG_LIMIT) return;
    ++mission.shell_logs;
    EntityIdentity id;
    const SeafShell *shell = &seaf_shells[selected];
    if (!entity_identity(entity, &id) || id.resource != shell->resource) {
        if (first_log(LOG_UNCONFIRMED))
            hf->log(mod, "stage=spawn_unconfirmed entity=%" PRIu32 " expected=%016" PRIx64,
                    entity, shell->resource);
        return;
    }
    hf->log(mod, "stage=%s entity=%" PRIu32 " slot=%u from=%s type=%s kind=%08" PRIx32
            " projectile=%" PRIu32 " relocated=%u", remote ? "remote_shell" : "shell", entity, slot,
            seaf_shells[original].key, shell->key, shell->kind, shell->projectile,
            (unsigned)(move && move->relocated));
    if (move)
        hf->log(mod, "stage=pose entity=%" PRIu32 " original=%.2f,%.2f,%.2f target=%.2f,%.2f,%.2f",
                entity, (double)move->original[0], (double)move->original[1], (double)move->original[2],
                (double)move->target[0], (double)move->target[1], (double)move->target[2]);
}

static uint64_t spawn_entity(void *manager, uint32_t entity, uint64_t resource, const uint8_t *info,
                             uint64_t s5, uint64_t s6)
{
    const SeafType original = seaf_type_for_resource(resource);
    if (!state_next || (original == SEAF_TYPE_COUNT && resource != LOADER && resource != HF_ENTITY_SEAF_ARTILLERY &&
         resource != HF_ENTITY_SEAF_ARTILLERY_TERMINAL) || !mission_phase(hf->game_state(mod)))
        return spawn_next(manager, entity, resource, info, s5, s6);

    if (mission.manager != manager) mission = (Mission){.manager = manager};
    if (original == SEAF_TYPE_COUNT) {
        Rack *parent = active_rack;
        uint64_t loader_unit = 0;
        if (resource == LOADER) {
            Rack *rack = remember_rack(entity);
            float pose[SEAF_MAT_FLOATS];
            if (rack) {
                rack->has_pose = read_spawn_pose(info, pose);
                loader_unit = resource_unit(LOADER);
                rack->has_loading_floor = rack->has_pose && loader_unit == LOADER_UNIT &&
                                          has_loading_floor(pose);
                if (rack->has_pose) memcpy(rack->pose, pose, sizeof rack->pose);
            }
            /* The engine can spawn the shells before this call returns. */
            active_rack = rack;
        } else if (resource == HF_ENTITY_SEAF_ARTILLERY) {
            float pose[SEAF_MAT_FLOATS];
            if (read_spawn_pose(info, pose)) remember_objective(pose + SEAF_POSITION);
        }
        const uint64_t result = spawn_next(manager, entity, resource, info, s5, s6);
        active_rack = parent;
        if (resource == LOADER) {
            EntityIdentity id;
            if (entity_identity(entity, &id) && id.resource == LOADER && first_log(LOG_LOADER)) {
                Rack *rack = remember_rack(entity);
                if (rack && rack->has_pose) {
                    const float *p = rack->pose;
                    hf->log(mod, "stage=loader entity=%" PRIu32 " unit=%016" PRIx64
                            " pos=%.3f,%.3f,%.3f x=%.3f,%.3f,%.3f y=%.3f,%.3f,%.3f z=%.3f,%.3f,%.3f loading_floor=%u",
                            entity, loader_unit, (double)p[12], (double)p[13], (double)p[14],
                            (double)p[0], (double)p[1], (double)p[2], (double)p[4], (double)p[5],
                            (double)p[6], (double)p[8], (double)p[9], (double)p[10], (unsigned)rack->has_loading_floor);
                } else {
                    hf->log(mod, "stage=loader entity=%" PRIu32 " early_slots=%u", entity, mission.early_slots);
                }
            }
        } else if (first_log(resource == HF_ENTITY_SEAF_ARTILLERY ? LOG_OBJECTIVE : LOG_TERMINAL)) {
            float pose[SEAF_MAT_FLOATS];
            if (read_spawn_pose(info, pose))
                hf->log(mod, "stage=objective entity=%" PRIu32 " resource=%016" PRIx64 " pos=%.2f,%.2f,%.2f",
                        entity, resource, (double)pose[12], (double)pose[13], (double)pose[14]);
            else
                hf->log(mod, "stage=objective entity=%" PRIu32 " resource=%016" PRIx64, entity, resource);
        }
        return result;
    }

    HfSession session = {.role = UINT32_MAX};
    uint8_t authority;
    hf->session(mod, &session);
    if ((session.role != HF_SESSION_HOST && session.role != HF_SESSION_SOLO) ||
        !read_at(info, &authority, sizeof authority) || authority != 1) {
        if (first_log(LOG_NON_AUTHORITY))
            hf->log(mod, "stage=passthrough reason=non_authoritative role=%" PRIu32, session.role);
        const uint64_t result = spawn_next(manager, entity, resource, info, s5, s6);
        if (session.role == HF_SESSION_JOINER) log_shell(entity, original, original, UINT_MAX, true, NULL);
        return result;
    }

    Placement move = {0};
    float original_pose[SEAF_MAT_FLOATS];
    const bool has_pose = read_spawn_pose(info, original_pose);
    Rack *rack = active_rack;
    if (!rack && has_pose) rack = nearest_rack(original_pose + SEAF_POSITION);
    const unsigned slot = shell_slot(rack, has_pose ? original_pose + SEAF_POSITION : NULL);
    SeafType selected = seaf_type_for_slot(&config, slot, original);
    if (config.custom && slot == UINT_MAX && first_log(LOG_SLOT))
        hf->log(mod, "stage=plan_fallback reason=ambiguous_slot");
    if (selected != original) {
        /* A mission stamp may have loaded the unit without its loadout package. */
        if (!can_get_resource) can_get_resource = hf_fn_CanGetResource(mod);
        const uint64_t unit = resource_unit(seaf_shells[selected].resource);
        if (!unit || !can_get_resource || can_get_resource(UNIT_RESOURCE_TYPE, unit) != 1) {
            if (first_log(LOG_ASSET))
                hf->log(mod, "stage=type_fallback reason=unit_unavailable type=%s", seaf_shells[selected].key);
            selected = original;
        }
    }

    const bool planned = has_pose && rack && rack->has_loading_floor &&
                         seaf_gather_position(&config, rack->pose, original_pose, slot, move.target);
    float saved[3];
    uint8_t *info_pos = NULL;
    if (planned) {
        memcpy(move.original, original_pose + SEAF_POSITION, sizeof move.original);
        uint8_t *candidate = (uint8_t *)((uintptr_t)info + INFO_POS);
        if (range_writable(candidate, sizeof saved)) {
            memcpy(saved, candidate, sizeof saved);
            memcpy(candidate, move.target, sizeof move.target);
            info_pos = candidate;
            move.relocated = true;
        } else if (first_log(LOG_READONLY_INFO)) {
            hf->log(mod, "stage=position_fallback reason=spawn_info_readonly");
        }
    } else if (config.gather) {
        const bool has_loader_pose = rack && rack->has_pose;
        const unsigned flag = !has_pose ? LOG_NO_POSE : !has_loader_pose ? LOG_NO_LOADER :
                              !rack->has_loading_floor ? LOG_UNKNOWN_FLOOR : LOG_GEOMETRY;
        if (first_log(flag))
            hf->log(mod, "stage=position_fallback reason=%s", flag == LOG_NO_POSE ? "invalid_spawn_pose" :
                    flag == LOG_NO_LOADER ? "loader_unavailable_or_ambiguous" :
                    flag == LOG_UNKNOWN_FLOOR ? "unrecognized_loading_floor" : "unsafe_point_or_full_layout");
    }

    const uint64_t result = spawn_next(manager, entity, seaf_shells[selected].resource, info, s5, s6);
    if (info_pos) memcpy(info_pos, saved, sizeof saved);
    log_shell(entity, original, selected, slot, false, planned ? &move : NULL);
    return result;
}

HF_MOD_EXPORT int hellforge_mod_init(const HfApi *api, HfMod *owner)
{
    if (!api || api->version != HF_MOD_SDK_VERSION ||
        api->size < offsetof(HfApi, hook_function) + sizeof api->hook_function ||
        !api->hook_function || !api->function || !api->log || !api->build_id || !api->mod_folder ||
        !api->read || !api->component_record || !api->session || !api->game_state)
        return 1;
    const char *build = api->build_id();
    if (!build || strcmp(build, BUILD) != 0) {
        api->log(owner, "stage=init reason=unsupported_game_build expected=" BUILD);
        return 1;
    }
    hf = api;
    mod = owner;
    config = seaf_defaults();
    mission = (Mission){0};
    const char *source = read_config();
    if (HF_HOOK(owner, ChangeState, change_state, &state_next) ||
        HF_HOOK(owner, SpawnEntity, spawn_entity, &spawn_next)) {
        api->log(owner, "stage=init reason=mapped_hook_refused");
        return 1;
    }
    if (always_artillery_init(api, owner, config.always_spawn)) {
        api->log(owner, "stage=init reason=always_artillery_init_failed");
        return 1;
    }
    api->log(owner, "stage=init config=%s always_spawn=%u mode=%s all_type=%s gather=%u height=%.2f",
             source, (unsigned)config.always_spawn, config.custom ? "custom" : "all",
             seaf_shells[config.all_type].key, (unsigned)config.gather, (double)config.height);
    return 0;
}

HF_MOD_EXPORT int hellforge_mod_unload(const HfApi *api, HfMod *owner, uint32_t reason)
{
    (void)reason;
    return always_artillery_unload(api, owner);
}
