# NEON BREACH engine benchmark

Collected: 2026-12-29 18:00; Release; 1280x720; MAQUE_PACE=0; MAQUE_STORAGE=mem://; median of 3 reps.

| mode | scenario | total ms | est. FPS | gfx frame3d | layer3d | 3d.shadow | 3d.main | 3d.submit | 3d.clear | layer2d | ui.batch | 3d/ui draws |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| default | arena_wave1 | 3.11 | 321.43 | 1.86 | 1.37 | 0.30 | 0.19 | 0.83 | 0.00 | 0.46 | 0.13 | 93/4 |
| fifo | arena_wave1 | 16.56 | 60.40 | 15.25 | 1.80 | 0.41 | 0.23 | 1.08 | 0.00 | 0.57 | 0.15 | 93/4 |
| default | arena_boss | 4.54 | 220.05 | 3.05 | 2.53 | 0.63 | 0.51 | 1.33 | 0.00 | 0.50 | 0.15 | 144/4 |
| fifo | arena_boss | 16.70 | 59.88 | 14.16 | 4.49 | 1.18 | 0.92 | 2.27 | 0.00 | 0.88 | 0.26 | 144/4 |

Notes: `est. FPS = 1000 / averaged [stats] total`; `total` includes the render acquire/present wait, so
Fifo runs saturate at the display refresh (~16.6 ms here) while Auto/Mailbox expose real render throughput.
`gfx *` phases are CPU-side averages from `MAQUE_GFX_TRACE=1` (opt-in timing, 60-frame windows).
