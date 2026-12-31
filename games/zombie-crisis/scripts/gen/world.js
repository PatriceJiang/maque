/* AUTO-GENERATED from config/world.json by tools/gen_map.py — do not hand-edit. */
export const WORLD = {
  "title": "夜间物流园 · 03号仓",
  "width": 2400,
  "height": 1600,
  "tileWidth": 2400,
  "tileHeight": 1600,
  "repeatX": 4,
  "repeatY": 4,
  "worldWidth": 9600,
  "worldHeight": 6400,
  "startTile": {
    "tx": 1,
    "ty": 1
  },
  "gates": {
    "road": {
      "y0": 710,
      "y1": 1120
    },
    "alley": {
      "x0": 1048,
      "x1": 1184
    }
  },
  "fence": {
    "leftX": 80,
    "rightX": 2316,
    "topY": 80,
    "bottomY": 1514,
    "thick": 26,
    "edgeX0": 72,
    "edgeX1": 2328,
    "edgeY0": 72,
    "edgeY1": 1528
  },
  "seams": {
    "hW": 200,
    "hH": 440,
    "vW": 180,
    "vH": 240
  },
  "bounds": {
    "x0": 64,
    "y0": 64,
    "x1": 2336,
    "y1": 1536
  },
  "playerSpawn": {
    "x": 1460,
    "y": 880
  },
  "road": {
    "y0": 690,
    "y1": 1130,
    "centerY": 890,
    "curbTop": 650,
    "curbBottom": 1170
  },
  "warehouse": {
    "name": "03号仓",
    "x0": 1500,
    "y0": 160,
    "x1": 2320,
    "y1": 650,
    "wall": 40,
    "door": {
      "x0": 1640,
      "x1": 1800,
      "y0": 610,
      "y1": 650
    },
    "interior": {
      "x0": 1540,
      "y0": 200,
      "x1": 2280,
      "y1": 610
    },
    "lootRoom": {
      "x0": 1996,
      "y0": 200,
      "x1": 2280,
      "y1": 610
    },
    "labelAt": {
      "x": 1600,
      "y": 600
    }
  },
  "breakables": [
    {
      "id": "wall_wh_front",
      "x": 1996,
      "y": 610,
      "w": 164,
      "h": 40,
      "orient": "h",
      "label": "仓库薄墙"
    },
    {
      "id": "wall_wh_mid1",
      "x": 1960,
      "y": 200,
      "w": 36,
      "h": 205,
      "orient": "v",
      "label": "仓库隔墙"
    },
    {
      "id": "wall_wh_mid2",
      "x": 1960,
      "y": 405,
      "w": 36,
      "h": 205,
      "orient": "v",
      "label": "仓库隔墙"
    }
  ],
  "solids": [
    {
      "id": "wh_top",
      "kind": "warehouse_wall",
      "x": 1500,
      "y": 160,
      "w": 820,
      "h": 40
    },
    {
      "id": "wh_left",
      "kind": "warehouse_wall",
      "x": 1500,
      "y": 160,
      "w": 40,
      "h": 490
    },
    {
      "id": "wh_right",
      "kind": "warehouse_wall",
      "x": 2280,
      "y": 160,
      "w": 40,
      "h": 490
    },
    {
      "id": "wh_bottom_left",
      "kind": "warehouse_wall",
      "x": 1500,
      "y": 610,
      "w": 140,
      "h": 40
    },
    {
      "id": "wh_bottom_mid",
      "kind": "warehouse_wall",
      "x": 1800,
      "y": 610,
      "w": 196,
      "h": 40
    },
    {
      "id": "wh_bottom_right",
      "kind": "warehouse_wall",
      "x": 2160,
      "y": 610,
      "w": 120,
      "h": 40
    },
    {
      "id": "office",
      "kind": "office",
      "x": 180,
      "y": 210,
      "w": 360,
      "h": 260,
      "label": "调度中心"
    },
    {
      "id": "generator",
      "kind": "generator",
      "x": 580,
      "y": 268,
      "w": 72,
      "h": 86
    },
    {
      "id": "truck_n",
      "kind": "truck",
      "x": 840,
      "y": 180,
      "w": 190,
      "h": 300,
      "dir": "south",
      "color": "teal"
    },
    {
      "id": "pallets_n",
      "kind": "pallets",
      "x": 1080,
      "y": 190,
      "w": 160,
      "h": 130
    },
    {
      "id": "forklift",
      "kind": "forklift",
      "x": 1130,
      "y": 450,
      "w": 96,
      "h": 126
    },
    {
      "id": "crates_office",
      "kind": "crates",
      "x": 610,
      "y": 500,
      "w": 110,
      "h": 80
    },
    {
      "id": "rack_wh_top",
      "kind": "rack",
      "x": 1570,
      "y": 208,
      "w": 300,
      "h": 58
    },
    {
      "id": "crates_wh",
      "kind": "crates",
      "x": 1830,
      "y": 520,
      "w": 80,
      "h": 80
    },
    {
      "id": "rack_loot",
      "kind": "rack",
      "x": 2020,
      "y": 208,
      "w": 240,
      "h": 52
    },
    {
      "id": "cont_a",
      "kind": "container",
      "x": 120,
      "y": 1210,
      "w": 300,
      "h": 120,
      "color": "teal"
    },
    {
      "id": "cont_b",
      "kind": "container",
      "x": 460,
      "y": 1210,
      "w": 290,
      "h": 120,
      "color": "rust"
    },
    {
      "id": "cont_c",
      "kind": "container",
      "x": 170,
      "y": 1370,
      "w": 260,
      "h": 110,
      "color": "blue"
    },
    {
      "id": "pallets_sw",
      "kind": "pallets",
      "x": 520,
      "y": 1380,
      "w": 130,
      "h": 84
    },
    {
      "id": "trailer_s",
      "kind": "trailer",
      "x": 980,
      "y": 1330,
      "w": 330,
      "h": 110
    },
    {
      "id": "bin_1",
      "kind": "bin",
      "x": 1660,
      "y": 1240,
      "w": 120,
      "h": 92
    },
    {
      "id": "bin_2",
      "kind": "bin",
      "x": 1820,
      "y": 1240,
      "w": 120,
      "h": 92
    },
    {
      "id": "pallets_se",
      "kind": "pallets",
      "x": 1700,
      "y": 1390,
      "w": 180,
      "h": 100
    },
    {
      "id": "crate_se",
      "kind": "crates",
      "x": 2120,
      "y": 1330,
      "w": 100,
      "h": 90
    },
    {
      "id": "barrier_1",
      "kind": "barrier",
      "x": 520,
      "y": 705,
      "w": 130,
      "h": 42
    },
    {
      "id": "barrier_2",
      "kind": "barrier",
      "x": 1360,
      "y": 1090,
      "w": 130,
      "h": 42
    }
  ],
  "spawnPoints": [
    {
      "id": "west_n",
      "x": 108,
      "y": 810
    },
    {
      "id": "west_s",
      "x": 108,
      "y": 1002
    },
    {
      "id": "east_n",
      "x": 2292,
      "y": 820
    },
    {
      "id": "east_s",
      "x": 2292,
      "y": 1002
    },
    {
      "id": "north_w",
      "x": 760,
      "y": 150
    },
    {
      "id": "north_e",
      "x": 1120,
      "y": 96
    },
    {
      "id": "south_w",
      "x": 760,
      "y": 1502
    },
    {
      "id": "south_e",
      "x": 1370,
      "y": 1502
    },
    {
      "id": "south_far",
      "x": 1990,
      "y": 1488
    }
  ],
  "lamps": [
    {
      "x": 310,
      "y": 660,
      "r": 230,
      "kind": "warm"
    },
    {
      "x": 940,
      "y": 660,
      "r": 235,
      "kind": "warm"
    },
    {
      "x": 1420,
      "y": 660,
      "r": 205,
      "kind": "warm"
    },
    {
      "x": 2270,
      "y": 660,
      "r": 190,
      "kind": "warm"
    },
    {
      "x": 330,
      "y": 1165,
      "r": 230,
      "kind": "warm"
    },
    {
      "x": 900,
      "y": 1170,
      "r": 230,
      "kind": "warm"
    },
    {
      "x": 1500,
      "y": 1160,
      "r": 240,
      "kind": "warm"
    },
    {
      "x": 2080,
      "y": 1170,
      "r": 220,
      "kind": "warm"
    },
    {
      "x": 1740,
      "y": 360,
      "r": 175,
      "kind": "warm"
    },
    {
      "x": 2140,
      "y": 345,
      "r": 145,
      "kind": "warm"
    },
    {
      "x": 2120,
      "y": 545,
      "r": 120,
      "kind": "warm"
    }
  ],
  "beacons": [
    {
      "x": 1720,
      "y": 648,
      "r": 125,
      "kind": "cyan"
    },
    {
      "x": 1966,
      "y": 648,
      "r": 100,
      "kind": "amber"
    }
  ],
  "lootRoom": {
    "id": "supply_room",
    "x": 2135,
    "y": 420,
    "pickups": [
      {
        "kind": "ammo",
        "x": 2135,
        "y": 332
      },
      {
        "kind": "medkit",
        "x": 2200,
        "y": 424
      },
      {
        "kind": "damage",
        "x": 2096,
        "y": 476
      },
      {
        "kind": "shield",
        "x": 2200,
        "y": 528
      },
      {
        "kind": "ammo",
        "x": 2062,
        "y": 338
      }
    ]
  },
  "entryCache": {
    "x": 1724,
    "y": 676,
    "pickups": [
      {
        "kind": "ammo",
        "x": 1700,
        "y": 676
      },
      {
        "kind": "rapid",
        "x": 1752,
        "y": 676
      }
    ]
  }
};
