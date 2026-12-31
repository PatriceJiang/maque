#!/usr/bin/env node
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, '..', '..');

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.scn': 'application/json; charset=utf-8',
  '.wasm': 'application/wasm',
  '.data': 'application/octet-stream',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.webp': 'image/webp',
  '.wav': 'audio/wav',
  '.ogg': 'audio/ogg',
  '.mp3': 'audio/mpeg',
  '.ttf': 'font/ttf',
  '.otf': 'font/otf',
  '.svg': 'image/svg+xml',
  '.ico': 'image/x-icon',
};

const SKIP_DIRS = new Set(['.git', '.cache', 'shots', 'docs', 'tools', 'tests', 'sims', 'reports', 'node_modules']);
const SKIP_EXTS = new Set(['.ps1', '.cmd', '.bat', '.sh', '.py', '.md', '.txt']);

let dir = path.join(repoRoot, 'build-wasm', 'samples', 'web');
let gameDir = '';
let port = 8080;
let host = '127.0.0.1';

const args = process.argv.slice(2);
for (let i = 0; i < args.length; ++i) {
  if ((args[i] === '-d' || args[i] === '--dir') && args[i + 1]) {
    dir = path.resolve(args[++i]);
  } else if ((args[i] === '-g' || args[i] === '--game') && args[i + 1]) {
    gameDir = path.resolve(args[++i]);
  } else if ((args[i] === '-p' || args[i] === '--port') && args[i + 1]) {
    port = Number(args[++i]) || port;
  } else if ((args[i] === '-h' || args[i] === '--host') && args[i + 1]) {
    host = args[++i];
  }
}

if (!fs.existsSync(path.join(dir, 'index.html'))) {
  console.error(`maque web server: index.html not found in ${dir}`);
  console.error('Build first: powershell -File tools\\web\\build.ps1');
  process.exit(1);
}

if (gameDir && !fs.existsSync(gameDir)) {
  console.error(`maque web server: game dir not found: ${gameDir}`);
  process.exit(1);
}

function collectGameFiles(rootDir) {
  const files = [];
  const scenes = [];
  function walk(cur, relPrefix) {
    const entries = fs.readdirSync(cur, { withFileTypes: true });
    for (const ent of entries) {
      if (ent.name.startsWith('.') && ent.name !== '.bestScore' && ent.name !== '.bestWave') continue;
      const full = path.join(cur, ent.name);
      const rel = relPrefix ? `${relPrefix}/${ent.name}` : ent.name;
      if (ent.isDirectory()) {
        if (SKIP_DIRS.has(ent.name)) continue;
        walk(full, rel);
      } else if (ent.isFile()) {
        const ext = path.extname(ent.name).toLowerCase();
        if (SKIP_EXTS.has(ext)) continue;
        const st = fs.statSync(full);
        files.push({ path: rel, size: st.size });
        if (ext === '.scn') scenes.push(rel);
      }
    }
  }
  walk(rootDir, '');
  files.sort((a, b) => a.path.localeCompare(b.path));
  scenes.sort();
  return {
    name: path.basename(rootDir),
    mount: '/game',
    scenes,
    files,
  };
}

function sendFile(res, fullPath, overrideMime) {
  fs.stat(fullPath, (err, st) => {
    if (err || !st.isFile()) {
      res.writeHead(404);
      res.end('Not Found');
      return;
    }
    const ext = path.extname(fullPath).toLowerCase();
    res.writeHead(200, {
      'Content-Type': overrideMime || MIME[ext] || 'application/octet-stream',
      'Cache-Control': 'no-cache',
    });
    fs.createReadStream(fullPath).pipe(res);
  });
}

const server = http.createServer((req, res) => {
  const urlPath = decodeURIComponent(new URL(req.url || '/', `http://${host}:${port}`).pathname);

  // 1) 动态游戏 manifest 与资源下载端点
  if (gameDir && urlPath === '/__maque_game/manifest.json') {
    const manifest = collectGameFiles(gameDir);
    const body = JSON.stringify(manifest);
    res.writeHead(200, {
      'Content-Type': 'application/json; charset=utf-8',
      'Cache-Control': 'no-cache',
    });
    res.end(body);
    return;
  }
  if (gameDir && urlPath.startsWith('/__maque_game/')) {
    const rel = urlPath.slice('/__maque_game/'.length);
    const full = path.resolve(gameDir, rel);
    if (!full.startsWith(gameDir + path.sep) && full !== gameDir) {
      res.writeHead(403);
      res.end('Forbidden');
      return;
    }
    sendFile(res, full);
    return;
  }

  // 2) 直接访问 http://127.0.0.1:8080/menu.scn（或任意 *.scn）→ 返回播放器壳页
  //    index.html 会读取 location.pathname 并自动挂载 gameDir 后启动对应的 .scn
  if (urlPath.endsWith('.scn')) {
    const raw = req.headers.accept || '';
    if (!raw.includes('application/json')) {
      sendFile(res, path.join(dir, 'index.html'), 'text/html; charset=utf-8');
      return;
    }
  }

  // 3) 常规静态引擎文件（index.html / bootstrap.mjs / maque_web.*）
  const rel = urlPath === '/' ? 'index.html' : urlPath.replace(/^\/+/, '');
  const full = path.resolve(dir, rel);
  if (!full.startsWith(dir + path.sep) && full !== dir) {
    res.writeHead(403);
    res.end('Forbidden');
    return;
  }
  sendFile(res, full);
});

server.listen(port, host, () => {
  console.log(`maque WebGPU player: http://${host}:${port}/`);
  console.log(`engine dir: ${dir}`);
  if (gameDir) {
    const m = collectGameFiles(gameDir);
    console.log(`mounted game: ${gameDir} (${m.files.length} files, scenes: ${m.scenes.join(', ')})`);
    if (m.scenes.length > 0) {
      console.log(`direct scene URL: http://${host}:${port}/${m.scenes[0]}`);
    }
  }
});
