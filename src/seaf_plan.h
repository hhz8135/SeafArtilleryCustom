#ifndef SEAF_PLAN_H
#define SEAF_PLAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Four stored rows: world-space local X, Y, Z, then translation. */
enum {
    SEAF_MAT_FLOATS = 16, SEAF_AXIS_X = 0, SEAF_AXIS_Y = 4, SEAF_AXIS_Z = 8,
    SEAF_POSITION = 12, SEAF_GATHER_SLOTS = 7, SEAF_MAX_SHELLS = 28, SEAF_INI_LIMIT = 4096
};
#define SEAF_MAX_HEIGHT_DELTA 15.0f

typedef enum {
    SEAF_MINI_NUKE, SEAF_HY_EXP, SEAF_EXP, SEAF_NAPALM, SEAF_EMP, SEAF_SMOKE,
    SEAF_TYPE_COUNT
} SeafType;

typedef struct {
    const char *key;
    uint64_t resource;
    uint32_t kind;
    uint32_t projectile;
} SeafShell;

extern const SeafShell seaf_shells[SEAF_TYPE_COUNT];

typedef struct {
    bool always_spawn;
    bool custom;
    bool gather;
    SeafType all_type;
    unsigned counts[SEAF_TYPE_COUNT];
    float height;
} SeafConfig;

SeafConfig seaf_defaults(void);
/* Returns false for an unreadable input or an invalid recognized setting. Other valid keys still apply. */
bool seaf_parse_ini(SeafConfig *config, const char *text, size_t len);
SeafType seaf_type_for_resource(uint64_t resource);
SeafType seaf_type_for_slot(const SeafConfig *config, unsigned slot, SeafType original);
bool seaf_valid_pose(const float pose[SEAF_MAT_FLOATS]);
/* Recognizes authored pillbox layouts from the loader-to-generator transform. */
bool seaf_has_loading_floor(const float loader[SEAF_MAT_FLOATS], const float objective[3]);
/* Leaves out untouched on failure. Coordinates are in metres, with world Z up. */
bool seaf_gather_position(const SeafConfig *config, const float loader[SEAF_MAT_FLOATS],
                          const float original[SEAF_MAT_FLOATS], unsigned slot, float out[3]);

#endif
