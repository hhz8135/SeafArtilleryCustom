#include "seaf_plan.h"

/* Zig's optimized Windows target may define NDEBUG. Keep test assertions active. */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const float pose[SEAF_MAT_FLOATS] = {
    1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 12, -5, 4, 1
};

static void verify_ini(const char *path)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    char text[SEAF_INI_LIMIT + 1];
    const size_t len = fread(text, 1, sizeof text, file);
    assert(!ferror(file) && feof(file));
    assert(fclose(file) == 0);
    SeafConfig config = seaf_defaults();
    assert(seaf_parse_ini(&config, text, len));
    assert(config.always_spawn && !config.custom && config.gather && config.all_type == SEAF_MINI_NUKE);
    assert(config.height == 0.30f);
    for (unsigned i = 0; i < SEAF_TYPE_COUNT; ++i) assert(config.counts[i] == 0);
}

static void verify_plan(void)
{
    SeafConfig config = seaf_defaults();
    assert(seaf_type_for_slot(&config, 6, SEAF_SMOKE) == SEAF_MINI_NUKE);
    const char all[] = "mode=all\nall_type = EMP\n";
    assert(seaf_parse_ini(&config, all, sizeof all - 1));
    assert(seaf_type_for_slot(&config, 12, SEAF_EXP) == SEAF_EMP);
    const char custom[] = "\xEF\xBB\xBF[ignored]\nexp=999\n[SEAFArtilleryCustom]\r\n"
        "always_spawn_artillery = 0\r\nmode = CUSTOM ; first seven\r\nmini_nuke=2\r\nhy_exp=1\r\nexp=1\r\n"
        "napalm=1\r\nemp=1\r\nsmoke=1\r\ngather_near_loader = FALSE\r\n"
        "gather_side = front\r\ngather_radius=4.25\r\ngather_forward_offset=0.5\r\ngather_height_offset=0.5\r\nunknown_key=42\n";
    assert(seaf_parse_ini(&config, custom, sizeof custom - 1));
    assert(!config.always_spawn && config.custom && !config.gather && config.height == 0.5f);
    const SeafType expected[] = {SEAF_MINI_NUKE, SEAF_MINI_NUKE, SEAF_HY_EXP, SEAF_EXP,
                                 SEAF_NAPALM, SEAF_EMP, SEAF_SMOKE, SEAF_EXP};
    for (unsigned slot = 0; slot < sizeof expected / sizeof *expected; ++slot)
        assert(seaf_type_for_slot(&config, slot, SEAF_EXP) == expected[slot]);
    assert(seaf_type_for_slot(&config, (unsigned)-1, SEAF_SMOKE) == SEAF_SMOKE);

    const char invalid[] = "mode=other\nall_type=powder\ngather_near_loader=none\n"
        "gather_height_offset=inf\nmini_nuke=-1\nhy_exp=29\n"
        "exp=999999999999999999999999999999\nemp=2oops\nnapalm=0\n";
    assert(!seaf_parse_ini(&config, invalid, sizeof invalid - 1));
    assert(config.custom && config.all_type == SEAF_EMP && !config.gather);
    assert(config.height == 0.5f);
    const char unsafe_height[] = "gather_height_offset=0.05\ngather_height_offset=1.0\n";
    assert(!seaf_parse_ini(&config, unsafe_height, sizeof unsafe_height - 1) && config.height == 0.5f);
    assert(config.counts[SEAF_MINI_NUKE] == 2 && config.counts[SEAF_HY_EXP] == 1 &&
           config.counts[SEAF_EXP] == 1 && config.counts[SEAF_EMP] == 1 && config.counts[SEAF_NAPALM] == 0);
    assert(!seaf_parse_ini(&config, "mode=\0all", 9));
    assert(!seaf_parse_ini(&config, "", SEAF_INI_LIMIT + 1));
    config = seaf_defaults();
    config.custom = true;
    assert(seaf_type_for_slot(&config, 0, SEAF_NAPALM) == SEAF_NAPALM);

    const char *keys[] = {"mini_nuke", "hy_exp", "exp", "napalm", "emp", "smoke"};
    const uint64_t resources[] = {0xE09FCB5A280ACB1Dull, 0x6B7EE87FB2EC6455ull, 0xDC19126D15692D04ull,
                                  0xE4BE3FDF0C857B7Full, 0xC02C2623B6359BB3ull, 0xF598598C47617605ull};
    const uint32_t kinds[] = {0xAE9510CEu, 0x1A374880u, 0x03553D03u, 0x01CA4D59u, 0x9C3C52D2u, 0x6131FAFBu};
    const uint32_t projectiles[] = {99, 339, 71, 145, 92, 10};
    for (SeafType type = 0; type < SEAF_TYPE_COUNT; ++type) {
        assert(seaf_type_for_resource(resources[type]) == type);
        assert(strcmp(seaf_shells[type].key, keys[type]) == 0);
        assert(seaf_shells[type].projectile == projectiles[type] && seaf_shells[type].kind == kinds[type]);
    }
    assert(seaf_type_for_resource(0xA3D5F183F8A2B768ull) == SEAF_TYPE_COUNT);
}

static void verify_gather(void)
{
    SeafConfig config = seaf_defaults();
    assert(seaf_valid_pose(pose));
    const float center[3] = {16.0f, -1.0f, 4.30f};
    float points[SEAF_GATHER_SLOTS][3];
    for (unsigned slot = 0; slot < SEAF_GATHER_SLOTS; ++slot) {
        assert(seaf_gather_position(&config, pose, pose, slot, points[slot]));
        const float dx = points[slot][0] - pose[12], dy = points[slot][1] - pose[13];
        assert(dx >= 2.59f && dx <= 5.31f && dy >= 2.14f && dy <= 6.11f);
        assert(hypotf(dx, dy) > 4.60f && fabsf(points[slot][2] - center[2]) < 0.001f);
        for (unsigned previous = 0; previous < slot; ++previous)
            assert(hypotf(points[slot][0] - points[previous][0], points[slot][1] - points[previous][1]) > 1.43f);
    }
    assert(fabsf(points[0][0] - center[0]) < 0.001f && fabsf(points[0][1] - center[1]) < 0.001f);

    float out[3];
    float turned[SEAF_MAT_FLOATS];
    memcpy(turned, pose, sizeof turned);
    turned[0] = 0;
    turned[1] = 1;
    turned[4] = -1;
    turned[5] = 0;
    assert(seaf_gather_position(&config, turned, pose, 1, out));
    assert(fabsf(out[0] - 7.40f) < 0.001f && fabsf(out[1] - 0.30f) < 0.001f);

    /* A mild tilt moves the deck as well as the axes. */
    float tilted[SEAF_MAT_FLOATS];
    memcpy(tilted, pose, sizeof tilted);
    tilted[5] = tilted[10] = 0.998749218f;
    tilted[6] = 0.05f;
    tilted[9] = -0.05f;
    assert(seaf_gather_position(&config, tilted, pose, 0, out));
    assert(fabsf(out[1] + 1.020003f) < 0.001f && fabsf(out[2] - 4.499625f) < 0.001f);

    const float untouched[] = {1, 2, 3};
    memcpy(out, untouched, sizeof untouched);
    assert(!seaf_gather_position(&config, NULL, pose, 0, out));
    assert(!seaf_gather_position(&config, pose, pose, SEAF_GATHER_SLOTS, out));
    turned[14] = pose[14] + 15.0f;
    assert(!seaf_gather_position(&config, turned, pose, 0, out));
    turned[14] = pose[14];
    turned[0] = NAN;
    assert(!seaf_gather_position(&config, turned, pose, 0, out));
    memcpy(turned, pose, sizeof turned);
    turned[15] = 0.0f;
    assert(!seaf_gather_position(&config, pose, turned, 0, out));
    memcpy(turned, pose, sizeof turned);
    turned[SEAF_AXIS_X] = -1.0f;
    assert(!seaf_gather_position(&config, turned, pose, 0, out));
    config.gather = false;
    assert(!seaf_gather_position(&config, pose, pose, 0, out));
    assert(memcmp(out, untouched, sizeof untouched) == 0);
}

static void verify_loading_floors(void)
{
    const float marker[3] = {24.3468f, -5.1974f, 4.6f};
    const float terminal[3] = {23.8804f, -7.1607f, 4.5876f};
    const float gun[3] = {12.0f, -5.0f, 6.2097f};
    assert(seaf_has_loading_floor(pose, marker));
    assert(!seaf_has_loading_floor(pose, terminal));
    assert(!seaf_has_loading_floor(pose, gun));
    assert(!seaf_has_loading_floor(pose, NULL));

    /* SpawnInfo log pairs from cf001b, 91edb5 and ed8e3b.
     * Rebuild their unit horizontal bases from the rounded logged Y vectors. */
    const float cases[][8] = {
        {-72.65f, -308.54f, 7.56f, 0.45f, 0.89f, -61.70f, -314.24f, 8.16f},
        {221.29f, -84.57f, 14.74f, -0.93f, 0.36f, 195.24f, -89.17f, 12.69f},
        {127.81f, 58.46f, 9.85f, -0.73f, -0.68f, 120.42f, 33.06f, 7.80f},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const float *sample = cases[i];
        const float len = hypotf(sample[3], sample[4]);
        const float yx = sample[3] / len, yy = sample[4] / len;
        const float loader[] = {yy, -yx, 0, 0, yx, yy, 0, 0, 0, 0, 1, 0,
                                sample[0], sample[1], sample[2], 1};
        assert(seaf_has_loading_floor(loader, sample + 5));
    }
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    verify_ini(argv[1]);
    verify_plan();
    verify_gather();
    verify_loading_floors();
    puts("SEAF INI, slot plan and placement checks passed");
    return 0;
}
