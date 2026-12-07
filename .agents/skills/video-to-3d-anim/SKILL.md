---
name: video-to-3d-anim
description: >-
  Use this skill when the user wants to create, transfer, or refine 3D skeletal
  animations for GameCreationKit (.glb / ozz-animation) from a reference video
  or image frame sequence — covering both custom rigs (FPS weapon viewmodels,
  hands, mechanical/vehicle rigs) and humanoid characters.
---

# Video-to-3D Animation for GameCreationKit

Convert reference videos or frame sequences into production-ready glTF 2.0 (`.glb`)
skeletal animation clips compatible with GameCreationKit's `cgltf` + `ozz-animation`
GPU compute skinning pipeline.

Every animation is authored through an **editable JSON recipe** stored alongside
the asset (or in `assets/animations/`), baked cleanly into the target `.glb` with
dead-buffer compaction, validated against engine invariants, and visually verified.

## Mode Selection

Choose the extraction/authoring path based on the rig and motion:

| Target Rig & Motion | Recommended Mode | Tools Used |
| --- | --- | --- |
| Articulated limbs, planted feet (walk/run/crouch/jump), hand grabs, steering wheels, two-handed weapons, mechanical arms | **Mode A — Blender IK + FK Keyframes (Recommended for limbs & contacts)** | `read_file` (video) + [blender_ik_bake.py](./scripts/blender_ik_bake.py) + [render_anim_video.py](./scripts/render_anim_video.py) |
| Simple rigid-part rigs (FPS recoil/slide/trigger/inspect, doors, turrets, props) | **Mode B — Direct FK Keyframe Recipe** (zero Blender overhead) | `read_file` (video) + [glb_tool.py](./scripts/glb_tool.py) + [render_anim_video.py](./scripts/render_anim_video.py) |
| Full-body human acting / locomotion capture from clear camera video | **Mode C — CV Mocap + Polish** (automatic pose extraction, then edit JSON) | [mocap_extract.py](./scripts/mocap_extract.py) + [glb_tool.py](./scripts/glb_tool.py) |

> **Tip:** Modes compose cleanly — you can inspect a `.glb`, author sparse high-level keyframes with Blender IK (`blender_ik_bake.py`), save the baked FK tracks (`--out-recipe`), or even inspect/tweak live IK handles in Blender GUI (`--save-blend`).

---

## Step-by-Step Workflow

### 1. Inspect the Target `.glb` Skeleton

Always inspect the target rigged `.glb` first to learn exact joint names, parent hierarchy, rest poses, bone lengths, and existing clips:

```powershell
python .agents/skills/video-to-3d-anim/scripts/glb_tool.py inspect assets/models/<target>.glb
```

Keep in mind GameCreationKit's coordinate system (details in [gck-animation-spec.md](./references/gck-animation-spec.md)):
- **Right-handed**: `+X` right, `+Y` up, `-Z` forward.
- `Model3D::Load()` imports animations **only** for skinned meshes (`skins_count > 0`) and linearly interpolates (`ozz-animation` LERP/NLerp) between baked keys.

### 2. Analyze the Reference Video

- **Direct visual inspection**: Call `read_file` directly on the video file (`.mp4`, `.mov`, etc.) to observe full motion, rhythm, anticipation, overshoot, and weight.
- **Timestamped contact sheet** (if OpenCV / `ffmpeg` / `imageio` is installed, or if input is a folder of image frames):

```powershell
python .agents/skills/video-to-3d-anim/scripts/video_frames.py <video_or_frames_dir> --frames 12 --sheet scratch/ref_sheet.png
```

Then inspect `scratch/ref_sheet.png` via `read_file` to measure exact phase timestamps (`t`), contact moments, and audio/gameplay events.

### 3. Produce the Editable JSON Animation Recipe

Keep the recipe file (e.g. `assets/models/<category>/<ModelName>_<ClipName>.anim.json`) so animations remain non-destructive and easy to tweak. Full schema: [recipe-schema.md](./references/recipe-schema.md).

#### Path A — Blender IK + FK Keyframe Authoring (Recommended for Limbs & Ground Contacts)

Best when hands or feet must hit exact 3D targets (ground contact without foot sliding, grabbing weapons/props, punching/reaching, crouching, multi-bone limb arcs). Full schema: [ik-recipe-schema.md](./references/ik-recipe-schema.md), example: [sample_humanoid_ik_recipe.json](./examples/sample_humanoid_ik_recipe.json).

1. Author high-level core motion (`Hips`, `Spine`, `Head`, props) in `fk_tracks` and effector target keyframes (`LeftFoot`, `RightFoot`, `LeftHand`, `RightHand`) + pole targets in `ik_chains` (all in GameCreationKit `+X right, +Y up, -Z forward` meters).
2. Let Blender's native IK solver compute all intermediate shoulder/elbow/hip/knee rotations and losslessly bake the clip directly into the target `.glb`:
   ```powershell
   python .agents/skills/video-to-3d-anim/scripts/blender_ik_bake.py assets/models/<target>.glb --recipe scratch/<ClipName>.ik.json --mode replace --fps 30
   ```
   - Supports `attach_to_bone` (pinning an IK hand target to a moving magazine/steering wheel), animated `influence` (`0..1` FK↔IK blending), `match_rotation: true` (flat planted feet), `--save-blend` (saves live IK handles for Blender GUI), and `--out-recipe` (exports baked FK JSON).
   - Losslessly preserves all original `.glb` meshes, PBR/ORM textures, materials, skins, and untouched clips with dead-buffer compaction.

#### Path B — Direct FK Keyframe Authoring (Fast, Rigid/Simple Rigs)

1. Break the video into clear motion beats (e.g. `anticipation -> action peak -> recoil/follow-through -> settle/return`).
2. Author poses per joint in `"space": "relative"` (offsets from rest pose: `pos` in meters, `rot_deg` in intrinsic `XYZ` degrees, `scale` or `"hide": true`).
3. Use explicit easing (`ease_in`, `ease_out`, `ease_out_cubic`, `ease_out_back`, `smoothstep`, `catmull_rom`, or `[x1, y1, x2, y2]` cubic Bezier) — `glb_tool.py bake` resamples curves densely at `fps` (default 60) so `ozz-animation` reproduces the exact easing.
4. Add `events` (`[{"t": 0.45, "name": "MagOut"}, ...]`) for sound/VFX hooks.
5. For reference, see [sample_inspect_recipe.json](./examples/sample_inspect_recipe.json) targeting `WastelandPistolViewmodel.glb`.

#### Path C — Optional CV 3D Mocap (Humanoid Full-Body Video)

1. Check optional dependencies (`opencv-python`, `mediapipe`, `scipy`):
   ```powershell
   python .agents/skills/video-to-3d-anim/scripts/mocap_extract.py --check
   ```
   If missing and the user wants automatic mocap, install them:
   ```powershell
   python -m pip install opencv-python mediapipe
   ```
2. Extract and retarget directly to the `.glb` skeleton:
   ```powershell
   python .agents/skills/video-to-3d-anim/scripts/mocap_extract.py <video.mp4> --glb assets/models/<char>.glb --clip Run --out scratch/Run.anim.json --in-place --loop --smooth 7
   ```
   Pass `--bone-map <map.json>` if the rig uses non-standard bone names.

### 4. Bake into Target `.glb` and Validate

Inject (or replace by name) the compiled animation clip into the target `.glb`:

```powershell
python .agents/skills/video-to-3d-anim/scripts/glb_tool.py bake assets/models/<target>.glb --recipe <clip.anim.json> --mode replace --fps 60
```

- `--mode replace` overwrites any clip with the same `name` and preserves all other clips, meshes, textures, and materials.
- Dead binary chunks are automatically garbage-collected so repeated bakes never bloat the `.glb`.
- To keep the original `.glb` untouched while iterating, pass `--out scratch/test.glb`.

Immediately validate glTF 2.0 & GameCreationKit compatibility:

```powershell
python .agents/skills/video-to-3d-anim/scripts/glb_tool.py validate assets/models/<target>.glb
```

### 5. Visual Verification Loop (Mandatory)

1. **Render a 3D MP4 preview video (Primary — 3-angle split-screen in one frame via `read_file`)**:
   Use [render_anim_video.py](./scripts/render_anim_video.py) to render the skinned, lit 3D `.glb` animation in Blender EEVEE directly to an H.264 `.mp4` video with burned-in frame & timestamp overlay:
   ```powershell
   python .agents/skills/video-to-3d-anim/scripts/render_anim_video.py assets/models/<target>.glb --clip <ClipName> --out scratch/preview_<ClipName>.mp4 --view tri --fps 24 --slowmo 0.5
   ```
   - **Recommended multi-angle presets (eliminates perspective blind spots)**:
     - `--view tri` — renders **`FRONT | 3/4 | SIDE`** simultaneously in every single frame (catches elbow flips, backward knees, spine lean, and lateral slip all at once!).
     - `--view tri_fps` — renders **`FPS | 3/4 | SIDE`** simultaneously (ideal for first-person weapons & hands).
     - `--views <v1>,<v2>,<v3>` — any custom split-screen combination (e.g. `front,side,top`).
   - Single-angle presets: `three_quarter`, `fps`, `front`, `back`, `side`, `side_left`, `top`, plus `--orbit` for 360° inspection and `--dist-scale` to zoom in/out.
   - **Tip for agent video inspection (`read_file`)**: Because multimodal video reading samples ~1 frame per second, render short clips in slow motion (e.g. `--slowmo 0.25` for a 1–2s clip, or `--slowmo 0.2 --loops 2` for a 0.25s recoil) when reviewing via `read_file`, and at `--slowmo 1.0` for real-time playback review by the user.
   - Open `scratch/preview_<ClipName>.mp4` directly with **`read_file`** (multimodal video playback) and watch the actual motion side-by-side against the reference video: check timing, weight, easing, overshoot, limb bends, magazine/prop trajectories, and clipping.
2. **Optional static keyframe contact sheet** (fast fallback or frame-by-frame pose breakdown):
   ```powershell
   python .agents/skills/video-to-3d-anim/scripts/glb_tool.py preview assets/models/<target>.glb --clip <ClipName> --out scratch/preview_3d.png --frames 8 --view three_quarter
   ```
   Open `scratch/preview_3d.png` with `read_file` to inspect exact silhouette progression at fixed percentages.
3. **Objective Realism & Suitability Evaluation Gate (Mandatory before finishing)**:
   Never rely on guesswork — grade every animation with the 3-layer evaluation suite (full criteria in [quality-rubric.md](./references/quality-rubric.md)):
   - **Step A — Automated physical & kinematic metrics** (`eval_anim.py`):
     ```powershell
     python .agents/skills/video-to-3d-anim/scripts/eval_anim.py assets/models/<target>.glb --clip <ClipName> --recipe <clip.ik.json> --check-clipping --out-json scratch/eval_<ClipName>.json
     ```
     Pass `--loop` for cycling clips (`Idle`/`Walk`/`Run`), `--in-place` for treadmill locomotion, and always pass `--recipe` when an `.ik.json` exists so `eval_anim.py` also verifies every IK chain's pole alignment (`dot_perp`) in addition to velocity/jerk pops, jitter, robotic linear motion, foot skating/ground penetration, backward knees, flipped/inverted elbows, head collisions, loop seam, event sync, and Blender `BVHTree` mesh clipping.
   - **Step B — Synchronized Reference-vs-3D comparison** (`compare_with_ref.py`, when working from a reference video or frames):
     ```powershell
     python .agents/skills/video-to-3d-anim/scripts/compare_with_ref.py assets/models/<target>.glb --clip <ClipName> --ref <video_or_frames> --out scratch/compare_<ClipName>.png --view three_quarter --frames 8
     ```
     Add `--out-video scratch/sbs_<ClipName>.mp4` for a synchronized left/right comparison MP4. Inspect `compare_<ClipName>.png` via `read_file` to verify phase timing, silhouettes, and amplitudes align column-by-column.
   - **Step C — Unbiased Rubric Critic & Auto-Polish Loop**:
     Delegate grading to a fresh `research` subagent using the prompt template in [quality-rubric.md](./references/quality-rubric.md) (passing `eval_<ClipName>.json`, `compare_<ClipName>.png`, `preview_<ClipName>.mp4`, and gameplay goal).
     - **Pass bar**: weighted score **`>= 8.0 / 10`** and **0 hard fails**.
     - If `NEEDS_POLISH` or `FAIL`, apply the critic's timestamped fixes to the `.ik.json` / `.anim.json` recipe, re-bake, and re-evaluate (up to 3 iterations).
4. **In-engine verification** (when the clip is wired into C++ / `Animator`):
   - Build `Debug` (`cmake --build build --config Debug --parallel`) and capture frames via the engine's Debug MCP server (`capture_frame`, `press_key`, `wait_frames`) to verify real-time lighting, skinning bounds, and blending.
   - Check C++ integration notes and event wiring in [gck-animation-spec.md](./references/gck-animation-spec.md).

---

## Useful Extra Commands

Export an existing clip from a `.glb` into an editable JSON recipe (great for basing a new clip on an existing pose/timing):

```powershell
python .agents/skills/video-to-3d-anim/scripts/glb_tool.py extract-clip assets/models/weapons/WastelandPistolViewmodel.glb --clip Fire --out scratch/Fire.anim.json
```
