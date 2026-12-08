// The HUD rule's weights (shaders/df/df_hudrule.comp), from D:/dev/zerofg-logs/cnn_hud/night1/rule_noe_s8.json (rule_fit.py --no-e --seed 8,
// fitted on the random raycaster suites rtrain, rt4, rt5, rt6 over the RZ+ picture; seeds 7-9 with e agree within 0.1 dB per game clip).
// Order: d, gx, gy, e (unused: the cells come before the picture), run, sat, run*low-d.
const float kBias = -2.6982496;
const float kW[7] = float[](-0.7341298, -0.1441675, 3.9950218, 0.0, 2.5181661, 2.7373297, -0.3798004);
