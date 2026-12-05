#ifndef ALWAYS_ARTILLERY_H
#define ALWAYS_ARTILLERY_H

#include "hellforge_mod.h"

#include <stdbool.h>

int always_artillery_init(const HfApi *api, HfMod *mod, bool default_enabled);
int always_artillery_unload(const HfApi *api, HfMod *mod);

#endif
