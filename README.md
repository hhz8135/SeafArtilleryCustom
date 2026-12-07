# SEAF Artillery Custom

A native C11 **HellForge** mod for *Helldivers 2* that guarantees SEAF Artillery in standard missions, lets you customize shell types & mixes (defaults to all **Mini-Nukes**), and spawns all 7 shells neatly on the loading-side floor right next to the artillery breech.

一款面向 *Helldivers 2*（HellForge）的原生 C11 模组：在常规任务中必刷超级地球大炮（SEAF Artillery），支持自定义炮弹种类与数量配比（开箱默认全部为**微型核弹 Mini-Nuke**），并将 7 发地面炮弹直接生成在大炮装填口侧的平坦地板上，大幅减少搜寻与搬运时间。

> **Compatibility / 适用基线**
> - HellForge `0.5.0-beta`（Engine `0.1.58` / `2436b974`）
> - Native SDK `20`
> - Game Build `25480438`
> - Co-op mode: `per-player` (`gameplay: false` — non-gameplay / client-only group; friends do not need to install)

---

## Features / 核心功能

1. **Always Spawn SEAF Artillery（常规任务必刷超级地球大炮）**
   - Patches the `MissionDef` optional objective weight table (`0x86CFEEDB`, `class = 3`) in standard missions (verified against PE fingerprint & table signature, with `write_u32_if` atomic per-slot backup and automatic restore when disabled or unloaded).
   - Syncs host toggle to co-op joiners via SDK `share_get` / `share_set`.
2. **Custom Shell Types & Ratios（自定义炮弹种类与配比）**
   - **All mode (`mode = all`, default)**: Replaces all SEAF Artillery shells with a single type (default: `mini_nuke`).
   - **Custom mode (`mode = custom`)**: Assigns exact deterministic counts across all 6 shell types (`mini_nuke`, `hy_exp`, `exp`, `napalm`, `emp`, `smoke`).
3. **Loading-Side Floor Gathering（装填口侧地板集中生成）**
   - Uses the stock `seaf_drop_off` model (`9A61CD939A7E0256`) and its `+X/+Y` loading side to place all 7 shells. The objective marker can spawn before or after the loader and shells.
   - An unknown loader model, an unavailable loader pose, or unsafe placement keeps the vanilla shell position.

---

## Installation / 安装方法

1. Download `SeafArtilleryCustom-1.0.0.zip` from [Releases](../../releases).
2. Import the ZIP into **HellForge** and enable `SEAF Artillery Custom`.
3. **Important**: If you previously installed a standalone `AlwaysSeafArtillery` or `DisableSeafArtillery` mod, disable it to avoid conflicting `MissionDef` patches.

---

## Configuration / 配置说明

Built-in defaults work out of the box (always spawn SEAF Artillery + all Mini-Nukes + gather near loader).

To customize, edit `SeafArtilleryCustom.ini` in either location (the first takes precedence):
1. `%LOCALAPPDATA%\CowboyBingus\Helldivers2\SeafArtilleryCustom.ini` (note: sandboxed HellForge sessions use their own session `%LOCALAPPDATA%`)
2. Next to `hellforge-mod.json` inside the installed mod folder

```ini
[SeafArtilleryCustom]
; 1 = guarantee SEAF Artillery in standard missions, 0 = vanilla objective pool
always_spawn_artillery = 1

; all = replace every shell with all_type; custom = use exact counts below
mode = all
all_type = mini_nuke

; Target quantities for mode = custom (0..28 each, assigned in the order below)
mini_nuke = 0
hy_exp = 0
exp = 0
napalm = 0
emp = 0
smoke = 0

; 1 = gather 7 shells on the loading-side floor, 0 = vanilla scatter positions
gather_near_loader = 1
; Spawn height above the rack's local floor plane in metres (0.20 to 0.50)
gather_height_offset = 0.30
```

### Supported Shell Keys / 炮弹配置键

| Config Key | Shell Type | Entity Resource | Kind ID | Projectile Row |
| :--- | :--- | :--- | :--- | :--- |
| `mini_nuke` | Mini-Nuke（微型核弹） | `E09FCB5A280ACB1D` | `AE9510CE` | `99` |
| `hy_exp` | High-Yield Explosive（高爆弹） | `6B7EE87FB2EC6455` | `1A374880` | `339` |
| `exp` | Explosive（爆炸弹） | `DC19126D15692D04` | `03553D03` | `71` |
| `napalm` | Napalm（凝固汽油弹） | `E4BE3FDF0C857B7F` | `01CA4D59` | `145` |
| `emp` | Static Field（静电场） | `C02C2623B6359BB3` | `9C3C52D2` | `92` |
| `smoke` | Smoke（烟雾弹） | `F598598C47617605` | `6131FAFB` | `10` |

> **Example (`mode = custom`)**: Setting `mini_nuke = 3`, `hy_exp = 2`, `emp = 2` assigns the 7 ground shells in that exact order. Remaining slots (if total < 7) keep vanilla shell types.

---

## Technical Overview / 实现原理

- **Shell Replacement & Relocation**: Hooks `SpawnEntity` via SDK 20. For authoritative (solo/host) spawns of the 6 stock shell entities, verifies target unit residency via `component_record("UnitComponentData")` + `CanGetResource`, replaces the entity resource ID, and temporarily patches the writable translation vector (`SpawnInfo + 0x38`) for the duration of `spawn_next` (restoring the caller's bytes immediately on return).
- **Loading-Side Floor Geometry**: Derived from game build `25480438` `.unit`/`.level`/`.physics` archives (`seaf_drop_off` unit `9A61CD939A7E0256`, pillar radius `~3.50m`, 5 `attach_ammo_01..05` interaction nodes facing `(+0.707, +0.707)` in local `+X/+Y`). The 7 floor points `(4.0, 4.0)`, `(5.3, 4.6)`, `(4.1, 5.5)`, `(2.6, 6.1)`, `(2.7, 4.65)`, `(4.1, 2.15)`, `(5.2, 3.1)` were clearance-checked across 8 artillery layouts against surrounding meshes and the Havok floor hull.
- **Spawn Order**: The loader pose and model are captured before the native loader call can spawn its shells. A later shell outside that call can use the nearest unambiguous loader. The objective and terminal markers serve as diagnostics. Placement clearance was checked for the eight stock layouts above. Custom surroundings that reuse the stock model are outside that clearance check.
- **MissionDef Guarantee**: `always_artillery.c` validates `game.dll` PE headers and 162-row `MissionDef` signature before boosting/inserting SEAF Artillery (`0x86CFEEDB`) via `write_u32_if`, and cleanly restores all modified slots on disable or `hellforge_mod_unload`.

---

## Building from Source / 从源码构建与校验

Requires a local HellForge `0.5.0-beta` installation (with bundled `tools\zig\zig.exe` and `app\sdk\hellforge_mod.h` SDK 20) and Python 3 (for ZIP CRC verification):

```powershell
.\build.ps1
$zip = '.\build\SeafArtilleryCustom-1.0.0.zip'
& 'E:\Hellforge\HellForge\app\cli\HellForge.Cli.exe' mod-hash --mod $zip
.\tests\verify-zip.ps1 -ZipPath $zip
```

The ZIP verifier exercises the spawn hook against the eight layout fixtures, including the late objective marker from session `ac130358`. It checks all seven shell positions, restoration of the spawn request, and vanilla placement when the loader is missing, has an invalid pose, or uses an unknown model.
