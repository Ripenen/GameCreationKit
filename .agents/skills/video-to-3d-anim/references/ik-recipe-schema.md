# Blender IK + FK Animation Recipe Schema (`.ik.json`)

Schema for `scripts/blender_ik_bake.py`, which opens a rigged `.glb` in Blender,
builds exact proxy IK chains (compatible with any glTF bone-tail layout), solves
IK + FK frames natively in Blender, and losslessly merges the baked clip back
into the original `.glb` without modifying meshes, textures, or existing clips.

All coordinates use **GameCreationKit right-handed space (`+X` right, `+Y` up, `-Z` forward, meters)** — identical to `glb_tool.py inspect` (`world_bind_pos`).

## Top-Level Fields

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `name` | string | *(required)* | glTF animation clip name. |
| `duration` | number | *(required)* | Clip length in seconds (`> 0`). |
| `fps` | number | `30` | Bake sample rate (`30` for locomotion/character clips, `60` for fast weapons/actions). |
| `skin` | integer | `0` | Target skin index inside `.glb`. |
| `euler_order` | string | `"XYZ"` | Intrinsic Euler order for `rot_deg`. |
| `default_ease` | string \| number[4] | `"smoothstep"` | Default easing between keyframes (supports all modes in [recipe-schema.md](./recipe-schema.md)). |
| `loop` | boolean | `false` | Closes start/end poses seamlessly for cycling clips. |
| `fk_tracks` | object | `{}` | Direct FK bone keyframes (`Hips`, `Spine`, `Chest`, `Head`, weapon `Slide`/`Magazine`, etc.) in rest-relative space. |
| `ik_chains` | array \| object | `[]` | One or more IK limb/effector chains solved by Blender on top of FK motion. |
| `events` | array | `[]` | Audio/gameplay events `[{"t": 0.35, "name": "FootstepL"}]`. |

## `ik_chains` Entry Fields

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `name` | string | auto | Identifier for the IK chain (e.g. `"LeftLeg"`, `"RightArm"`). |
| `effector` | string | *(required)* | End bone whose **joint origin (`head`)** must reach the IK target (e.g. `"LeftFoot"`, `"RightHand"`). |
| `chain_count` | integer | `2` | Number of parent bones above `effector` to bend (`2` = thigh+shin or upperarm+forearm; `3` = includes clavicle/shoulder). |
| `space` | `"world"` \| `"relative"` | `"world"` | `"world"`: target `pos` is GCK model-space meters (ideal for planting feet at `y = 0.05` or exact grab points). `"relative"`: offset from `effector`'s rest world position. |
| `target_keys` | array | *(required)* | Keyframes for the IK effector target: `[{"t": 0.0, "pos": [x, y, z], "rot_deg": [...], "influence": 1.0, "ease": "smoothstep"}]`. |
| `pole` | `[x, y, z]` | `null` | Static pole target position in GCK model space (guides knee forward `-Z` or elbow backward `+Z`). |
| `pole_keys` | array | `null` | Animated pole target keyframes `[{"t": 0.0, "pos": [x, y, z], "ease": "linear"}]`. |
| `pole_angle_deg` | number \| `"auto"` | `"auto"` | Automatically calibrated per chain inside Blender so the mid-joint aims directly toward `pole` (`dot ≈ +1.0`), or pass an explicit angle in degrees. |
| `match_rotation` | boolean | `false` | If `true` (or if any keyframe provides `rot_deg`/`quat`), locks `effector` orientation to the target rotation (e.g. keeps feet flat on ground `[0, 0, 0]`). |
| `attach_to_bone` | string | `null` | Parents the IK target to another moving bone in the rig (e.g. `"Magazine"` or `"PistolRoot"`) so a hand tracks a prop automatically! |
| `iterations` | integer | `500` | Blender IK solver iteration limit. |

## Tips for Natural IK Animations

1. **Planted feet during squats / walks**: Animate `Hips` via `fk_tracks` (drop `pos: [0, -0.35, 0]`), keep `LeftFoot` and `RightFoot` IK targets pinned at ground height with `"match_rotation": true`, and place knee poles in front (`z = -0.8`, i.e. GCK `-Z` forward!).
2. **Smooth FK ↔ IK transitions**: Animate `"influence": 0.0 -> 1.0 -> 0.0` on `target_keys` (e.g. left hand swings freely in FK during idle, blends to IK `1.0` while grabbing the weapon magazine, then blends back to `0.0`).
3. **Inspect live IK handles in Blender GUI**: Pass `--save-blend scratch/debug_ik.blend` to keep the live `_GCK_IKTgt_*` and `_GCK_IKPole_*` empties and constraints intact for manual fine-tuning in Blender.
