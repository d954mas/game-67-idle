# Animation Clips

Humanoid skeletal clips for a game character: walk, jump, punch, wave, idle.

## Order

1. Library first: `node ai_studio/assets/catalog/search.mjs --query "<action> animation" --json`.
   Mixamo-skeleton packs cover most locomotion and combat basics.
2. A gap the library cannot fill is authored in Blender on the character's own
   rig, through `nt-blender-production`.

## Retarget and check

Tools live in `ai_studio/assets/tools/blender/`; its README lists every option.

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/blender/retarget.py --source <clip.glb> --target <character.glb> --out <out.glb> --foot-lock
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/blender/clip_check.py <out.glb>
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/blender/review.py <out.glb>
```

- The rig map is detected from joint names; a new rig family needs one JSON file
  in `retarget_maps/`.
- Open the review card before handing a clip on: the checks catch foot slide,
  pops and soles under the floor, not a wrong or lifeless pose.
- A clip enters the game through asset intake with its provenance, and stays
  bound by the character's and the source clip's licenses.
