# Fractional alpha from a plate pair

Recovers glow, glass, smoke, hair and soft shadow from two generations of the same subject,
on white and on black: `alpha = 1 - (light - dark)·D / (D·D)`, where `D` is the difference
of the two backgrounds.

`../generate/generate.py --cut plates` makes the pair and solves it. When the plates differ
it only prints a note, because a wide glow trips the check too: look at the result for
ghosting and fringes, and generate again only if you see them. For a pair you already have:

```
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/image/alpha_dualplate/dual_plate_alpha.py --light <white.png> --dark <black.png> --output <out.png>
```

The result is exact only when both plates show the same subject in the same place. So the
dark plate is first shifted by a few pixels to fit (`pair_align.py`), and then
`dual_plate_pair_gate.py` checks the pair. On the verdict `regenerate` the command exits 1
but has already written the file, so do not take the file as a sign of success. Both steps
share one inconsistency metric; do not add a second one.
