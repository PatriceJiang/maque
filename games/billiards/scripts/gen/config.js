/* 自动生成：node tools/gen_assets.mjs（源：config/table.json）—— 不要手改。 */
export const META = {
  "title": "MAQUE 8-BALL",
  "version": "1.0.0",
  "seed": 20261225,
  "width": 1280,
  "height": 720
};
export const TABLE = {
  "length": 2.4,
  "width": 1.2,
  "ball_radius": 0.0325,
  "bed_top": 0,
  "rack_apex_x": 0.6,
  "head_spot_x": -0.6,
  "rack_spacing": 0.0662,
  "corner_gap": 0.12,
  "side_gap": 0.112,
  "capture_margin": 0.006,
  "cushion_thickness": 0.052,
  "cushion_height": 0.04,
  "wood_rail_width": 0.095,
  "wood_rail_height": 0.075,
  "rail_collider_thickness": 0.06,
  "rail_collider_height": 0.08,
  "pocket_visual_radius": 0.084,
  "pocket_ring_major": 0.09,
  "pocket_ring_tube": 0.0055,
  "apron_outer_margin": 0.008,
  "apron_height": 0.2,
  "apron_top_drop": 0.025,
  "leg_size": 0.11,
  "floor_y": -0.78,
  "guide_dots": 18,
  "guide_bounce_dots": 5,
  "aim_view_distance": 0.62,
  "aim_view_height": 0.27
};
export const PHYSICS = {
  "gravity_y": -9.81,
  "ball_mass": 0.17,
  "ball_friction": 0.14,
  "ball_restitution": 0.93,
  "ball_linear_damping": 0.1,
  "ball_angular_damping": 0.8,
  "bed_friction": 0.28,
  "bed_restitution": 0.05,
  "rail_friction": 0.2,
  "rail_restitution": 0.8,
  "settle_lin": 0.035,
  "settle_ang": 1.2,
  "settle_hold": 0.25,
  "max_shot_time": 14,
  "outer_wall_size": 0.45,
  "rolling_decel": 0.3,
  "rolling_drag": 0.08
};
export const SHOT = {
  "min_speed": 0.75,
  "max_speed": 6.2,
  "charge_time": 1,
  "min_power": 0.1,
  "aim_rate": 1.45,
  "cue_rest_gap": 0.012,
  "cue_pull_min": 0.015,
  "cue_pull_max": 0.24,
  "strike_time": 0.085,
  "turn_lock": 0.22,
  "ball_restart_delay": 0.35,
  "cue_tilt": 0.09
};
export const AI = {
  "think_time": 0.85,
  "aim_time": 0.55,
  "min_cut_dot": 0.34,
  "clear_margin": 0.008,
  "ghost_margin": 0.012,
  "power_base": 0.34,
  "power_dist_gain": 0.15,
  "power_cut_gain": 0.24,
  "power_min": 0.34,
  "power_max": 0.9,
  "safety_power": 0.42,
  "prefer_short_bonus": 0.2
};
export const RULES = {
  "solids": [
    1,
    2,
    3,
    4,
    5,
    6,
    7
  ],
  "stripes": [
    9,
    10,
    11,
    12,
    13,
    14,
    15
  ],
  "eight": 8,
  "cue": 0
};
export const RACK = [
  [
    1
  ],
  [
    9,
    2
  ],
  [
    10,
    8,
    3
  ],
  [
    4,
    14,
    5,
    11
  ],
  [
    12,
    6,
    15,
    13,
    7
  ]
];
export const BALLS = [
  {
    "number": 0,
    "kind": "cue",
    "hex": "#F2EEE2",
    "srgb": [
      0.949,
      0.9333,
      0.8863
    ],
    "linear": [
      0.8879,
      0.855,
      0.7605
    ]
  },
  {
    "number": 1,
    "kind": "solid",
    "hex": "#F2C21A",
    "srgb": [
      0.949,
      0.7608,
      0.102
    ],
    "linear": [
      0.8879,
      0.5395,
      0.0103
    ]
  },
  {
    "number": 2,
    "kind": "solid",
    "hex": "#235ACB",
    "srgb": [
      0.1373,
      0.3529,
      0.7961
    ],
    "linear": [
      0.0168,
      0.1022,
      0.5972
    ]
  },
  {
    "number": 3,
    "kind": "solid",
    "hex": "#D6382E",
    "srgb": [
      0.8392,
      0.2196,
      0.1804
    ],
    "linear": [
      0.6724,
      0.0395,
      0.0273
    ]
  },
  {
    "number": 4,
    "kind": "solid",
    "hex": "#7A2FBF",
    "srgb": [
      0.4784,
      0.1843,
      0.749
    ],
    "linear": [
      0.1946,
      0.0284,
      0.521
    ]
  },
  {
    "number": 5,
    "kind": "solid",
    "hex": "#EE7A1B",
    "srgb": [
      0.9333,
      0.4784,
      0.1059
    ],
    "linear": [
      0.855,
      0.1946,
      0.011
    ]
  },
  {
    "number": 6,
    "kind": "solid",
    "hex": "#1C8B4B",
    "srgb": [
      0.1098,
      0.5451,
      0.2941
    ],
    "linear": [
      0.0116,
      0.2582,
      0.0704
    ]
  },
  {
    "number": 7,
    "kind": "solid",
    "hex": "#8C2638",
    "srgb": [
      0.549,
      0.149,
      0.2196
    ],
    "linear": [
      0.2623,
      0.0194,
      0.0395
    ]
  },
  {
    "number": 8,
    "kind": "eight",
    "hex": "#17181D",
    "srgb": [
      0.0902,
      0.0941,
      0.1137
    ],
    "linear": [
      0.0086,
      0.0091,
      0.0123
    ]
  },
  {
    "number": 9,
    "kind": "stripe",
    "hex": "#F2C21A",
    "srgb": [
      0.949,
      0.7608,
      0.102
    ],
    "linear": [
      0.8879,
      0.5395,
      0.0103
    ]
  },
  {
    "number": 10,
    "kind": "stripe",
    "hex": "#235ACB",
    "srgb": [
      0.1373,
      0.3529,
      0.7961
    ],
    "linear": [
      0.0168,
      0.1022,
      0.5972
    ]
  },
  {
    "number": 11,
    "kind": "stripe",
    "hex": "#D6382E",
    "srgb": [
      0.8392,
      0.2196,
      0.1804
    ],
    "linear": [
      0.6724,
      0.0395,
      0.0273
    ]
  },
  {
    "number": 12,
    "kind": "stripe",
    "hex": "#7A2FBF",
    "srgb": [
      0.4784,
      0.1843,
      0.749
    ],
    "linear": [
      0.1946,
      0.0284,
      0.521
    ]
  },
  {
    "number": 13,
    "kind": "stripe",
    "hex": "#EE7A1B",
    "srgb": [
      0.9333,
      0.4784,
      0.1059
    ],
    "linear": [
      0.855,
      0.1946,
      0.011
    ]
  },
  {
    "number": 14,
    "kind": "stripe",
    "hex": "#1C8B4B",
    "srgb": [
      0.1098,
      0.5451,
      0.2941
    ],
    "linear": [
      0.0116,
      0.2582,
      0.0704
    ]
  },
  {
    "number": 15,
    "kind": "stripe",
    "hex": "#8C2638",
    "srgb": [
      0.549,
      0.149,
      0.2196
    ],
    "linear": [
      0.2623,
      0.0194,
      0.0395
    ]
  }
];
export const COLORS = {
  "cloth": {
    "hex": "#0E6B57",
    "srgb": [
      0.0549,
      0.4196,
      0.3412
    ],
    "linear": [
      0.0044,
      0.147,
      0.0953
    ]
  },
  "cloth_light": {
    "hex": "#17806A",
    "srgb": [
      0.0902,
      0.502,
      0.4157
    ],
    "linear": [
      0.0086,
      0.2159,
      0.1441
    ]
  },
  "wood": {
    "hex": "#6B4328",
    "srgb": [
      0.4196,
      0.2627,
      0.1569
    ],
    "linear": [
      0.147,
      0.0561,
      0.0212
    ]
  },
  "wood_dark": {
    "hex": "#3A2317",
    "srgb": [
      0.2275,
      0.1373,
      0.0902
    ],
    "linear": [
      0.0423,
      0.0168,
      0.0086
    ]
  },
  "floor": {
    "hex": "#3A2A20",
    "srgb": [
      0.2275,
      0.1647,
      0.1255
    ],
    "linear": [
      0.0423,
      0.0232,
      0.0144
    ]
  },
  "wall": {
    "hex": "#122B31",
    "srgb": [
      0.0706,
      0.1686,
      0.1922
    ],
    "linear": [
      0.006,
      0.0242,
      0.0307
    ]
  },
  "pocket": {
    "hex": "#050708",
    "srgb": [
      0.0196,
      0.0275,
      0.0314
    ],
    "linear": [
      0.0015,
      0.0021,
      0.0024
    ]
  },
  "brass": {
    "hex": "#B58A45",
    "srgb": [
      0.7098,
      0.5412,
      0.2706
    ],
    "linear": [
      0.4621,
      0.2542,
      0.0595
    ]
  },
  "neon_gold": {
    "hex": "#FFC66B",
    "srgb": [
      1,
      0.7765,
      0.4196
    ],
    "linear": [
      1,
      0.5647,
      0.147
    ]
  },
  "neon_teal": {
    "hex": "#6EE7D8",
    "srgb": [
      0.4314,
      0.9059,
      0.8471
    ],
    "linear": [
      0.1559,
      0.7991,
      0.6867
    ]
  },
  "clear": {
    "hex": "#071015",
    "srgb": [
      0.0275,
      0.0627,
      0.0824
    ],
    "linear": [
      0.0021,
      0.0052,
      0.0075
    ]
  },
  "env": {
    "hex": "#1A2228",
    "srgb": [
      0.102,
      0.1333,
      0.1569
    ],
    "linear": [
      0.0103,
      0.016,
      0.0212
    ]
  },
  "ui_bg": {
    "hex": "#0B1620",
    "srgb": [
      0.0431,
      0.0863,
      0.1255
    ],
    "linear": [
      0.0033,
      0.008,
      0.0144
    ]
  },
  "ui_panel": {
    "hex": "#101E28",
    "srgb": [
      0.0627,
      0.1176,
      0.1569
    ],
    "linear": [
      0.0052,
      0.013,
      0.0212
    ]
  },
  "ui_text": {
    "hex": "#EEF4F5",
    "srgb": [
      0.9333,
      0.9569,
      0.9608
    ],
    "linear": [
      0.855,
      0.9047,
      0.9131
    ]
  },
  "ui_dim": {
    "hex": "#93A6AD",
    "srgb": [
      0.5765,
      0.651,
      0.6784
    ],
    "linear": [
      0.2918,
      0.3813,
      0.4179
    ]
  },
  "ui_gold": {
    "hex": "#F2C879",
    "srgb": [
      0.949,
      0.7843,
      0.4745
    ],
    "linear": [
      0.8879,
      0.5776,
      0.1912
    ]
  },
  "ui_teal": {
    "hex": "#7DE0D1",
    "srgb": [
      0.4902,
      0.8784,
      0.8196
    ],
    "linear": [
      0.2051,
      0.7454,
      0.6376
    ]
  },
  "ui_red": {
    "hex": "#FF6B6B",
    "srgb": [
      1,
      0.4196,
      0.4196
    ],
    "linear": [
      1,
      0.147,
      0.147
    ]
  },
  "ui_green": {
    "hex": "#74E39A",
    "srgb": [
      0.4549,
      0.8902,
      0.6039
    ],
    "linear": [
      0.1746,
      0.7682,
      0.3231
    ]
  }
};
export const POCKETS = [
  {
    "id": "corner_far_left",
    "kind": "corner",
    "sx": -1,
    "sz": -1,
    "x": -1.2,
    "z": -0.6
  },
  {
    "id": "corner_near_left",
    "kind": "corner",
    "sx": -1,
    "sz": 1,
    "x": -1.2,
    "z": 0.6
  },
  {
    "id": "corner_far_right",
    "kind": "corner",
    "sx": 1,
    "sz": -1,
    "x": 1.2,
    "z": -0.6
  },
  {
    "id": "corner_near_right",
    "kind": "corner",
    "sx": 1,
    "sz": 1,
    "x": 1.2,
    "z": 0.6
  },
  {
    "id": "side_far",
    "kind": "side",
    "sx": 0,
    "sz": -1,
    "x": 0,
    "z": -0.6
  },
  {
    "id": "side_near",
    "kind": "side",
    "sx": 0,
    "sz": 1,
    "x": 0,
    "z": 0.6
  }
];
export const DERIVED = {
  "rest_y": 0.0325,
  "corner_near": 0.0935,
  "capture_depth": 0.0385,
  "side_half": 0.0855,
  "max_ball_x": 1.1675,
  "max_ball_z": 0.5675,
  "row_dx": 0.05733088173052983,
  "outer_x": 1.355,
  "outer_z": 0.755
};
export const RACK_POS = {
  "0": {
    "x": -0.6,
    "z": 0
  },
  "1": {
    "x": 0.6,
    "z": 0
  },
  "2": {
    "x": 0.6573308817305298,
    "z": 0.0331
  },
  "3": {
    "x": 0.7146617634610597,
    "z": 0.0662
  },
  "4": {
    "x": 0.7719926451915895,
    "z": -0.0993
  },
  "5": {
    "x": 0.7719926451915895,
    "z": 0.0331
  },
  "6": {
    "x": 0.8293235269221193,
    "z": -0.0662
  },
  "7": {
    "x": 0.8293235269221193,
    "z": 0.1324
  },
  "8": {
    "x": 0.7146617634610597,
    "z": 0
  },
  "9": {
    "x": 0.6573308817305298,
    "z": -0.0331
  },
  "10": {
    "x": 0.7146617634610597,
    "z": -0.0662
  },
  "11": {
    "x": 0.7719926451915895,
    "z": 0.0993
  },
  "12": {
    "x": 0.8293235269221193,
    "z": -0.1324
  },
  "13": {
    "x": 0.8293235269221193,
    "z": 0.0662
  },
  "14": {
    "x": 0.7719926451915895,
    "z": -0.0331
  },
  "15": {
    "x": 0.8293235269221193,
    "z": 0
  }
};
export const ASSETS = {
  ballTex: (n) => `assets/tex/ball_${n}.png`,
  panel: "assets/tex/ui/panel.png",
  helpPanel: "assets/tex/ui/help_panel.png",
  hudBar: "assets/tex/ui/hud_bar.png",
  cardOff: "assets/tex/ui/card_off.png",
  cardOn: "assets/tex/ui/card_on.png",
  pillOff: "assets/tex/ui/pill_off.png",
  pillOn: "assets/tex/ui/pill_on.png",
  menuGradient: "assets/tex/ui/menu_gradient.png",
  vignette: "assets/tex/ui/vignette.png",
  powerFrame: "assets/tex/ui/power_frame.png",
  powerPanel: "assets/tex/ui/power_panel.png",
  btn: "assets/tex/ui/btn.png",
  btnHover: "assets/tex/ui/btn_hover.png",
  toast: "assets/tex/ui/toast.png",
  font: "../../scenes/fonts/AlibabaPuHuiTi-3-55-Regular.ttf",
  ringMesh: "assets/mesh/ring.mesh.json",
  ballMesh: "assets/mesh/ball.mesh.json",
};
