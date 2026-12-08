// The HUD rule's weights (shaders/df/df_hudrule.comp), from D:/dev/zerofg-logs/cnn_hud/night1/rule_rand.json (seed 7, fitted on the random
// raycaster suites rtrain, rt4, rt5, rt6 over the RZ+ picture). Order: d, gx, gy, e, run, sat, run*low-d.
const float kBias = -2.4504380;
const float kW[7] = float[](-0.9450219, 0.2672607, 4.1684375, -0.6094486, 3.3196802, 2.5983031, 0.8518972);
