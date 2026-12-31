/* 《僵尸危机》音频薄封装：audio_play / audio_stop / audio_state / audio_master_volume.
 *
 * 模块状态在同一包的 VM 内跨场景保留（menu.scn ↔ game.scn）。
 * 所有失败（无音频后端、缺文件、池满）静默返回 0，不影响玩法与确定性。
 */

const PREFIX = 'assets/audio/';

export const AUDIO_NAMES = Object.freeze([
  'pistol', 'uzi', 'shotgun', 'mg', 'rocket_fire', 'rocket_boom',
  'fireball', 'slam',
  'hit', 'kill', 'hurt', 'pickup', 'pickup_weapon', 'buff', 'heal', 'dash', 'empty',
  'wave_start', 'wave_clear', 'boss_roar', 'wall_break', 'gameover',
  'menu_move', 'menu_start', 'menu_manual', 'ambient',
]);

const SFX_BUS = 'sfx';
const MUSIC_BUS = 'music';
const SFX_TRIM = 0.86;
const MAX_ACTIVE = 36;
const PROTECTED = {
  wave_start: 1, wave_clear: 1, boss_roar: 1, gameover: 1, wall_break: 1, rocket_boom: 1,
};
const CAPS = {
  pistol: 4, uzi: 4, shotgun: 3, mg: 4, rocket_fire: 2, rocket_boom: 2,
  fireball: 3, slam: 2,
  hit: 6, kill: 4, hurt: 2, pickup: 3, pickup_weapon: 1, buff: 2, heal: 2, dash: 2, empty: 2,
  wave_start: 1, wave_clear: 1, boss_roar: 1, wall_break: 1, gameover: 1,
  menu_move: 2, menu_start: 1, menu_manual: 2,
};

const PATHS = Object.create(null);
for (let i = 0; i < AUDIO_NAMES.length; i++) PATHS[AUDIO_NAMES[i]] = PREFIX + AUDIO_NAMES[i] + '.wav';

const HAS_PLAY = typeof audio_play === 'function';
const HAS_STOP = typeof audio_stop === 'function';
const HAS_STATE = typeof audio_state === 'function';
const HAS_ENABLED = typeof audio_enabled === 'function';
const HAS_MASTER = typeof audio_master_volume === 'function';
const HAS_GLOBAL = typeof global_has === 'function' && typeof global_get === 'function' && typeof global_set === 'function';

let _muted = false;
let _volume = 1.0;
let _inited = false;
let _ambientWanted = false;
let _ambientVoice = 0;
const _ambientVolume = 0.52;
const _vh = [];
const _vn = [];

function _stopHandle(h) {
  try { if (HAS_STOP) audio_stop(h); } catch (e) { /* ignore */ }
}

function _stopSfx() {
  for (let i = 0; i < _vh.length; i++) _stopHandle(_vh[i]);
  _vh.length = 0;
  _vn.length = 0;
}

function _stopAmbient() {
  if (_ambientVoice > 0) {
    _stopHandle(_ambientVoice);
    _ambientVoice = 0;
  }
}

function _prune() {
  let w = 0;
  for (let i = 0; i < _vh.length; i++) {
    let st = 0;
    try { st = HAS_STATE ? audio_state(_vh[i]) : 0; } catch (e) { st = 0; }
    if (st === 1) {
      _vh[w] = _vh[i];
      _vn[w] = _vn[i];
      w++;
    }
  }
  _vh.length = w;
  _vn.length = w;
}

function _ambientAlive() {
  if (_ambientVoice <= 0) return false;
  try { return HAS_STATE && audio_state(_ambientVoice) === 1; } catch (e) { return false; }
}

function _ensureAmbient() {
  if (!HAS_PLAY || _muted || _volume <= 0) return 0;
  if (_ambientAlive()) return _ambientVoice;
  _ambientVoice = 0;
  let h = 0;
  try { h = audio_play(PATHS.ambient, _ambientVolume, 1, MUSIC_BUS); } catch (e) { h = 0; }
  if (h > 0) _ambientVoice = h;
  return _ambientVoice;
}

function _applyMaster() {
  if (!HAS_MASTER) return;
  try { audio_master_volume(_muted ? 0 : _volume); } catch (e) { /* ignore */ }
}

function _syncGlobals() {
  if (!HAS_GLOBAL) return;
  try {
    global_set('zc.volume', Math.round(_volume * 100));
    global_set('zc.mute', _muted ? 1 : 0);
  } catch (e) { /* ignore */ }
}

/** 幂等初始化；读取已保存的音量/静音（global），启动环境音。 */
export function initAudio() {
  if (!_inited) {
    _inited = true;
    if (HAS_GLOBAL) {
      try {
        if (global_has('zc.volume')) {
          const v = parseFloat(global_get('zc.volume'));
          if (isFinite(v)) _volume = Math.max(0, Math.min(1, v / 100));
        }
        if (global_has('zc.mute')) _muted = global_get('zc.mute') !== 0;
      } catch (e) { /* ignore */ }
    }
  }
  _ambientWanted = true;
  _applyMaster();
  return _ensureAmbient() > 0;
}

export function play(name, volume) {
  const path = PATHS[name];
  if (path === undefined) return 0;
  if (name === 'ambient') {
    _ambientWanted = true;
    return _ensureAmbient();
  }
  if (!HAS_PLAY || _muted || _volume <= 0) return 0;
  let vol = volume === undefined ? 1 : +volume;
  if (!(vol > 0)) return 0;
  if (vol > 1.5) vol = 1.5;
  vol *= SFX_TRIM;
  _prune();
  const cap = CAPS[name] || 4;
  let count = 0;
  for (let i = 0; i < _vn.length; i++) if (_vn[i] === name) count++;
  while (count >= cap) {
    for (let i = 0; i < _vn.length; i++) {
      if (_vn[i] === name) {
        _stopHandle(_vh[i]);
        _vh.splice(i, 1);
        _vn.splice(i, 1);
        count--;
        break;
      }
    }
  }
  if (_vh.length >= MAX_ACTIVE) {
    let evicted = false;
    for (let i = 0; i < _vh.length; i++) {
      if (!PROTECTED[_vn[i]]) {
        _stopHandle(_vh[i]);
        _vh.splice(i, 1);
        _vn.splice(i, 1);
        evicted = true;
        break;
      }
    }
    if (!evicted && !PROTECTED[name]) return 0;
  }
  let h = 0;
  try { h = audio_play(path, vol, 0, SFX_BUS); } catch (e) { return 0; }
  if (!(h > 0)) return 0;
  _vh.push(h);
  _vn.push(name);
  return h;
}

export function setMuted(on) {
  const next = !!on;
  if (next === _muted) { _applyMaster(); return _muted; }
  _muted = next;
  if (next) {
    _stopSfx();
    _stopAmbient();
  } else if (_inited && _ambientWanted) {
    _ensureAmbient();
  }
  _applyMaster();
  _syncGlobals();
  return _muted;
}

export function isMuted() { return _muted; }

export function setVolume(v) {
  const n = +v;
  _volume = isFinite(n) ? Math.max(0, Math.min(1, n)) : 1;
  if (!_muted) {
    if (_volume <= 0) _stopAmbient();
    else if (_inited && _ambientWanted) _ensureAmbient();
  }
  _applyMaster();
  _syncGlobals();
  return _volume;
}

export function getVolume() { return _volume; }

export function setAmbient(on) {
  _ambientWanted = !!on;
  if (!_ambientWanted) _stopAmbient();
  else if (_inited) _ensureAmbient();
  return _ambientWanted;
}

export function stopAll() {
  _stopSfx();
  _stopAmbient();
  _ambientWanted = false;
}

export function audioDebug() {
  let enabled = 0;
  try { enabled = HAS_ENABLED ? audio_enabled() : 0; } catch (e) { enabled = 0; }
  let live = 0;
  for (let i = 0; i < _vh.length; i++) {
    try { if (HAS_STATE && audio_state(_vh[i]) === 1) live++; } catch (e) { /* ignore */ }
  }
  return {
    api: HAS_PLAY, enabled, muted: _muted, volume: _volume, inited: _inited,
    ambientAlive: _ambientAlive(), activeSfx: live,
  };
}
