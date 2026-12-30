# NEON BREACH Perf (1280x720, Release)

Collected: 2026-12-29 18:08

| metric | measured | budget |
|---|---:|---:|
| 3D draws | 103 | <= 200 |
| draws total (incl. UI) | 107 | - |
| triangles | 52700 | <= 250k |
| frame total (avg) | 3.32 ms | <= 18.0 ms |
| logic, script+sim (avg) | 0.9 ms | <= 4.0 ms |

## verify.ps1 output

```
=== NEON BREACH: verify ===
[ok]   menu smoke
[ok]   shot menu.png (1115774 bytes)
[ok]   field manual overlay
[ok]   menu -> arena transition
[ok]   pointer lock + mouse look + weather keys + pause/resume
[ok]   relative mouse look yaw=0.374
[ok]   bot wave 1 clear -> wave 2
[ok]   shot combat.png (1275116 bytes)
[ok]   weather rain preset
[ok]   shot weather_rain.png (1217164 bytes)
[ok]   boss wave 5 victory (storm)
[ok]   shot boss.png (1083206 bytes)
[ok]   idle gameover flow
[ok]   determinism hash@360=f81b9c4f
  stats (avg of 9 samples): draws=107 3d=103 tris=52700 total=3.32ms logic=0.9ms
[ok]   draw budget 3d_draws=103 <= 200
[ok]   frame budget total=3.32ms <= 18ms
```
