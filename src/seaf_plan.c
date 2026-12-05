#include "seaf_plan.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SEAF_MIN_DROP_HEIGHT 0.20f
#define SEAF_MAX_DROP_HEIGHT 0.50f

const SeafShell seaf_shells[SEAF_TYPE_COUNT] = {
    [SEAF_MINI_NUKE] = {"mini_nuke", UINT64_C(0xE09FCB5A280ACB1D), 0xAE9510CEu, 99},
    [SEAF_HY_EXP] = {"hy_exp", UINT64_C(0x6B7EE87FB2EC6455), 0x1A374880u, 339},
    [SEAF_EXP] = {"exp", UINT64_C(0xDC19126D15692D04), 0x03553D03u, 71},
    [SEAF_NAPALM] = {"napalm", UINT64_C(0xE4BE3FDF0C857B7F), 0x01CA4D59u, 145},
    [SEAF_EMP] = {"emp", UINT64_C(0xC02C2623B6359BB3), 0x9C3C52D2u, 92},
    [SEAF_SMOKE] = {"smoke", UINT64_C(0xF598598C47617605), 0x6131FAFBu, 10},
};

SeafConfig seaf_defaults(void)
{
    return (SeafConfig){
        .always_spawn = true,
        .gather = true,
        .all_type = SEAF_MINI_NUKE,
        .height = 0.30f
    };
}

static bool whitespace(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r';
}

static char *trim(char *value)
{
    while (whitespace(*value)) ++value;
    char *end = value + strlen(value);
    while (end > value && whitespace(end[-1])) *--end = '\0';
    return value;
}

static void lowercase(char *value)
{
    for (; *value; ++value)
        if (*value >= 'A' && *value <= 'Z') *value += 'a' - 'A';
}

static SeafType type_for_key(const char *key)
{
    for (SeafType type = 0; type < SEAF_TYPE_COUNT; ++type)
        if (strcmp(key, seaf_shells[type].key) == 0) return type;
    return SEAF_TYPE_COUNT;
}

static bool set_number(float *out, const char *value, float min, float max)
{
    char *end;
    const float number = strtof(value, &end);
    if (end == value || *end || !isfinite(number) || number < min || number > max) return false;
    *out = number;
    return true;
}

static bool set_value(SeafConfig *config, const char *key, const char *value)
{
    if (strcmp(key, "mode") == 0) {
        if (strcmp(value, "custom") == 0) config->custom = true;
        else if (strcmp(value, "all") == 0) config->custom = false;
        else return false;
    } else if (strcmp(key, "all_type") == 0) {
        const SeafType type = type_for_key(value);
        if (type == SEAF_TYPE_COUNT) return false;
        config->all_type = type;
    } else if (strcmp(key, "always_spawn_artillery") == 0) {
        if (strcmp(value, "1") == 0 || strcmp(value, "true") == 0) config->always_spawn = true;
        else if (strcmp(value, "0") == 0 || strcmp(value, "false") == 0) config->always_spawn = false;
        else return false;
    } else if (strcmp(key, "gather_near_loader") == 0) {
        if (strcmp(value, "1") == 0 || strcmp(value, "true") == 0) config->gather = true;
        else if (strcmp(value, "0") == 0 || strcmp(value, "false") == 0) config->gather = false;
        else return false;
    } else if (strcmp(key, "gather_height_offset") == 0) {
        return set_number(&config->height, value, SEAF_MIN_DROP_HEIGHT, SEAF_MAX_DROP_HEIGHT);
    } else {
        const SeafType type = type_for_key(key);
        if (type < SEAF_TYPE_COUNT) {
            char *end;
            const unsigned long count = strtoul(value, &end, 10);
            if (*value < '0' || *value > '9' || *end || count > SEAF_MAX_SHELLS) return false;
            config->counts[type] = (unsigned)count;
        }
    }
    return true;
}

bool seaf_parse_ini(SeafConfig *config, const char *text, size_t len)
{
    if (!config || !text || len > SEAF_INI_LIMIT || memchr(text, '\0', len)) return false;
    char buffer[SEAF_INI_LIMIT + 1];
    memcpy(buffer, text, len);
    buffer[len] = '\0';
    char *line = buffer;
    if (len >= 3 && memcmp(line, "\xEF\xBB\xBF", 3) == 0) line += 3;
    bool relevant = true, valid = true;
    while (line) {
        char *next = strchr(line, '\n');
        if (next) *next++ = '\0';
        char *comment = strpbrk(line, ";#");
        if (comment) *comment = '\0';
        char *key = trim(line);
        lowercase(key);
        if (*key == '[') {
            relevant = strcmp(key, "[seafartillerycustom]") == 0;
        } else if (relevant && *key) {
            char *value = strchr(key, '=');
            if (value) {
                *value++ = '\0';
                if (!set_value(config, trim(key), trim(value))) valid = false;
            } else {
                valid = false;
            }
        }
        line = next;
    }
    return valid;
}

SeafType seaf_type_for_resource(uint64_t resource)
{
    for (SeafType type = 0; type < SEAF_TYPE_COUNT; ++type)
        if (seaf_shells[type].resource == resource) return type;
    return SEAF_TYPE_COUNT;
}

SeafType seaf_type_for_slot(const SeafConfig *config, unsigned slot, SeafType original)
{
    if (!config->custom) return config->all_type;
    for (SeafType type = 0; type < SEAF_TYPE_COUNT; ++type) {
        if (slot < config->counts[type]) return type;
        slot -= config->counts[type];
    }
    return original;
}

bool seaf_valid_pose(const float pose[SEAF_MAT_FLOATS])
{
    if (!pose) return false;
    for (unsigned i = 0; i < SEAF_MAT_FLOATS; ++i)
        if (!isfinite(pose[i]) || fabsf(pose[i]) > 100000.0f) return false;
    float length_sq[3];
    for (unsigned i = 0; i < 3; ++i) {
        const float *axis = pose + i * 4;
        length_sq[i] = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
        if (length_sq[i] < 0.04f || length_sq[i] > 25.0f || fabsf(axis[3]) > 0.01f) return false;
        for (unsigned j = 0; j < i; ++j) {
            const float *other = pose + j * 4;
            const float dot = axis[0] * other[0] + axis[1] * other[1] + axis[2] * other[2];
            if (dot * dot > 0.01f * length_sq[i] * length_sq[j]) return false;
        }
    }
    return fabsf(pose[15] - 1.0f) <= 0.01f;
}

static float dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static bool valid_floor_pose(const float pose[SEAF_MAT_FLOATS])
{
    if (!seaf_valid_pose(pose) || pose[SEAF_AXIS_Z + 2] < 0.98f) return false;
    const float *x = pose + SEAF_AXIS_X, *y = pose + SEAF_AXIS_Y, *z = pose + SEAF_AXIS_Z;
    const float up[3] = {x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    return fabsf(dot3(x, x) - 1.0f) <= 0.02f && fabsf(dot3(y, y) - 1.0f) <= 0.02f &&
           fabsf(dot3(z, z) - 1.0f) <= 0.02f && fabsf(dot3(x, y)) <= 0.02f &&
           fabsf(dot3(x, z)) <= 0.02f && fabsf(dot3(y, z)) <= 0.02f && dot3(up, z) >= 0.98f;
}

bool seaf_has_loading_floor(const float loader[SEAF_MAT_FLOATS], const float objective[3])
{
    /* Loader-local positions of the generator marker in the eight pillbox levels.
     * e5bd18419eb35172 and 4876ac39e67b8cc6 share the same signature. */
    static const float marker_offsets[][3] = {
        { 12.3468f, -0.1974f,  0.6000f}, /* e5bd18419eb35172, 4876ac39e67b8cc6 */
        {-13.5874f, 22.6965f, -2.0430f}, /* 47e0b9fc929636f3 */
        { -5.2244f, 25.1831f, -2.7020f}, /* 477e0a2edc7a01d8 */
        { -2.4188f, -0.0654f,  4.8920f}, /* 71f563b965aa8d13 */
        {  1.5946f, 15.2250f,  0.4250f}, /* 468cab5ab6139321 */
        { 19.9827f, 10.3729f,  0.2260f}, /* cb1e1e534c5604d5 */
        {  8.9788f,  8.7103f, -3.4501f}, /* b581339527363faa */
    };
    if (!objective || !valid_floor_pose(loader)) return false;
    const float delta[3] = {objective[0] - loader[SEAF_POSITION],
                            objective[1] - loader[SEAF_POSITION + 1],
                            objective[2] - loader[SEAF_POSITION + 2]};
    const float local[3] = {dot3(delta, loader + SEAF_AXIS_X), dot3(delta, loader + SEAF_AXIS_Y),
                            dot3(delta, loader + SEAF_AXIS_Z)};
    for (unsigned i = 0; i < sizeof marker_offsets / sizeof *marker_offsets; ++i) {
        const float *marker = marker_offsets[i];
        const float dx = local[0] - marker[0], dy = local[1] - marker[1], dz = local[2] - marker[2];
        if (dx * dx + dy * dy + dz * dz <= 0.60f * 0.60f) return true;
    }
    return false;
}

bool seaf_gather_position(const SeafConfig *config, const float loader[SEAF_MAT_FLOATS],
                          const float original[SEAF_MAT_FLOATS], unsigned slot, float out[3])
{
    /* The five attach_ammo nodes average (2.2231, 2.1238, 1.2487).
     * The pillbox floor outside the rack supports this seven-point layout at local Z ~= 0.
     * Keep at least 1.43 m between centers for the shells' original headings. */
    static const float floor_points[SEAF_GATHER_SLOTS][2] = {
        {4.0f, 4.0f}, {5.3f, 4.6f}, {4.1f, 5.5f}, {2.6f, 6.1f},
        {2.7f, 4.65f}, {4.1f, 2.15f}, {5.2f, 3.1f},
    };
    if (!config->gather || !out || slot >= SEAF_GATHER_SLOTS ||
        !valid_floor_pose(loader) || !seaf_valid_pose(original) ||
        !isfinite(config->height) || config->height < SEAF_MIN_DROP_HEIGHT ||
        config->height > SEAF_MAX_DROP_HEIGHT)
        return false;

    const float *center = loader + SEAF_POSITION;
    const float *source = original + SEAF_POSITION;
    const float *local = floor_points[slot];
    float point[3];
    for (unsigned i = 0; i < 3; ++i) {
        point[i] = center[i] + local[0] * loader[SEAF_AXIS_X + i] +
                   local[1] * loader[SEAF_AXIS_Y + i] + config->height * loader[SEAF_AXIS_Z + i];
        if (!isfinite(point[i]) || fabsf(point[i]) > 100000.0f) return false;
    }
    if (fabsf(point[2] - source[2]) > SEAF_MAX_HEIGHT_DELTA) return false;
    memcpy(out, point, sizeof point);
    return true;
}
