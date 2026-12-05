#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "always_artillery.h"

#include <stdbool.h>
#include <string.h>

#if HF_MOD_SDK_VERSION != 20
#error AlwaysSeafArtillery requires HellForge SDK 20
#endif

/* Layout, PE fingerprint, and RadarInstall entry format from difficulty_missions.c and war_operation_audit.c. */
enum {
    mission_rva = 0x3773420,
    mission_rows = 162,
    row_size = 0x380,
    row_enabled_offset = 0x04,
    row_kind_offset = 0x34,
    row_delta_offset = 0x360,
    entries_offset = 0x40,
    entry_count = 32,
    entry_size = 0x18,
    weight_offset = 4,
    class_offset = 0x0c,
    max_offset = 0x14,
    optional_class = 3,
    standard_kind = 1,
    game_image_size = 0x4744000,
    game_timestamp = 0x6ab3b43f,
    max_attempts = 6,
    enabled_key = 1
};

enum {
    BACKUP_NONE = 0,
    BACKUP_WEIGHT = 1,
    BACKUP_INSERTED = 2
};

#define ARTILLERY_ID UINT32_C(0x86cfeedb)
#define LOG_PREFIX "ALWAYS_SEAF_ARTILLERY "

_Static_assert(entries_offset + entry_count * entry_size <= row_size, "MissionDef entries exceed the row");
_Static_assert(mission_rva + mission_rows * row_size <= game_image_size, "MissionDef exceeds game.dll");
_Static_assert(row_delta_offset + 8 <= row_size, "MissionDef delta exceeds the row");

typedef struct {
    uint8_t kind;
    uint32_t row_id;
    uint32_t weight;
} Backup;

typedef struct {
    const HfApi *api;
    uintptr_t patched_table;
    wchar_t config[MAX_PATH];
    uint8_t snapshot[mission_rows][row_size];
    Backup originals[mission_rows][entry_count];
    unsigned pending;
    float poll_in;
    unsigned attempts;
    bool local_enabled;
    bool enabled;
    bool have_setting;
    bool unloading;
} AlwaysState;

static AlwaysState state;
static SRWLOCK state_lock = SRWLOCK_INIT;

static uint32_t u32(const uint8_t *at)
{
    uint32_t value;
    memcpy(&value, at, sizeof value);
    return value;
}

static uint64_t u64(const uint8_t *at)
{
    uint64_t value;
    memcpy(&value, at, sizeof value);
    return value;
}

static uint32_t boost_weight_bits(void)
{
    const float forced = 1e30f;
    uint32_t bits;
    memcpy(&bits, &forced, sizeof bits);
    return bits;
}

static bool finite_non_negative(uint32_t bits)
{
    return (bits & UINT32_C(0x80000000)) == 0 && bits < UINT32_C(0x7f800000);
}

static bool positive_weight(uint32_t bits)
{
    return bits > 0 && bits < UINT32_C(0x7f800000);
}

static bool is_artillery(const uint8_t *entry)
{
    return u32(entry) == ARTILLERY_ID && u32(entry + class_offset) == optional_class;
}

static bool is_all_zero(const uint8_t *entry)
{
    static const uint8_t zero[entry_size];
    return memcmp(entry, zero, sizeof zero) == 0;
}

static size_t slot_offset(unsigned slot)
{
    return entries_offset + slot * entry_size;
}

static uintptr_t mission_table(const HfApi *api)
{
    size_t size = 0;
    const uintptr_t base = api->module_base("game.dll", &size);
    uint8_t dos[64], pe[12];
    if (!base || size != game_image_size || size > UINTPTR_MAX - base ||
        api->read(base, dos, sizeof dos) || dos[0] != 'M' || dos[1] != 'Z')
        return 0;
    const uint32_t offset = u32(dos + 0x3c);
    if (offset < sizeof dos || offset > size - sizeof pe || api->read(base + offset, pe, sizeof pe) ||
        u32(pe) != 0x00004550 || u32(pe + 8) != game_timestamp)
        return 0;
    return base + mission_rva;
}

static bool valid_table(void)
{
    /* These stock IDs stay in place when HellForge repurposes the three city ICBM rows. */
    if (u32(state.snapshot[50]) != 0x88a2290b || u32(state.snapshot[61]) != 0xf485f086 ||
        u32(state.snapshot[133]) != 0xcb1a023f)
        return false;
    for (unsigned row = 0; row < mission_rows; ++row) {
        const uint8_t *data = state.snapshot[row];
        const uint32_t low = u32(data + 0x0c);
        if (data[row_enabled_offset] != 0 && (low < 1 || low > u32(data + 0x10)))
            return false;
        for (unsigned slot = 0; slot < entry_count; ++slot) {
            const uint8_t *entry = data + slot_offset(slot);
            const uint32_t magnitude = u32(entry + weight_offset) & UINT32_C(0x7fffffff);
            if (u32(entry) != 0 && u32(entry + class_offset) == optional_class && magnitude >= UINT32_C(0x7f800000))
                return false;
        }
    }
    return true;
}

static bool weight_is(uintptr_t at, uint32_t expected)
{
    uint8_t entry[entry_size];
    return !state.api->read(at, entry, sizeof entry) && is_artillery(entry) &&
        u32(entry + weight_offset) == expected;
}

static bool inserted_entry_matches(const uint8_t *entry, uint32_t boost)
{
    return u32(entry) == ARTILLERY_ID && u32(entry + weight_offset) == boost &&
        u32(entry + 8) == 0 && u32(entry + class_offset) == optional_class &&
        u32(entry + 0x10) == 0 && u32(entry + max_offset) == UINT32_MAX;
}

static bool write_inserted_entry(HfMod *mod, uintptr_t at, uint32_t boost)
{
    const struct { size_t off; uint32_t val; } fields[4] = {
        {0, ARTILLERY_ID},
        {weight_offset, boost},
        {class_offset, optional_class},
        {max_offset, UINT32_MAX}
    };
    unsigned written = 0;
    for (; written < 4; ++written) {
        if (state.api->write_u32_if(mod, at + fields[written].off, 0, fields[written].val))
            break;
    }
    if (written == 4) {
        uint8_t check[entry_size];
        if (!state.api->read(at, check, sizeof check) && inserted_entry_matches(check, boost))
            return true;
    }
    while (written-- > 0)
        (void)state.api->write_u32_if(mod, at + fields[written].off, fields[written].val, 0);
    return false;
}

static bool clear_inserted_entry(HfMod *mod, uintptr_t at, uint32_t boost)
{
    const struct { size_t off; uint32_t val; } fields[4] = {
        {0, ARTILLERY_ID},
        {weight_offset, boost},
        {class_offset, optional_class},
        {max_offset, UINT32_MAX}
    };
    for (unsigned i = 0; i < 4; ++i) {
        if (state.api->write_u32_if(mod, at + fields[i].off, fields[i].val, 0))
            return false;
    }
    uint8_t check[entry_size];
    return !state.api->read(at, check, sizeof check) && is_all_zero(check);
}

static const char *apply(HfMod *mod)
{
    const HfApi *api = state.api;
    const uintptr_t table = mission_table(api);
    if (!table || (state.pending && state.patched_table != table))
        return "game_module_unavailable_or_unrecognized";
    if (api->read(table, state.snapshot, sizeof state.snapshot))
        return "mission_table_unreadable";
    if (!valid_table())
        return "mission_table_signature_mismatch";

    const uint32_t boost = boost_weight_bits();
    unsigned boosted = 0, inserted = 0, skipped = 0, failed = 0;
    for (unsigned row = 0; row < mission_rows; ++row) {
        const uint8_t *data = state.snapshot[row];
        bool has_any_artillery = false;
        bool has_optional_artillery = false;
        bool has_drawn_optional = false;
        int free_slot = -1;
        for (unsigned slot = 0; slot < entry_count; ++slot) {
            const uint8_t *entry = data + slot_offset(slot);
            const uint32_t id = u32(entry);
            if (id == ARTILLERY_ID) {
                has_any_artillery = true;
                if (u32(entry + class_offset) == optional_class)
                    has_optional_artillery = true;
            }
            if (id != 0 && u32(entry + class_offset) == optional_class && positive_weight(u32(entry + weight_offset)))
                has_drawn_optional = true;
            if (free_slot < 0 && is_all_zero(entry))
                free_slot = (int)slot;
        }

        const uintptr_t row_at = table + row * row_size;
        if (has_optional_artillery) {
            uint8_t fresh[row_size];
            if (api->read(row_at, fresh, sizeof fresh) || u32(fresh) != u32(data) ||
                memcmp(fresh + entries_offset, data + entries_offset, entry_count * entry_size) != 0) {
                ++failed;
                continue;
            }
            for (unsigned slot = 0; slot < entry_count; ++slot) {
                const uint8_t *entry = data + slot_offset(slot);
                const uint32_t original = u32(entry + weight_offset);
                Backup *backup = &state.originals[row][slot];
                if (!is_artillery(entry) || !finite_non_negative(original) || original == boost || backup->kind != BACKUP_NONE)
                    continue;
                const uintptr_t at = row_at + slot_offset(slot);
                if (!weight_is(at, original)) {
                    ++failed;
                    continue;
                }
                *backup = (Backup){.kind = BACKUP_WEIGHT, .row_id = u32(data), .weight = original};
                if (api->write_u32_if(mod, at + weight_offset, original, boost)) {
                    backup->kind = BACKUP_NONE;
                    ++failed;
                    continue;
                }
                state.patched_table = table;
                ++state.pending;
                if (weight_is(at, boost))
                    ++boosted;
                else
                    ++failed;
            }
            continue;
        }

        const bool standard_with_optionals = data[row_enabled_offset] != 0 &&
            data[row_kind_offset] == standard_kind && u64(data + row_delta_offset) == 0 && has_drawn_optional;
        if (has_any_artillery || !standard_with_optionals)
            continue;
        if (free_slot < 0) {
            ++skipped;
            api->log(mod, LOG_PREFIX "stage=apply row=%u skipped=1 reason=no_free_entry_slot", row);
            continue;
        }

        Backup *backup = &state.originals[row][free_slot];
        if (backup->kind != BACKUP_NONE)
            continue;
        const uintptr_t at = row_at + slot_offset((unsigned)free_slot);
        uint8_t current[entry_size];
        if (api->read(at, current, sizeof current) || !is_all_zero(current)) {
            ++failed;
            continue;
        }
        if (!write_inserted_entry(mod, at, boost)) {
            ++failed;
            continue;
        }
        *backup = (Backup){.kind = BACKUP_INSERTED, .row_id = u32(data), .weight = 0};
        state.patched_table = table;
        ++state.pending;
        ++inserted;
    }
    api->log(mod, LOG_PREFIX "stage=apply boosted=%u inserted=%u skipped=%u failed=%u", boosted, inserted, skipped, failed);
    return NULL;
}

static void restore(HfMod *mod)
{
    const HfApi *api = state.api;
    const uint32_t boost = boost_weight_bits();
    unsigned restored = 0, removed = 0, conflicts = 0;
    const uintptr_t table = state.pending ? mission_table(api) : 0;
    if (table && table == state.patched_table) {
        for (unsigned row = 0; row < mission_rows; ++row) {
            for (unsigned slot = 0; slot < entry_count; ++slot) {
                Backup *backup = &state.originals[row][slot];
                if (backup->kind == BACKUP_NONE)
                    continue;
                const uintptr_t row_at = table + row * row_size;
                const uintptr_t at = row_at + slot_offset(slot);
                uint8_t id[4], entry[entry_size];
                if (api->read(row_at, id, sizeof id) || api->read(at, entry, sizeof entry))
                    continue;
                if (u32(id) != backup->row_id) {
                    ++conflicts;
                } else if (backup->kind == BACKUP_WEIGHT) {
                    const uint32_t current = u32(entry + weight_offset);
                    if (!is_artillery(entry) || (current != boost && current != backup->weight)) {
                        ++conflicts;
                    } else if (current == boost) {
                        if (api->write_u32_if(mod, at + weight_offset, boost, backup->weight) || !weight_is(at, backup->weight))
                            continue;
                        ++restored;
                    }
                } else if (backup->kind == BACKUP_INSERTED) {
                    if (inserted_entry_matches(entry, boost)) {
                        if (!clear_inserted_entry(mod, at, boost))
                            continue;
                        ++removed;
                    } else if (!is_all_zero(entry)) {
                        ++conflicts;
                    }
                }
                backup->kind = BACKUP_NONE;
                --state.pending;
            }
        }
    }
    api->log(mod, LOG_PREFIX "stage=restore restored=%u removed=%u conflicts=%u pending=%u", restored, removed, conflicts, state.pending);
}

static bool requested_enabled(HfMod *mod)
{
    const HfApi *api = state.api;
    HfSession session = {0};
    uint8_t shared = 0;
    api->session(mod, &session);
    if (session.role == HF_SESSION_JOINER)
        return api->share_get(mod, enabled_key, &shared, sizeof shared) == sizeof shared && shared == 1;

    if (state.config[0]) {
        wchar_t value[8] = {0};
        GetPrivateProfileStringW(L"SeafArtilleryCustom", L"always_spawn_artillery", L"",
                                 value, ARRAYSIZE(value), state.config);
        if ((value[0] == L'0' || value[0] == L'1') && !value[1])
            state.local_enabled = value[0] == L'1';
    }
    if (session.role == HF_SESSION_HOST &&
        (api->share_get(mod, enabled_key, &shared, sizeof shared) != sizeof shared || shared != state.local_enabled)) {
        const uint8_t value = state.local_enabled;
        api->share_set(mod, enabled_key, &value, sizeof value);
    }
    return state.local_enabled;
}

static void tick(HfMod *mod, float dt, void *user)
{
    (void)user;
    AcquireSRWLockExclusive(&state_lock);
    if (state.poll_in > 0.0f && dt > 0.0f)
        state.poll_in -= dt;
    if (state.poll_in <= 0.0f && state.api->game_state(mod) >= HF_STATE_TITLE) {
        state.poll_in = 1.0f;
        const bool enabled = !state.unloading && requested_enabled(mod);
        const bool changed = !state.have_setting || state.enabled != enabled;
        if (changed) {
            state.enabled = enabled;
            state.have_setting = true;
            state.attempts = 0;
        }
        if (state.attempts < max_attempts) {
            if (enabled) {
                const char *reason = apply(mod);
                if (!reason) {
                    state.attempts = max_attempts;
                } else if (++state.attempts == 1 || state.attempts == max_attempts) {
                    state.api->log(mod, LOG_PREFIX "stage=validate action=no_op reason=%s attempt=%u", reason, state.attempts);
                }
            } else if (changed || state.pending) {
                restore(mod);
                ++state.attempts;
            }
        }
    }
    ReleaseSRWLockExclusive(&state_lock);
}

int always_artillery_init(const HfApi *api, HfMod *mod, bool default_enabled)
{
    if (!api || api->version != HF_MOD_SDK_VERSION || api->size < offsetof(HfApi, share_get) + sizeof api->share_get ||
        !api->log || !api->build_id || !api->module_base || !api->read || !api->write_u32_if ||
        !api->on_game_thread || !api->game_state || !api->session || !api->share_get || !api->share_set)
        return 1;
    AcquireSRWLockExclusive(&state_lock);
    if (state.pending) {
        ReleaseSRWLockExclusive(&state_lock);
        return 1;
    }
    memset(&state, 0, sizeof state);
    state.api = api;
    state.local_enabled = default_enabled;
    static const wchar_t suffix[] = L"\\CowboyBingus\\Helldivers2\\SeafArtilleryCustom.ini";
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", state.config, ARRAYSIZE(state.config));
    if (length && length <= ARRAYSIZE(state.config) - ARRAYSIZE(suffix)) {
        memcpy(state.config + length, suffix, sizeof suffix);
    } else {
        state.config[0] = L'\0';
    }
    ReleaseSRWLockExclusive(&state_lock);
    if (!api->on_game_thread(mod, tick, NULL)) {
        api->log(mod, LOG_PREFIX "stage=init action=no_op reason=game_thread_callback_unavailable");
        return 1;
    }
    return 0;
}

int always_artillery_unload(const HfApi *api, HfMod *mod)
{
    AcquireSRWLockExclusive(&state_lock);
    int incomplete = 0;
    if (api && state.api == api) {
        state.unloading = true;
        state.attempts = 0;
        restore(mod);
        incomplete = state.pending != 0;
    }
    ReleaseSRWLockExclusive(&state_lock);
    return incomplete;
}
