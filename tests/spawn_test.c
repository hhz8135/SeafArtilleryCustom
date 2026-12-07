#undef NDEBUG
#include <assert.h>
#include <stdio.h>

#include "seaf_artillery_custom.c"

enum { LOADER_ENTITY = 1, MARKER_ENTITY, TERMINAL_ENTITY, FIRST_SHELL };

typedef struct {
    uint8_t bytes[INFO_POSE + SEAF_MAT_FLOATS * sizeof(float)];
} SpawnInfo;

static int fixture_manager;
static EntityIdentity identity;
static uint64_t loader_model;
static bool spawn_nested_shells;
static float shell_positions[SEAF_GATHER_SLOTS][3];
static unsigned shells_spawned;

static void fixture_log(HfMod *owner, const char *format, ...)
{
    (void)owner;
    (void)format;
}

static int fixture_read(uintptr_t address, void *out, size_t size)
{
    memcpy(out, (const void *)address, size);
    return 0;
}

static uintptr_t fixture_component(const char *component, uint64_t resource, uint32_t *stride)
{
    assert(strcmp(component, "UnitComponentData") == 0 && resource == LOADER);
    *stride = sizeof(HfUnit);
    return (uintptr_t)&loader_model;
}

static uint32_t fixture_phase(HfMod *owner)
{
    (void)owner;
    return HF_STATE_MISSION;
}

static void fixture_session(HfMod *owner, HfSession *session)
{
    (void)owner;
    session->role = HF_SESSION_SOLO;
}

static void fixture_state(void *game, uint32_t state, void *data)
{
    (void)game;
    (void)state;
    (void)data;
}

static uint8_t *fixture_describe(uint32_t entity)
{
    return entity == identity.entity ? (uint8_t *)&identity : NULL;
}

static void dispatch_spawn(uint32_t entity, uint64_t resource, const float pose[SEAF_MAT_FLOATS])
{
    SpawnInfo info = {.bytes = {1}};
    memcpy(info.bytes + INFO_POSE, pose, SEAF_MAT_FLOATS * sizeof *pose);
    const SpawnInfo before = info;
    assert(spawn_entity(&fixture_manager, entity, resource, info.bytes, 0, 0) == entity);
    assert(memcmp(&info, &before, sizeof info) == 0);
}

static void shell_pose(const float loader[SEAF_MAT_FLOATS], unsigned slot, float out[SEAF_MAT_FLOATS])
{
    const float *pos = loader + SEAF_POSITION;
    const float shell[SEAF_MAT_FLOATS] = {
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, pos[0] - 9, pos[1] + slot, pos[2], 1
    };
    memcpy(out, shell, sizeof shell);
}

static void dispatch_shells(const float loader[SEAF_MAT_FLOATS])
{
    for (unsigned slot = 0; slot < SEAF_GATHER_SLOTS; ++slot) {
        float shell[SEAF_MAT_FLOATS];
        shell_pose(loader, slot, shell);
        dispatch_spawn(FIRST_SHELL + slot, seaf_shells[SEAF_MINI_NUKE].resource, shell);
    }
}

static uint64_t fixture_spawn(void *manager, uint32_t entity, uint64_t resource, const uint8_t *info,
                              uint64_t s5, uint64_t s6)
{
    assert(manager == &fixture_manager && s5 == 0 && s6 == 0);
    if (resource == LOADER && spawn_nested_shells) {
        float loader[SEAF_MAT_FLOATS];
        memcpy(loader, info + INFO_POSE, sizeof loader);
        dispatch_shells(loader);
    }
    if (seaf_type_for_resource(resource) != SEAF_TYPE_COUNT) {
        assert(entity == FIRST_SHELL + shells_spawned && shells_spawned < SEAF_GATHER_SLOTS);
        memcpy(shell_positions[shells_spawned++], info + INFO_POS, sizeof shell_positions[0]);
    }
    identity = (EntityIdentity){.resource = resource, .entity = entity};
    return entity;
}

static void reset_fixture(uint64_t unit, bool nested)
{
    static const HfApi api = {
        .read = fixture_read, .component_record = fixture_component, .log = fixture_log,
        .session = fixture_session, .game_state = fixture_phase,
    };
    hf = &api;
    config = seaf_defaults();
    mission = (Mission){0};
    assert(active_rack == NULL);
    spawn_next = fixture_spawn;
    state_next = fixture_state;
    describe = fixture_describe;
    loader_model = unit;
    spawn_nested_shells = nested;
    shells_spawned = 0;
}

static void check_positions(const float loader[SEAF_MAT_FLOATS], bool gathered)
{
    assert(shells_spawned == SEAF_GATHER_SLOTS);
    for (unsigned slot = 0; slot < SEAF_GATHER_SLOTS; ++slot) {
        float shell[SEAF_MAT_FLOATS];
        shell_pose(loader, slot, shell);
        float expected[3];
        memcpy(expected, shell + SEAF_POSITION, sizeof expected);
        if (gathered) {
            assert(seaf_gather_position(&config, loader, shell, slot, expected));
            assert(memcmp(expected, shell + SEAF_POSITION, sizeof expected) != 0);
        }
        assert(memcmp(shell_positions[slot], expected, sizeof expected) == 0);
    }
}

static void check_orders(const float loader[SEAF_MAT_FLOATS], const float marker[SEAF_MAT_FLOATS])
{
    reset_fixture(LOADER_UNIT, true);
    dispatch_spawn(MARKER_ENTITY, HF_ENTITY_SEAF_ARTILLERY, marker);
    dispatch_spawn(LOADER_ENTITY, LOADER, loader);
    dispatch_spawn(TERMINAL_ENTITY, HF_ENTITY_SEAF_ARTILLERY_TERMINAL, marker);
    check_positions(loader, true);

    reset_fixture(LOADER_UNIT, true);
    dispatch_spawn(LOADER_ENTITY, LOADER, loader);
    dispatch_spawn(MARKER_ENTITY, HF_ENTITY_SEAF_ARTILLERY, marker);
    dispatch_spawn(TERMINAL_ENTITY, HF_ENTITY_SEAF_ARTILLERY_TERMINAL, marker);
    check_positions(loader, true);

    reset_fixture(LOADER_UNIT, false);
    dispatch_spawn(TERMINAL_ENTITY, HF_ENTITY_SEAF_ARTILLERY_TERMINAL, marker);
    dispatch_spawn(LOADER_ENTITY, LOADER, loader);
    dispatch_spawn(MARKER_ENTITY, HF_ENTITY_SEAF_ARTILLERY, marker);
    dispatch_shells(loader);
    check_positions(loader, true);
}

int main(void)
{
    /* Seven marker offsets for the eight layouts cleared for the shared floor. */
    const float offsets[][3] = {
        {12.3468f, -0.1974f, 0.6000f},  /* e5bd18419eb35172, 4876ac39e67b8cc6 */
        {-13.5874f, 22.6965f, -2.0430f}, /* 47e0b9fc929636f3 */
        {-5.2244f, 25.1831f, -2.7020f},  /* 477e0a2edc7a01d8 */
        {-2.4188f, -0.0654f, 4.8920f},   /* 71f563b965aa8d13 */
        {1.5946f, 15.2250f, 0.4250f},    /* 468cab5ab6139321 */
        {19.9827f, 10.3729f, 0.2260f},   /* cb1e1e534c5604d5 */
        {8.9788f, 8.7103f, -3.4501f},    /* b581339527363faa */
    };
    const float loader[SEAF_MAT_FLOATS] = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 145, -200, 20, 1};
    float marker[SEAF_MAT_FLOATS] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
        marker[12] = loader[12] - offsets[i][1];
        marker[13] = loader[13] + offsets[i][0];
        marker[14] = loader[14] + offsets[i][2];
        check_orders(loader, marker);
    }

    /* Late-marker case from ac130358, with the recorded loading model and rounded pose. */
    const float live_loader[SEAF_MAT_FLOATS] = {
        0.178f, -0.984f, 0, 0, 0.984f, 0.178f, 0, 0, 0, 0, 1, 0, 143.481f, 62.710f, 16.679f, 1
    };
    marker[12] = 157.24f;
    marker[13] = 44.89f;
    marker[14] = 16.91f;
    check_orders(live_loader, marker);

    reset_fixture(LOADER_UNIT, false);
    dispatch_spawn(LOADER_ENTITY, LOADER, loader);
    dispatch_shells(loader);
    check_positions(loader, true);

    reset_fixture(UINT64_C(1), true);
    dispatch_spawn(MARKER_ENTITY, HF_ENTITY_SEAF_ARTILLERY, marker);
    dispatch_spawn(LOADER_ENTITY, LOADER, loader);
    check_positions(loader, false);

    reset_fixture(LOADER_UNIT, false);
    dispatch_shells(loader);
    dispatch_spawn(LOADER_ENTITY, LOADER, loader);
    check_positions(loader, false);

    float invalid_loader[SEAF_MAT_FLOATS];
    memcpy(invalid_loader, loader, sizeof invalid_loader);
    invalid_loader[SEAF_AXIS_X] = NAN;
    reset_fixture(LOADER_UNIT, true);
    dispatch_spawn(LOADER_ENTITY, LOADER, invalid_loader);
    check_positions(loader, false);

    puts("SEAF native spawn order and placement fallback checks passed");
    return 0;
}
