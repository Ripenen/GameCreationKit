# Animation Recipe JSON Schema

Editable intermediate format compiled by `scripts/glb_tool.py bake` into glTF 2.0
binary animation tracks.

## Single-Clip vs Multi-Clip File

A recipe file can define either **one clip** (top-level clip object) or **multiple clips**:

```json
{
  "clips": [
    { "name": "Walk", "duration": 0.9, "loop": true, "tracks": { ... } },
    { "name": "Run",  "duration": 0.6, "loop": true, "tracks": { ... } }
  ]
}
```

## Clip Fields

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `name` | string | *(required)* | Exact glTF animation clip name (used by `Model3D::FindAnimation("...")`). |
| `duration` | number | *(required)* | Clip length in seconds (`> 0`). |
| `fps` | number | `60` | Bake sample rate in Hz (`60` recommended for weapons/snappy actions, `30` for cycles). |
| `skin` | integer | `0` | Target skin index inside `.glb`. |
| `space` | `"relative"` \| `"absolute"` | `"relative"` | `relative`: offsets relative to each joint's glTF rest pose (`rest_pos + pos`, `rest_rot * rot`, `rest_scale * scale`). `absolute`: direct local TRS. |
| `euler_order` | string | `"XYZ"` | Intrinsic Euler axis order for `rot_deg` (`"XYZ"`, `"YXZ"`, `"ZXY"`, etc.). |
| `rot_compose` | `"local"` \| `"parent"` | `"local"` | In `relative` space: `local` = `rest_rot * delta_rot`, `parent` = `delta_rot * rest_rot`. |
| `default_ease` | string \| number[4] | `"smoothstep"` | Default easing applied between keyframes unless overridden per keyframe. |
| `loop` | boolean | `false` | If `true`, enforces seamless pose match at `t = duration` equal to `t = 0` and cyclic Catmull-Rom tangents. |
| `deduplicate` | boolean | `true` | Drops redundant collinear baked samples while preserving exact authored keys and curve shape. |
| `tracks` | object \| array | *(required)* | Mapping `{ "JointName": [ keyframes... ] }` or `{ "JointName": { "space": "...", "keyframes": [...] } }`. |
| `events` | array | `[]` | Gameplay/audio event markers `[{"t": 0.42, "name": "FootstepL"}]` (stored in glTF `animation.extras.events` and printed as C++ `AddEvent` calls). |

## Keyframe Fields

Each keyframe in a joint track represents the pose at time `t` (seconds, `0 <= t <= duration`), and `ease` controls the transition **from this keyframe to the next keyframe**:

| Field | Type | Description |
| --- | --- | --- |
| `t` | number | Timestamp in seconds (`required`). |
| `pos` | `[x, y, z]` | Translation in meters (delta from rest pose in `relative` space). |
| `rot_deg` | `[rx, ry, rz]` | Rotation in degrees (intrinsic `euler_order`). |
| `axis_angle` | `[ax, ay, az, deg]` | Alternative rotation as unit axis + angle in degrees. |
| `quat` | `[x, y, z, w]` | Alternative rotation as quaternion (used by `mocap_extract.py`). |
| `scale` | `number` \| `[sx, sy, sz]` | Uniform or per-axis scale multiplier (in `relative` space, `1.0` = rest). |
| `hide` | boolean | Shorthand for `scale: [1e-5, 1e-5, 1e-5]` (cleanly hides detachable parts like dropped magazines without zero-scale singularities). |
| `ease` | string \| `[x1, y1, x2, y2]` | Interpolation to next keyframe. |

## Supported Easing Modes

- `"linear"` — constant velocity
- `"smoothstep"` / `"ease_in_out"` — smooth S-curve
- `"smootherstep"` — Ken Perlin 5th-order smooth curve
- `"ease_in"` / `"ease_in_quad"` / `"ease_in_cubic"` / `"ease_in_sine"`
- `"ease_out"` / `"ease_out_quad"` / `"ease_out_cubic"` / `"ease_out_sine"`
- `"ease_in_out_cubic"` / `"ease_in_out_sine"`
- `"ease_out_back"` / `"ease_in_back"` — snappy overshoot/anticipation (great for weapon settle & mechanical clicks!)
- `"step"` — instant hold until next keyframe
- `"catmull_rom"` — smooth spline passing through all translation/scale keyframes
- `[x1, y1, x2, y2]` — custom CSS-style cubic Bezier (e.g. `[0.22, 1.0, 0.36, 1.0]`)
