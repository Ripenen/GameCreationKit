# 3D Animation Realism & Game-Suitability Quality Rubric

Structured grading framework combining objective physical metrics (`eval_anim.py`),
synchronized Reference-vs-3D visual comparison (`compare_with_ref.py`), and an
unbiased visual critic pass so animations meet production game-engine quality.

## 1. Weighted Scoring Rubric (1–10 per Criterion)

| # | Criterion | Weight | What 9–10 Looks Like | What <= 5 Looks Like |
| --- | --- | --- | --- | --- |
| 1 | **Physics, Weight & Inertia** | `25%` | Clear anticipation, acceleration/deceleration arcs, subtle overshoot and follow-through; mass feels convincing. | Linear/robotic constant-speed motion, weightless floating, abrupt linear stops. |
| 2 | **Reference Fidelity & Timing** | `25%` | Key poses, silhouettes, amplitudes, and phase percentages (`0%..100%`) align cleanly with the reference video on `compare_with_ref.py`. | Noticeable timing drift, muted or exaggerated arcs, wrong pose rhythm vs reference. |
| 3 | **Anatomy, Contacts & Clipping** | `20%` | Natural joint bend directions (knees forward, elbows back), firmly planted feet (no skating/sinking), zero mesh interpenetration. | Foot skating, ground sinking, backward knee/elbow bends, hand/prop stabbing through mesh. |
| 4 | **Game & Camera Suitability** | `20%` | Silhouette reads cleanly from gameplay camera (`fps` / 3rd-person); FPS animations don't block crosshair excessively; smooth entry/exit to `Idle`; pacing fits gameplay responsiveness. | Cluttered framing, sluggish response, awkward rest-pose transition, unreadable silhouette. |
| 5 | **Technical & Loop Cleanliness** | `10%` | `eval_anim.py` verdict `PASS` (`>= 80/100`), zero frame pops/jitter, seamless loop velocity & pose, accurate audio/gameplay `events`. | Single-frame pops, high-frequency mocap jitter, visible loop hitch, misaligned events. |

**Weighted Total:**
`Final = 0.25*Physics + 0.25*Fidelity + 0.20*Anatomy + 0.20*Suitability + 0.10*Technical`

## 2. Hard-Fail Gates (Automatic Reject Regardless of Score)

An animation **MUST** be revised if ANY of these occur:
- Single-frame angular pop or position teleport (`eval_anim.py` `hard_fails`)
- Backward knee/elbow bend or anatomically impossible twist
- Severe foot skating (`> 0.40 m/s` while planted) or ground sinking (`> 0.05 m`)
- Visible mesh clipping (limb/weapon penetrating body or another rigid part)
- Broken loop seam on a cyclic clip (`rot_gap > 10°` or visible hitch at wrap)

## 3. Pass Threshold & Iteration Budget

- **`>= 8.0 / 10` AND 0 hard fails** → **PASS** (ready for engine integration).
- **`6.5 – 7.9 / 10`** → **NEEDS POLISH**: apply concrete timestamped fixes to the `.ik.json`/`.anim.json` recipe, re-bake, and re-evaluate.
- **`< 6.5 / 10` OR any hard fail** → **FAIL**: fix root cause (e.g. switch FK limbs to Blender IK, fix pole target side, re-time major beats) and re-run evaluation.
- Run at most **3 refinement iterations** automatically; if still blocked by rig or reference ambiguity, present the comparison sheet + scores to the user for direction.

## 4. Independent Critic Subagent Template

To avoid author confirmation bias, delegate final visual grading to a fresh `research`
subagent (`invoke_subagent`, `TypeName: "research"`, `Role: "Animation Quality Critic"`)
passing **ONLY** the artifacts below (never the recipe authoring history):

```text
You are a strict 3D Game Animation Critic evaluating a GameCreationKit animation clip.
Target gameplay purpose: <e.g. "Tactical FPS pistol reload, crisp 2.0s pace">.

Inspect these files using read_file:
1. Automated kinematic report: <path/to/eval_report.json>
2. Synchronized Reference-vs-3D comparison sheet: <path/to/compare.png>
3. Rendered 3D MP4 preview (slow-motion): <path/to/preview.mp4>
4. Rubric: .agents/skills/video-to-3d-anim/references/quality-rubric.md

Return:
- Score (1-10) for each of the 5 rubric criteria + weighted final score.
- Hard-fail list (if any).
- PASS / NEEDS_POLISH / FAIL verdict.
- Up to 5 concrete, timestamped fixes (e.g. "t=0.45s: left hand clips magazine grip; move LeftHand IK target -0.02m in X and ease_out_cubic into t=0.60s").
Be critical — do not inflate scores.
```
