/* NEON BREACH — audio helper (scripts/lib/audio.js)
 *
 * Thin, allocation-light layer over the engine's one-shot audio API:
 *   audio_play(path, volume, loop, bus) -> voice handle (0 = failed)
 *   audio_stop(voice), audio_state(voice), audio_enabled()
 *
 * Exports (SPEC audio contract):
 *   initAudio(volume?)   called once from game start; starts the ambient loop.
 *                        Idempotent: safe when menu.scn and arena.scn both call
 *                        it (the ES module state persists across
 *                        director_load_scene inside the game.breach package VM).
 *   play(name, volume=1) one-shot SFX by logical name. Cheap: table lookup,
 *                        O(active) prune, one audio_play call. Unknown names,
 *                        muted state, missing backend and audio_play() == 0 all
 *                        fail silently by returning 0.  play('ambient') starts
 *                        / keeps the ambient loop and returns its voice.
 *   setMuted(on)         stops every voice owned here (SFX + ambient) and makes
 *                        play() return 0. Unmuting restarts ambient if
 *                        initAudio() had been called and stopAll() had not.
 *   isMuted()            current mute flag.
 *   stopAll()            stops SFX + ambient immediately; ambient stays off
 *                        until the next initAudio() (or play('ambient')).
 *
 * Extra diagnostics (not part of the contract, safe to ignore):
 *   AUDIO_NAMES          frozen list of the 23 logical names (22 SFX + ambient)
 *   audioDebug()         snapshot of backend/flags/active voice count
 *
 * Buses: one-shot SFX -> "sfx"; ambient loop -> "music" (so it can be balanced
 * separately with audio_bus_volume('music', ...)). One-shots are not muted via
 * the engine master; setMuted() only governs the voices this helper starts.
 *
 * Voice budget: the engine pool has 64 voices. Ambient takes 1, this helper
 * tracks at most MAX_ACTIVE SFX, each logical name has a small concurrency cap
 * (oldest same-name voice is stopped first), and when the global cap is reached
 * the oldest non-protected cue is recycled. Long stings (boss_roar, boss_phase,
 * wave_start, wave_clear, victory, gameover, slam) are never evicted by spam,
 * so rapid `rifle`/`hit`/`kill` bursts can never starve them or exhaust the pool.
 *
 * Path: audio_play() resolves VFS paths relative to the scene directory, which
 * is the VFS root for games/breach/*.scn. Verified path is
 * "assets/audio/<name>.wav" (no leading slash) on build-win-release player.
 */
const AUDIO_PREFIX = 'assets/audio/';

export const AUDIO_NAMES = Object.freeze([
  'rifle', 'scatter', 'empty', 'reload', 'reload_done',
  'hit', 'headshot', 'kill', 'hurt', 'shield_break',
  'dash', 'pickup', 'enemy_shoot', 'slam',
  'boss_roar', 'boss_phase', 'wave_start', 'wave_clear', 'victory', 'gameover',
  'menu_move', 'menu_confirm', 'ambient',
]);

const SFX_BUS = 'sfx';
const MUSIC_BUS = 'music';
const DEFAULT_AMBIENT_VOLUME = 0.5;
// Master headroom trim applied to every one-shot inside play().  game.js stacks
// up to ~5-6 voices at once (rifle + hit + kill + enemy_shoot + slam ...); the
// files are already mastered to -2..-3 dBFS, and this extra -1.4 dB keeps the
// summed mix out of the engine's 0 dBFS output clamp (verified with a bot run
// on arena.scn and MAQUE_AUDIO_CAPTURE).  Ambient is not trimmed; it is balanced
// by DEFAULT_AMBIENT_VOLUME instead.
const SFX_TRIM = 0.85;
const MAX_ACTIVE = 40; // SFX only; engine pool is 64 (1 used by ambient)

// Per-name concurrency caps (voices actually playing of that name).
const CAPS = {
  rifle: 4, scatter: 3, empty: 2, reload: 1, reload_done: 1,
  hit: 5, headshot: 2, kill: 3, hurt: 2, shield_break: 2,
  dash: 2, pickup: 2, enemy_shoot: 4, slam: 2,
  boss_roar: 1, boss_phase: 1, wave_start: 1, wave_clear: 1, victory: 1, gameover: 1,
  menu_move: 2, menu_confirm: 2,
};

// Long / important cues that spam must never evict.
const PROTECTED = {
  slam: 1, boss_roar: 1, boss_phase: 1, wave_start: 1, wave_clear: 1, victory: 1, gameover: 1,
};

// Precomputed VFS paths (avoids string building per shot).
const PATHS = Object.create(null);
for (let i = 0; i < AUDIO_NAMES.length; i++) {
  const n = AUDIO_NAMES[i];
  PATHS[n] = AUDIO_PREFIX + n + '.wav';
}

const HAS_PLAY = typeof audio_play === 'function';
const HAS_STOP = typeof audio_stop === 'function';
const HAS_STATE = typeof audio_state === 'function';
const HAS_ENABLED = typeof audio_enabled === 'function';
const HAS_AUDIO = HAS_PLAY && HAS_STOP && HAS_STATE;

// ---- module state (persists across scene loads in the package's single VM) ----
let _muted = false;
let _inited = false;
let _ambientWanted = false;
let _ambientVoice = 0;
let _ambientVolume = DEFAULT_AMBIENT_VOLUME;
const _vh = []; // active SFX voice handles, oldest first
const _vn = []; // matching logical names

function _stopHandle(h) {
  try {
    if (HAS_STOP) audio_stop(h);
  } catch (e) { /* audio backend went away: ignore */ }
}

function _stopAmbient() {
  if (_ambientVoice > 0) {
    _stopHandle(_ambientVoice);
    _ambientVoice = 0;
  }
}

function _stopSfx() {
  for (let i = 0; i < _vh.length; i++) _stopHandle(_vh[i]);
  _vh.length = 0;
  _vn.length = 0;
}

// Drop voices that finished on their own (audio_state: 0 stopped / 1 playing / 2 paused).
function _prune() {
  let w = 0;
  for (let i = 0; i < _vh.length; i++) {
    let st = 0;
    try {
      st = audio_state(_vh[i]);
    } catch (e) {
      st = 0;
    }
    if (st === 1) {
      _vh[w] = _vh[i];
      _vn[w] = _vn[i];
      w++;
    }
  }
  _vh.length = w;
  _vn.length = w;
}

function _evictOldestSfx() {
  for (let i = 0; i < _vh.length; i++) {
    if (!PROTECTED[_vn[i]]) {
      _stopHandle(_vh[i]);
      _vh.splice(i, 1);
      _vn.splice(i, 1);
      return true;
    }
  }
  return false;
}

function _ambientAlive() {
  if (_ambientVoice <= 0) return false;
  let st = 0;
  try {
    st = audio_state(_ambientVoice);
  } catch (e) {
    st = 0;
  }
  return st === 1;
}

function _ensureAmbient() {
  if (!HAS_AUDIO || _muted) return 0;
  if (_ambientAlive()) return _ambientVoice;
  _ambientVoice = 0;
  let h = 0;
  try {
    h = audio_play(PATHS.ambient, _ambientVolume, 1, MUSIC_BUS);
  } catch (e) {
    h = 0;
  }
  if (h > 0) _ambientVoice = h;
  return _ambientVoice;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

/**
 * Start the ambient loop (idempotent). Call once from game start (and/or from
 * the menu). Optional volume overrides the ambient level (default 0.5).
 * Returns true when the ambient voice is running / requested.
 */
export function initAudio(volume) {
  _inited = true;
  _ambientWanted = true;
  if (volume !== undefined) {
    const v = +volume;
    if (v >= 0) _ambientVolume = v > 1 ? 1 : v;
  }
  return _ensureAmbient() > 0;
}

/**
 * Play a one-shot SFX by logical name. Returns the engine voice handle (>0)
 * or 0 when nothing was started (unknown name, muted, no audio instance,
 * zero volume, or pool full). Never throws.
 */
export function play(name, volume) {
  const path = PATHS[name];
  if (path === undefined) return 0; // unknown logical name: silent no-op

  if (name === 'ambient') {
    _inited = true;
    _ambientWanted = true;
    if (volume !== undefined) {
      const av = +volume;
      if (av > 0) _ambientVolume = av > 1 ? 1 : av;
    }
    return _ensureAmbient();
  }

  if (!HAS_AUDIO || _muted) return 0;

  let vol = volume === undefined ? 1 : +volume;
  if (!(vol > 0)) return 0; // 0 / negative / NaN
  if (vol > 1.5) vol = 1.5; // engine clamps at output; keep stacking sane
  vol *= SFX_TRIM;

  _prune();

  // Per-name cap: stop the oldest still-playing voice of this name.
  const cap = CAPS[name] || 4;
  let count = 0;
  for (let i = 0; i < _vn.length; i++) {
    if (_vn[i] === name) count++;
  }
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

  // Global cap: recycle the oldest non-protected cue, never a long stinger.
  if (_vh.length >= MAX_ACTIVE) {
    if (!_evictOldestSfx() && !PROTECTED[name]) return 0;
  }

  let h = 0;
  try {
    h = audio_play(path, vol, 0, SFX_BUS);
  } catch (e) {
    return 0;
  }
  if (!(h > 0)) return 0;
  _vh.push(h);
  _vn.push(name);
  return h;
}

/**
 * Mute / unmute everything started through this helper. Muting stops SFX tails
 * and the ambient loop immediately; unmuting restores ambient when initAudio()
 * had been called and stopAll() had not. Returns the new muted flag.
 */
export function setMuted(on) {
  const next = !!on;
  if (next === _muted) return _muted;
  _muted = next;
  if (next) {
    _stopSfx();
    _stopAmbient();
  } else if (_inited && _ambientWanted) {
    _ensureAmbient();
  }
  return _muted;
}

/** Current mute flag. */
export function isMuted() {
  return _muted;
}

/**
 * Stop every voice owned here (SFX + ambient). Ambient stays off until the
 * next initAudio() / play('ambient'); one-shots can still be played afterwards.
 */
export function stopAll() {
  _stopSfx();
  _stopAmbient();
  _ambientWanted = false;
}

/** Diagnostic snapshot for the preview scene / reports (not part of the contract). */
export function audioDebug() {
  let enabled = 0;
  if (HAS_ENABLED) {
    try {
      enabled = audio_enabled();
    } catch (e) {
      enabled = 0;
    }
  }
  let ambState = -1;
  if (_ambientVoice > 0) {
    try {
      ambState = audio_state(_ambientVoice);
    } catch (e) {
      ambState = -1;
    }
  }
  // Report voices that are actually still playing (stale handles are pruned on
  // the next play(), so don't count finished slots here).
  let live = 0;
  const liveNames = [];
  for (let i = 0; i < _vh.length; i++) {
    let st = 0;
    try {
      st = audio_state(_vh[i]);
    } catch (e) {
      st = 0;
    }
    if (st === 1) {
      live++;
      liveNames.push(_vn[i]);
    }
  }
  return {
    api: HAS_AUDIO,
    enabled: enabled,
    muted: _muted,
    inited: _inited,
    ambientWanted: _ambientWanted,
    ambientVoice: _ambientVoice,
    ambientState: ambState,
    ambientVolume: _ambientVolume,
    activeSfx: live,
    activeNames: liveNames,
  };
}
