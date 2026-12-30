// 由 tools/gen_world.mjs 从 config/game.json 生成 —— 不要手改。
/* eslint-disable */
export const META = {
  "id": "game.echo-maze",
  "title": "回声盲道",
  "subtitle": "ECHO CANE",
  "version": "1.0.0",
  "seed": 20261226,
  "width": 1280,
  "height": 720
};
export const WORLD = {
  "cell": 2.2,
  "wall_height": 2.9,
  "cap_height": 0.07,
  "floor_thickness": 0.12,
  "base_height": 0.5,
  "base_margin": 1.2,
  "eye_height": 1.46,
  "camera": {
    "fov_y": 42,
    "near": 0.1,
    "far": 140,
    "overview_elevation_deg": 60,
    "overview_target": [
      0,
      0.9,
      0
    ],
    "overview_pad": 0.9,
    "overview_center_x": 0.29,
    "overview_ndc_half_x": 0.58,
    "overview_ndc_y": 0.92,
    "orbit_amp_rad": 0.04,
    "orbit_speed": 0.32
  }
};
export const PLAYER = {
  "radius": 0.34,
  "speed": 1.85,
  "turn_speed": 1.95,
  "step_length": 0.68,
  "key_pickup": 0.72
};
export const CANE = {
  "charge_time": 0.95,
  "min_power": 0.16,
  "cooldown": 0.32,
  "speed_of_sound": 343,
  "rays": 24,
  "second_rays": 12,
  "ray_phase": 0.37,
  "second_phase": 0.21,
  "range_min": 2.2,
  "range_gain": 7.4,
  "echo_gain": 1.12,
  "strength_floor": 0.35,
  "second_gain": 0.42,
  "path_limit": 1.05,
  "min_echo_dist": 0.35,
  "door_boost": 1.25,
  "key_boost": 1.45,
  "direct_gain": 0.72,
  "spatial_min": 1,
  "spatial_max_pad": 2.6,
  "zones": {
    "light_max": 0.4,
    "mid_max": 0.72
  }
};
export const GRADE = {
  "a_time": 1.5,
  "a_noise": 1.6
};
export const AUDIO = {
  "master": 0.86
};
export const MATERIALS = {
  "concrete": {
    "label": "混凝土",
    "reflectivity": 0.86,
    "absorb": 0.035,
    "pitch": 0.94,
    "color": "#8e939c",
    "texture": "assets/tex/concrete.png",
    "roughness": 0.88,
    "metallic": 0,
    "env": 0.42,
    "uv": [
      1.15,
      1.5
    ]
  },
  "wood": {
    "label": "木板",
    "reflectivity": 0.78,
    "absorb": 0.07,
    "pitch": 1,
    "color": "#9a6a44",
    "texture": "assets/tex/wood.png",
    "roughness": 0.74,
    "metallic": 0,
    "env": 0.34,
    "uv": [
      1,
      1.35
    ]
  },
  "metal": {
    "label": "金属",
    "reflectivity": 0.93,
    "absorb": 0.025,
    "pitch": 1.08,
    "color": "#7c8fa2",
    "texture": "assets/tex/metal.png",
    "roughness": 0.3,
    "metallic": 0.82,
    "env": 0.9,
    "uv": [
      1.15,
      1.35
    ]
  },
  "glass": {
    "label": "玻璃",
    "reflectivity": 0.9,
    "absorb": 0.04,
    "pitch": 1.22,
    "color": "#4b7e86",
    "texture": "",
    "roughness": 0.16,
    "metallic": 0.35,
    "env": 1.25,
    "uv": [
      1,
      1
    ]
  },
  "fabric": {
    "label": "织物",
    "reflectivity": 0.42,
    "absorb": 0.3,
    "pitch": 0.82,
    "color": "#87444f",
    "texture": "assets/tex/fabric.png",
    "roughness": 0.95,
    "metallic": 0,
    "env": 0.25,
    "uv": [
      1.15,
      1.35
    ]
  },
  "door": {
    "label": "出口门",
    "reflectivity": 0.92,
    "absorb": 0.03,
    "pitch": 0.9
  },
  "key": {
    "label": "钥匙",
    "reflectivity": 1,
    "absorb": 0,
    "pitch": 1
  }
};
export const FLOOR_TONES = {
  "slate": "#4a5561",
  "stone": "#615d54",
  "rust": "#694f43",
  "wood": "#70543a",
  "garage": "#3c434c",
  "moss": "#4c5a4d"
};
export const AMBIENCE = {
  "apartment": {
    "interval": [
      3,
      6.2
    ],
    "loops": [
      {
        "clip": "traffic_bed",
        "volume": 0.16,
        "spatial": false
      },
      {
        "clip": "rain",
        "volume": 0.075,
        "spatial": false
      },
      {
        "clip": "vent",
        "volume": 0.34,
        "spatial": true,
        "anchor": "inside_corner",
        "min_distance": 1.2,
        "max_distance": 14
      }
    ],
    "events": [
      {
        "clip": "car",
        "weight": 3,
        "volume": 1.1,
        "placement": "car",
        "min_distance": 3,
        "max_distance": 45
      },
      {
        "clip": "drip",
        "weight": 3.2,
        "volume": 0.56,
        "placement": "inside",
        "min_distance": 0.8,
        "max_distance": 14
      },
      {
        "clip": "dog",
        "weight": 2,
        "volume": 1,
        "placement": "corner",
        "min_distance": 2.8,
        "max_distance": 45
      },
      {
        "clip": "horn",
        "weight": 0.8,
        "volume": 0.55,
        "placement": "corner",
        "min_distance": 3,
        "max_distance": 45
      }
    ]
  },
  "old_store": {
    "interval": [
      2.8,
      5.8
    ],
    "loops": [
      {
        "clip": "traffic_bed",
        "volume": 0.13,
        "spatial": false
      },
      {
        "clip": "rain",
        "volume": 0.06,
        "spatial": false
      },
      {
        "clip": "vent",
        "volume": 0.3,
        "spatial": true,
        "anchor": "inside_corner",
        "min_distance": 1.2,
        "max_distance": 14
      }
    ],
    "events": [
      {
        "clip": "cat",
        "weight": 3.2,
        "volume": 1.1,
        "placement": "side",
        "min_distance": 2.2,
        "max_distance": 40
      },
      {
        "clip": "dog",
        "weight": 2,
        "volume": 0.95,
        "placement": "corner",
        "min_distance": 2.8,
        "max_distance": 45
      },
      {
        "clip": "car",
        "weight": 2.2,
        "volume": 1,
        "placement": "car",
        "min_distance": 3,
        "max_distance": 45
      },
      {
        "clip": "drip",
        "weight": 2.2,
        "volume": 0.5,
        "placement": "inside",
        "min_distance": 0.8,
        "max_distance": 14
      },
      {
        "clip": "horn",
        "weight": 0.6,
        "volume": 0.52,
        "placement": "corner",
        "min_distance": 3,
        "max_distance": 45
      }
    ]
  },
  "garage": {
    "interval": [
      2.4,
      5.2
    ],
    "loops": [
      {
        "clip": "traffic_bed",
        "volume": 0.17,
        "spatial": false
      },
      {
        "clip": "vent",
        "volume": 0.32,
        "spatial": true,
        "anchor": "inside_corner",
        "min_distance": 1.2,
        "max_distance": 14
      },
      {
        "clip": "hum",
        "volume": 0.3,
        "spatial": true,
        "anchor": "outside_far",
        "min_distance": 2.2,
        "max_distance": 40
      }
    ],
    "events": [
      {
        "clip": "car",
        "weight": 4,
        "volume": 1.3,
        "placement": "car",
        "min_distance": 3,
        "max_distance": 45
      },
      {
        "clip": "horn",
        "weight": 1.8,
        "volume": 0.65,
        "placement": "corner",
        "min_distance": 3,
        "max_distance": 45
      },
      {
        "clip": "dog",
        "weight": 1.4,
        "volume": 0.9,
        "placement": "corner",
        "min_distance": 2.8,
        "max_distance": 45
      },
      {
        "clip": "drip",
        "weight": 2.4,
        "volume": 0.55,
        "placement": "inside",
        "min_distance": 0.8,
        "max_distance": 14
      },
      {
        "clip": "cat",
        "weight": 0.7,
        "volume": 0.95,
        "placement": "side",
        "min_distance": 2.2,
        "max_distance": 40
      }
    ]
  }
};
export const COLORS = {
  "bg": [
    0.0196,
    0.0275,
    0.0392
  ],
  "bgSoft": [
    0.0431,
    0.0667,
    0.0902
  ],
  "text": [
    0.9098,
    0.9294,
    0.949
  ],
  "dim": [
    0.498,
    0.5529,
    0.6118
  ],
  "dimmer": [
    0.2941,
    0.3451,
    0.4
  ],
  "gold": [
    0.9098,
    0.7255,
    0.4157
  ],
  "teal": [
    0.3843,
    0.8392,
    0.7843
  ],
  "red": [
    0.8863,
    0.4078,
    0.3529
  ],
  "green": [
    0.5451,
    0.8784,
    0.5412
  ],
  "panel": [
    0.0431,
    0.0667,
    0.0941
  ],
  "panelEdge": [
    0.1647,
    0.2118,
    0.2588
  ],
  "powerLight": [
    0.4078,
    0.8471,
    0.7843
  ],
  "powerMid": [
    0.9137,
    0.749,
    0.4157
  ],
  "powerHeavy": [
    0.9412,
    0.4784,
    0.3451
  ]
};
export const ASSETS = {
  "ring": "assets/tex/ring.png",
  "vignette": "assets/tex/vignette.png",
  "helpPanel": "assets/tex/help_panel.png",
  "resultPanel": "assets/tex/result_panel.png",
  "pill": "assets/tex/pill.png",
  "pillOn": "assets/tex/pill_on.png",
  "resultBtn": "assets/tex/result_btn.png",
  "resultBtnOn": "assets/tex/result_btn_on.png"
};
export const LEVELS = [
  {
    "id": "storage",
    "name": "第一夜 · 寄存间",
    "short": "寄存间",
    "subtitle": "停电后的旧商场夹层，只有回声和远处的车流。",
    "task": "exit",
    "taskTitle": "找到出口",
    "seed": 4101,
    "cols": 9,
    "rows": 9,
    "cell": 2.2,
    "grid": [
      "#########",
      "#.#.....#",
      "#.#.###.#",
      "#.#...#.#",
      "#.###.#.#",
      "#...#...#",
      "###.#.#.#",
      "#.....#.#",
      "#########"
    ],
    "mats": [
      [
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete"
      ],
      [
        "concrete",
        "",
        "metal",
        "",
        "",
        "",
        "",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "metal",
        "",
        "concrete",
        "concrete",
        "wood",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "wood",
        "",
        "",
        "",
        "metal",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "wood",
        "glass",
        "glass",
        "",
        "metal",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "",
        "",
        "glass",
        "",
        "",
        "",
        "concrete"
      ],
      [
        "concrete",
        "metal",
        "metal",
        "",
        "concrete",
        "",
        "wood",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "",
        "",
        "",
        "",
        "wood",
        "",
        "concrete"
      ],
      [
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete"
      ]
    ],
    "floorTones": [
      [
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0
      ],
      [
        0,
        0,
        0,
        1,
        2,
        2,
        0,
        0,
        0
      ],
      [
        0,
        2,
        0,
        0,
        0,
        0,
        0,
        2,
        0
      ],
      [
        0,
        2,
        0,
        0,
        1,
        1,
        0,
        2,
        0
      ],
      [
        0,
        1,
        0,
        0,
        0,
        0,
        0,
        1,
        0
      ],
      [
        0,
        1,
        2,
        2,
        0,
        0,
        1,
        1,
        0
      ],
      [
        0,
        0,
        0,
        1,
        0,
        2,
        0,
        0,
        0
      ],
      [
        0,
        0,
        1,
        1,
        2,
        2,
        0,
        0,
        0
      ],
      [
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0
      ]
    ],
    "start": [
      1,
      1
    ],
    "startDir": "S",
    "exit": [
      7,
      7
    ],
    "door": [
      8,
      7
    ],
    "exitDir": "E",
    "key": null,
    "par_time": 85,
    "par_noise": 6,
    "ambient": "apartment",
    "palette": "storage",
    "overview": {
      "target": [
        -6.002,
        0.9,
        0
      ],
      "pos": [
        -6.002,
        34.119,
        19.179
      ],
      "fovY": 42,
      "orbitAmp": 0.04,
      "orbitSpeed": 0.32
    }
  },
  {
    "id": "old_store",
    "name": "第二夜 · 旧物仓",
    "short": "旧物仓",
    "subtitle": "堆满旧家具的仓库，钥匙落在某个安静的尽头。",
    "task": "key_exit",
    "taskTitle": "找到钥匙，再找到出口",
    "seed": 5217,
    "cols": 11,
    "rows": 9,
    "cell": 2.2,
    "grid": [
      "###########",
      "#.........#",
      "###.#####.#",
      "#.........#",
      "#.#######.#",
      "#.......#.#",
      "#.#.#####.#",
      "#.#.......#",
      "###########"
    ],
    "mats": [
      [
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete"
      ],
      [
        "concrete",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "concrete"
      ],
      [
        "concrete",
        "wood",
        "wood",
        "",
        "fabric",
        "fabric",
        "metal",
        "metal",
        "metal",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "metal",
        "concrete",
        "concrete",
        "concrete",
        "wood",
        "wood",
        "wood",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "wood",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "wood",
        "",
        "fabric",
        "fabric",
        "metal",
        "metal",
        "metal",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "wood",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "concrete"
      ],
      [
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete"
      ]
    ],
    "floorTones": [
      [
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0
      ],
      [
        0,
        1,
        2,
        2,
        0,
        0,
        1,
        1,
        2,
        2,
        0
      ],
      [
        0,
        0,
        0,
        1,
        0,
        0,
        0,
        0,
        0,
        1,
        0
      ],
      [
        0,
        0,
        1,
        1,
        2,
        2,
        0,
        0,
        1,
        1,
        0
      ],
      [
        0,
        2,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0
      ],
      [
        0,
        2,
        0,
        0,
        1,
        1,
        2,
        2,
        0,
        0,
        0
      ],
      [
        0,
        1,
        0,
        2,
        0,
        0,
        0,
        0,
        0,
        2,
        0
      ],
      [
        0,
        1,
        0,
        2,
        0,
        0,
        1,
        1,
        2,
        2,
        0
      ],
      [
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0
      ]
    ],
    "start": [
      1,
      1
    ],
    "startDir": "E",
    "exit": [
      7,
      5
    ],
    "door": [
      7,
      4
    ],
    "exitDir": "N",
    "key": [
      1,
      7
    ],
    "par_time": 120,
    "par_noise": 10,
    "ambient": "old_store",
    "palette": "old_store",
    "overview": {
      "target": [
        -7.101,
        0.9,
        0
      ],
      "pos": [
        -7.101,
        38.93,
        21.957
      ],
      "fovY": 42,
      "orbitAmp": 0.04,
      "orbitSpeed": 0.32
    }
  },
  {
    "id": "garage",
    "name": "第三夜 · 地下车库",
    "short": "地下车库",
    "subtitle": "引擎声在墙外驶过，通风管低鸣；找到安全出口。",
    "task": "exit",
    "taskTitle": "找到出口",
    "seed": 6311,
    "cols": 13,
    "rows": 11,
    "cell": 2.2,
    "grid": [
      "#############",
      "#.#.........#",
      "#.#.#######.#",
      "#.#.......#.#",
      "#.#.#.###.#.#",
      "#.#.#...#...#",
      "#.#####.#.#.#",
      "#.#...#.#...#",
      "#.#.#.#.###.#",
      "#...#...#...#",
      "#############"
    ],
    "mats": [
      [
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete"
      ],
      [
        "concrete",
        "",
        "glass",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "glass",
        "",
        "fabric",
        "fabric",
        "concrete",
        "concrete",
        "concrete",
        "metal",
        "metal",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "concrete",
        "",
        "",
        "",
        "",
        "",
        "",
        "",
        "fabric",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "concrete",
        "",
        "metal",
        "",
        "glass",
        "glass",
        "glass",
        "",
        "fabric",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "concrete",
        "",
        "metal",
        "",
        "",
        "",
        "glass",
        "",
        "",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "glass",
        "fabric",
        "fabric",
        "fabric",
        "concrete",
        "",
        "concrete",
        "",
        "metal",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "glass",
        "",
        "",
        "",
        "concrete",
        "",
        "concrete",
        "",
        "",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "glass",
        "",
        "fabric",
        "",
        "concrete",
        "",
        "concrete",
        "metal",
        "metal",
        "",
        "concrete"
      ],
      [
        "concrete",
        "",
        "",
        "",
        "metal",
        "",
        "",
        "",
        "glass",
        "",
        "",
        "",
        "concrete"
      ],
      [
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete",
        "concrete"
      ]
    ],
    "floorTones": [
      [
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0
      ],
      [
        0,
        1,
        0,
        2,
        0,
        0,
        1,
        1,
        2,
        2,
        0,
        0,
        0
      ],
      [
        0,
        0,
        0,
        1,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        2,
        0
      ],
      [
        0,
        0,
        0,
        1,
        2,
        2,
        0,
        0,
        1,
        1,
        0,
        2,
        0
      ],
      [
        0,
        2,
        0,
        0,
        0,
        1,
        0,
        0,
        0,
        0,
        0,
        1,
        0
      ],
      [
        0,
        2,
        0,
        0,
        0,
        1,
        2,
        2,
        0,
        0,
        1,
        1,
        0
      ],
      [
        0,
        1,
        0,
        0,
        0,
        0,
        0,
        1,
        0,
        2,
        0,
        0,
        0
      ],
      [
        0,
        1,
        0,
        2,
        0,
        0,
        0,
        1,
        0,
        2,
        0,
        0,
        0
      ],
      [
        0,
        0,
        0,
        1,
        0,
        2,
        0,
        0,
        0,
        0,
        0,
        2,
        0
      ],
      [
        0,
        0,
        1,
        1,
        0,
        2,
        0,
        0,
        0,
        1,
        2,
        2,
        0
      ],
      [
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0
      ]
    ],
    "start": [
      1,
      1
    ],
    "startDir": "S",
    "exit": [
      9,
      9
    ],
    "door": [
      9,
      8
    ],
    "exitDir": "N",
    "key": null,
    "par_time": 160,
    "par_noise": 14,
    "ambient": "garage",
    "palette": "garage",
    "overview": {
      "target": [
        -7.001,
        0.9,
        0
      ],
      "pos": [
        -7.001,
        49.948,
        28.318
      ],
      "fovY": 42,
      "orbitAmp": 0.04,
      "orbitSpeed": 0.32
    }
  }
];
export const CFG = { META, WORLD, PLAYER, CANE, GRADE, AUDIO, MATERIALS, FLOOR_TONES, AMBIENCE, COLORS, ASSETS, LEVELS };
