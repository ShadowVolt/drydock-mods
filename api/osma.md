# `.osma` Keyframed Animation Format (API 1.3)

Binary skeletal animation clip shared identically across OpenShores (`hook/`), Drydock Preview, and community `"npc"` expansion packs. All multi-byte fields are **little-endian**.

## Header (24 bytes)

| Offset | Type | Field | Notes |
|---:|---|---|---|
| `0` | `char[4]` | `magic` | ASCII `"OSMA"` (`0x4F 0x53 0x4D 0x41`) |
| `4` | `uint16` | `version` | Must be `1` |
| `6` | `uint16` | `flags` | Reserved bitfield (`0` for version `1`) |
| `8` | `float32` | `fps` | Playback frames per second (`> 0`) |
| `12` | `uint16` | `frames` | Total frame count (`>= 1`) |
| `14` | `uint8` | `loop` | `1` to loop continuously, `0` for one-shot |
| `15` | `uint8` | `joint_mode` | `0` = canonical `DpBody` indices (`uint8[joint_count]`), `1` = named joints (`char[32][joint_count]`) for `.osmm` v2 rigs |
| `16` | `float32` | `stride_ft` | Ground travel distance in feet per loop (`0` for in-place clips) |
| `20` | `uint16` | `joint_count` | Number of animated joints (`1..64`) |
| `22` | `uint16` | `reserved` | Must be `0` |

## Joint Table (offset 24)

- When `joint_mode == 0`: `joint_count` unsigned bytes (`uint8[joint_count]`) identifying canonical `DpBody` bone slots.
- When `joint_mode == 1`: `joint_count` fixed 32-byte UTF-8 NUL-padded joint names (`char[32][joint_count]`) matched by name to an `.osmm` v2 skeleton.

## Frame Matrix Stream

Immediately after the joint table, stored frame-major then joint-major:

```
float32 poses[frames][joint_count][12]
```

Each pose is a finite row-major 3x4 affine transform `[m00, m01, m02, tx, m10, m11, m12, ty, m20, m21, m22, tz]`:

- `joint_mode == 0`: the change from the standing pose, in the axes of the body (X right, Y forward, Z up), turning about the slot's own joint; what hangs on it follows. Identity means standing. The translation of slot `0` is in feet for hips 2.86 ft up and is scaled to each figure's hips; that of slots `1` and `2` is ignored.
- `joint_mode == 1`: the joint in its parent joint, its whole place.

Total file size must equal:

- `joint_mode == 0`: `24 + joint_count + frames * joint_count * 48`
- `joint_mode == 1`: `24 + joint_count * 32 + frames * joint_count * 48`

Files are capped at `4 MB` per individual `.osma` clip and `32 MB` total per mod/pack folder.

## Canonical Clips (0..13)

`idle`, `walk`, `run`, `sit`, `sit_eat`, `work_console`, `work_kneel`, `talk_gesture`, `talk_nod`, `salute`, `brace`, `sleep`, `carry`, `cower`.
