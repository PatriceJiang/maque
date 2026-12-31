import createMaque from './maque_web.mjs';

export const BUILTIN_GAMES = [
  { id: 'flappy', label: 'Flappy Bird', path: '/samples/flappy/flappy.scn', hint: 'Space / 点击 扇翅，R 重开' },
  { id: 'td', label: '小小塔防 (Tower Defense)', path: '/scenes/td/menu.scn', hint: '鼠标点击选关与建造防御塔' },
  { id: 'sokoban', label: '推箱子 (Sokoban)', path: '/scenes/sokoban/sokoban.scn', hint: '方向键 / WASD 移动，R 重开' },
  { id: 'anim', label: '动画演示 (Anim)', path: '/scenes/anim/anim.scn', hint: '2D 动画与物理确定性演示' },
  { id: 'ball', label: '弹球 (Ball)', path: '/scenes/ball.scn', hint: '基础物理弹球场景' },
];

// 与 modules/core/data/schema/platform.yaml 的 MQ_KEY_* 对齐
const KEY_MAP = {
  Escape: 1,
  Space: 2,
  Enter: 3,
  NumpadEnter: 3,
  Tab: 4,
  Backspace: 5,
  ArrowLeft: 6,
  ArrowRight: 7,
  ArrowUp: 8,
  ArrowDown: 9,
  F1: 1001, F2: 1002, F3: 1003, F4: 1004,
  F5: 1005, F6: 1006, F7: 1007, F8: 1008,
  F9: 1009, F10: 1010, F11: 1011, F12: 1012,
};

function mapDomKey(ev) {
  if (KEY_MAP[ev.code] !== undefined) return KEY_MAP[ev.code];
  if (ev.code.startsWith('Key') && ev.code.length === 4) {
    return ev.code.charCodeAt(3); // 'A'..'Z' (65..90)
  }
  if (ev.code.startsWith('Digit') && ev.code.length === 6) {
    return ev.code.charCodeAt(5); // '0'..'9' (48..57)
  }
  if (ev.key && ev.key.length === 1) {
    const ch = ev.key.toUpperCase().charCodeAt(0);
    if (ch >= 32 && ch <= 126) return ch;
  }
  return 0;
}

function cString(mod, text) {
  const bytes = new TextEncoder().encode(text);
  const ptr = mod._malloc(bytes.length + 1);
  mod.HEAPU8.set(bytes, ptr);
  mod.HEAPU8[ptr + bytes.length] = 0;
  return ptr;
}

function ensureDir(FS, dirPath) {
  const parts = dirPath.split('/').filter(Boolean);
  let cur = '';
  for (const part of parts) {
    cur += '/' + part;
    try { FS.mkdir(cur); } catch {}
  }
}

export async function fetchGameManifest() {
  try {
    const res = await fetch('/__maque_game/manifest.json', { cache: 'no-store' });
    if (!res.ok) return null;
    return await res.json();
  } catch {
    return null;
  }
}

async function mountHttpGame(mod, manifest, onStatus) {
  if (!manifest || !Array.isArray(manifest.files) || manifest.files.length === 0) return;
  const mountRoot = manifest.mount || '/game';
  ensureDir(mod.FS, mountRoot);
  const total = manifest.files.length;
  let done = 0;
  let bytesLoaded = 0;
  const totalBytes = manifest.files.reduce((acc, f) => acc + (f.size || 0), 0);
  const concurrency = 8;
  let cursor = 0;

  async function worker() {
    while (cursor < total) {
      const idx = cursor++;
      const item = manifest.files[idx];
      const url = `/__maque_game/${item.path.split('/').map(encodeURIComponent).join('/')}`;
      const res = await fetch(url);
      if (!res.ok) throw new Error(`加载游戏资源失败 (${res.status}): ${item.path}`);
      const buf = new Uint8Array(await res.arrayBuffer());
      const vfsPath = `${mountRoot}/${item.path}`;
      const slash = vfsPath.lastIndexOf('/');
      if (slash > 0) ensureDir(mod.FS, vfsPath.slice(0, slash));
      mod.FS.writeFile(vfsPath, buf);
      ++done;
      bytesLoaded += buf.byteLength;
      if (done === total || done % 8 === 0) {
        const mb = (bytesLoaded / (1024 * 1024)).toFixed(1);
        const totalMb = (totalBytes / (1024 * 1024)).toFixed(1);
        onStatus?.(`正在加载游戏资源 ${manifest.name}：${done}/${total} (${mb}/${totalMb} MB)…`);
      }
    }
  }

  await Promise.all(Array.from({ length: Math.min(concurrency, total) }, () => worker()));
}

async function initWebGPUDevice() {
  if (typeof navigator === 'undefined' || !navigator.gpu) {
    throw new Error('当前浏览器不支持 WebGPU（请使用最新版 Chrome / Edge，并确保通过 http://localhost 或 https:// 访问）。');
  }
  const adapter = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' });
  if (!adapter) {
    throw new Error('无法获取 WebGPU GPUAdapter（请检查硬件加速是否开启）。');
  }
  const requiredLimits = {};
  if (adapter.limits?.maxSampledTexturesPerShaderStage > 16) {
    requiredLimits.maxSampledTexturesPerShaderStage = adapter.limits.maxSampledTexturesPerShaderStage;
  }
  const device = await adapter.requestDevice({ requiredLimits });
  device.addEventListener('uncapturederror', (ev) => {
    console.error('[webgpu uncapturederror]', ev.error?.message || ev.error);
  });
  device.lost.then((info) => {
    console.error('[webgpu device lost]', info.reason, info.message);
  });
  return { adapter, device };
}

function computeCanvasSize(canvas) {
  const dpr = Math.min(window.devicePixelRatio || 1, 2);
  const rect = canvas.getBoundingClientRect();
  const cssW = Math.max(1, Math.round(rect.width || canvas.clientWidth || 800));
  const cssH = Math.max(1, Math.round(rect.height || canvas.clientHeight || 600));
  const w = Math.max(1, Math.round(cssW * dpr));
  const h = Math.max(1, Math.round(cssH * dpr));
  return { w, h, dpr };
}

// 浏览器客户端坐标 → Canvas 物理像素坐标（左上原点、y 向下），由引擎 window_to_world 统一映射到世界坐标
function clientToCanvasPx(canvas, clientX, clientY) {
  const rect = canvas.getBoundingClientRect();
  const cw = Math.max(1, rect.width);
  const ch = Math.max(1, rect.height);
  const px = ((clientX - rect.left) / cw) * canvas.width;
  const py = ((clientY - rect.top) / ch) * canvas.height;
  return { px, py };
}

export async function startMaqueWeb({
  canvas,
  scenePath = '/samples/flappy/flappy.scn',
  gameManifest = null,
  onStatus,
  onFrame,
  onError,
} = {}) {
  if (!canvas) throw new Error('canvas element is required');
  if (!canvas.id) canvas.id = 'canvas';

  onStatus?.('正在初始化 WebGPU 设备…');
  const { device } = await initWebGPUDevice();

  onStatus?.('正在加载 maque WASM 引擎与游戏资源…');
  const mod = await createMaque({
    preinitializedWebGPUDevice: device,
    locateFile: (file) => new URL(file, import.meta.url).href,
    print: (line) => console.log('[maque]', line),
    printErr: (line) => console.warn('[maque]', line),
  });

  if (gameManifest) {
    await mountHttpGame(mod, gameManifest, onStatus);
  }

  let scene = 0;
  let rafId = 0;
  let stopped = false;
  let fpsCount = 0;
  let fpsTime = performance.now();
  let lastFps = 0;

  function loadScene(path) {
    if (scene) {
      mod._mq_host_scene_destroy(scene);
      scene = 0;
    }
    const p = cString(mod, path);
    scene = mod._mq_host_scene_create(p, 0);
    mod._free(p);
    if (!scene) throw new Error(`mq_host_scene_create failed: ${path}`);

    const { w, h } = computeCanvasSize(canvas);
    canvas.width = w;
    canvas.height = h;
    const sel = cString(mod, `#${canvas.id}`);
    const rc = mod._mq_host_attach_canvas(scene, sel, w, h);
    mod._free(sel);
    if (rc !== 0) {
      throw new Error(`mq_host_attach_canvas failed (rc=${rc})`);
    }
    onStatus?.(`运行中 · WebGPU · ${path}`);
  }

  // ---- DOM 输入绑定 ----
  const mapMouseButton = (b) => (b === 2 ? 1 : b === 1 ? 2 : 0);

  const onPointerDown = (ev) => {
    if (!scene) return;
    canvas.focus?.();
    try { canvas.setPointerCapture(ev.pointerId); } catch {}
    const { px, py } = clientToCanvasPx(canvas, ev.clientX, ev.clientY);
    mod._mq_host_push_pointer(scene, 0, mapMouseButton(ev.button), px, py);
    if (mod._mq_host_pointer_locked(scene) && document.pointerLockElement !== canvas) {
      canvas.requestPointerLock?.();
    }
  };
  const onPointerUp = (ev) => {
    if (!scene) return;
    const { px, py } = clientToCanvasPx(canvas, ev.clientX, ev.clientY);
    mod._mq_host_push_pointer(scene, 1, mapMouseButton(ev.button), px, py);
  };
  const onPointerMove = (ev) => {
    if (!scene) return;
    if (document.pointerLockElement === canvas) {
      mod._mq_host_push_pointer_delta(scene, ev.movementX, -ev.movementY);
    } else {
      const { px, py } = clientToCanvasPx(canvas, ev.clientX, ev.clientY);
      mod._mq_host_push_pointer(scene, 2, 0, px, py);
    }
  };
  const onWheel = (ev) => {
    if (!scene) return;
    ev.preventDefault();
    const { px, py } = clientToCanvasPx(canvas, ev.clientX, ev.clientY);
    mod._mq_host_push_pointer(scene, 3, ev.deltaY > 0 ? -1 : 1, px, py);
  };
  const onContextMenu = (ev) => ev.preventDefault();

  const onKeyDown = (ev) => {
    if (!scene) return;
    if (ev.target && (ev.target.tagName === 'SELECT' || ev.target.tagName === 'INPUT')) return;
    const key = mapDomKey(ev);
    if (key) {
      if ([2, 6, 7, 8, 9].includes(key)) ev.preventDefault();
      mod._mq_host_push_key(scene, key, 1, 0);
    }
  };
  const onKeyUp = (ev) => {
    if (!scene) return;
    const key = mapDomKey(ev);
    if (key) mod._mq_host_push_key(scene, key, 0, 0);
  };
  const onPointerLockChange = () => {
    if (!scene) return;
    mod._mq_host_set_pointer_lock(scene, document.pointerLockElement === canvas ? 1 : 0);
  };

  canvas.addEventListener('pointerdown', onPointerDown);
  window.addEventListener('pointerup', onPointerUp);
  canvas.addEventListener('pointermove', onPointerMove);
  canvas.addEventListener('wheel', onWheel, { passive: false });
  canvas.addEventListener('contextmenu', onContextMenu);
  window.addEventListener('keydown', onKeyDown);
  window.addEventListener('keyup', onKeyUp);
  document.addEventListener('pointerlockchange', onPointerLockChange);

  const resizeObserver = new ResizeObserver(() => {
    if (!scene) return;
    const { w, h } = computeCanvasSize(canvas);
    if (w !== canvas.width || h !== canvas.height) {
      canvas.width = w;
      canvas.height = h;
      mod._mq_host_resize(scene, w, h);
    }
  });
  resizeObserver.observe(canvas);

  loadScene(scenePath);

  const fixed = 1 / 60;
  const maxSteps = 8;
  let accumulator = 0;
  let previous = performance.now() / 1000;

  function destroy() {
    stopped = true;
    if (rafId) cancelAnimationFrame(rafId);
    resizeObserver.disconnect();
    canvas.removeEventListener('pointerdown', onPointerDown);
    window.removeEventListener('pointerup', onPointerUp);
    canvas.removeEventListener('pointermove', onPointerMove);
    canvas.removeEventListener('wheel', onWheel);
    canvas.removeEventListener('contextmenu', onContextMenu);
    window.removeEventListener('keydown', onKeyDown);
    window.removeEventListener('keyup', onKeyUp);
    document.removeEventListener('pointerlockchange', onPointerLockChange);
    if (scene) {
      mod._mq_host_scene_destroy(scene);
      scene = 0;
    }
  }

  function frame(nowMs) {
    if (stopped || !scene) return;
    try {
      const now = nowMs / 1000;
      accumulator += Math.min(Math.max(now - previous, 0), 0.25);
      previous = now;
      let steps = 0;
      while (accumulator >= fixed && steps < maxSteps) {
        if (mod._mq_host_step(scene) !== 0) throw new Error('mq_host_step failed');
        accumulator -= fixed;
        ++steps;
      }
      if (steps === maxSteps) accumulator = 0;

      const rrc = mod._mq_host_render(scene);
      if (rrc !== 0) throw new Error(`mq_host_render failed (rc=${rrc})`);

      ++fpsCount;
      if (nowMs - fpsTime >= 500) {
        lastFps = Math.round((fpsCount * 1000) / (nowMs - fpsTime));
        fpsCount = 0;
        fpsTime = nowMs;
      }
      onFrame?.({
        frame: Number(mod._mq_host_frame(scene)),
        fps: lastFps,
      });

      if (!mod._mq_host_should_quit(scene)) {
        rafId = requestAnimationFrame(frame);
      } else {
        onStatus?.('场景已退出');
      }
    } catch (error) {
      onError?.(error);
    }
  }

  rafId = requestAnimationFrame(frame);

  return {
    mod,
    switchScene(path) {
      accumulator = 0;
      previous = performance.now() / 1000;
      loadScene(path);
      if (!rafId && !stopped) rafId = requestAnimationFrame(frame);
    },
    destroy,
  };
}

// 兼容保留旧 P0 导出名
export const runMaqueP0 = startMaqueWeb;
