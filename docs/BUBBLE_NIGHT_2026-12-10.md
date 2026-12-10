# The bubble, night of 2026-12-09 → 10 (lab, branch bubble-lab)

The bubble: in a pan with the character held still on screen, both flow fields carry his motion ~32 px out into the background, so a ring
of background around him moves with him. Measures: `street_turn` (RE4, x4: PHASES=4 GAP=2) pooled PSNR, and `ring_psnr.py`, which gives
the background's PSNR by distance from the character's layer (ids layer 7). Battery = `edge_queue.sh` (8 real clips x2 + 3 at x4).
840 costs: `ZTB_TURBO=1 TIMING_ONLY=1` on a1s, ABBA, plus per-stage GPU timestamps (`-DZFG_DF_PROFILE=1`, printed at teardown).

## What stands

| build | RE4 x4 | ring 24-48 px (phase 1/4) | 840 x4 per frame | 840 x2 per pair |
|---|---|---|---|---|
| shipped package (aVTF on) | 34.03 | — | 0.845 ms | 0.965 ms |
| package, aVTF off (`m_n512`) | 34.03 | — | 0.783 | 0.930 |
| + propagation (`pr1`, PROP 1) | 34.93 | 35.32 | 0.812 | 0.940 |
| + gated election (`g8`, bubble-apk3) | 35.13 | 36.53 | ~0.84 | ~1.00 |
| + full election (`q3s1`, cost no object) | 35.20 | 37.27 | ~0.87 | ~1.06 |

`g8` = PROP 1 + EDGE_CAND 6 (df_alt step 4, SLIM 1) + EDGE_TAPS 3 + EDGE_DIS 8, aVTF off. At x4 it costs about what the shipped package
does (the aVTF it drops pays for it); every clip of the battery equal or better than the package (rayman60 -0.1 = two fade pairs, see below).
APK: `D:\dev\armsx2-apk\armsx2-bubble3-5e87001.apk` (ZeroFG-DEV branch bubble-apk3), not installed.

## Propagation (df_patch_q.comp, ZFG_DF_PROP)

Neighbour flows R level px away compete as starts in the patch search (the fix at the source).
- Reach: 8 → 34.86, 12 → 34.93, 16 → 34.95, 24 → 34.98 on RE4, but 16/24 lose on katamari (-0.2 / -0.3): 12 stays.
- Levels: not on the finest 34.58, finest only 34.61, not on the two finest 34.25: both ends matter (the finest fixes the 24-48 ring,
  the coarse levels the far field). Cost on the 840 nearly the same either way (+0.027..0.038 ms/frame at x4).
- PROP_SKIP (a wave whose patches all see their own start around them skips the test): same pixels, no saving.
- PROP_BIAS (propagated starts easier to accept): RE4 up to 35.07 but katamari -0.3 / -0.4. Not kept.
- PROP 4 (two neighbours, the axis alternating by parity): 34.82, saves ~0.008 ms. Not worth it.
- rayman60 -0.11: all of it in two fade-to-black/white pairs (54, 58) where both builds make garbage; without the 3 worst pairs 19.09 vs
  19.07 (`worst_tiles.py`).

## The election (df_alt.comp + the final pass, EDGE_CAND 6)

Per cell of the solved field: the motions 24 and 48 px away on the axes that differ from the cell's own; the one most of them agree with.
The final pass tests it against the pixel's own motion on the A/B pictures and keeps the better.
- On top of propagation: RE4 35.21 (step 1) / 35.18 (step 4); the ring 24-48 35.3 → 37.3. Every clip equal or better.
- **Cost lesson (corrected):** the per-stage timestamps say the alt pass costs 0.006-0.036 ms. The earlier "a pass of its own costs
  0.13 ms" came from a wrong ABBA model. The cost is the final pass's image test (+0.056 ms) and the cleanup it feeds (+0.013).
- EDGE_TAPS 3 = 5 in quality. The own motion's centre tap is the pixel's own `dis`, so it needs no reads.
- EDGE_DIS N: the test runs only where the own motion's A/B disagreement exceeds N (0..255). 4 / 8 / 16 trade ring for cost
  (36.83 / 36.53 / 36.07; final pass 0.583 / 0.577 / 0.570 ms vs 0.551 without election).
- EDGE_NOFLOW (switched pixel taken as consistent, no flow reads): the cheapest of all, final and cleanup below no-election (fewer doubt
  tiles), but -0.07 on gow2s50 / gears: the doubt there was useful. Not kept, but it shows the cleanup (0.44 ms) is driven by the doubt.
- ALT_PATCH (election from the finest patch flows, beside the dense passes): 0.006 ms but ring 37.2 → 36.3. Not kept.
- EDGE_CAND 8 (election inside the final pass by subgroup broadcasts): +0.88 ms. EDGE_CAND 7 (shared memory + barriers) was +0.71.
  **The final pass takes neither barriers nor subgroup ops on the Adreno.**
- ALT_SLIM 1/2 (no dynamic indexing; far ring only where the near one differs): same pixels, no measurable saving (the alt pass is
  already cheap).

## Temporal stability

`temporal_diag.py` on street_turn x4 (3 pairs, every 5th; the error's own temporal residual along the true motion, as dB: higher = the
error moves with the scene instead of coming unstuck). Next to the character (24 px around layer 7):

| build | unstuck near the character | unstuck, occlusion band | unstuck, motion |
|---|---|---|---|
| package | 28.98 dB | 29.66 | 37.34 |
| pr1 | 30.71 | 30.55 | 39.18 |
| g8 | 31.07 | 30.77 | 39.36 |

The fix is also a temporal-stability gain (+2.1 dB beside the character).

## aVTF

On top of propagation: no PSNR effect (34.93 = 34.93). The owner saw it working against the fix in game: off in every APK since.

## Open

- In game: does `g8` (bubble-apk3) remove what is left around the character (the owner's eye, RE4)?
- The disocclusion strip (0-4 px band ~25-26 dB) is untouched by all of this: next target (LSFG-like soft blend of the two motions there).
- The cleanup pass is the second most expensive pass (0.44 ms on a1s): driven by the doubt tiles; the NOFLOW result says the doubt
  can drop a lot, the question is which doubt is useful.
