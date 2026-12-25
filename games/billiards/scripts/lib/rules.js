/* 8 球规则判定（纯函数，无引擎依赖；可被 Node 单测直接验证）。
 * 简化约定见 HELP / README：
 *   · 开球杆不定花色、打进 8 号只重摆不判负；
 *   · 开放球台首次合法进球定花色（同时进两组取多者，相同取 potted 中靠前者）；
 *   · 犯规后换对手；白球落袋重摆（无自由球摆位）；
 *   · 清完本组后合法打进 8 号胜；提前打进 8 号或打 8 号时犯规判负。
 */
import { RULES } from '../gen/config.js';
import { groupOf, otherGroup } from './geom.js';

/**
 * inp: {
 *   shooter, groupsBefore:[g0,g1], openBefore, onEightBefore, remainingBefore:[r0,r1],
 *   wasBreak, firstContact (-1 = 未碰到球), railAfter, scratch, potted:[目标球号...]
 * }
 * 返回：foul/reasonKey/reasonText、gameover、assignedGroup、groupsAfter、openAfter、
 *       keep、nextTurn、respotEight、respawnCue、pottedNon8、pottedAll。
 */
export function resolveShotRules(inp) {
  const shooter = inp.shooter, other = 1 - shooter;
  const pottedAll = (inp.potted || []).slice();
  const pottedNon8 = pottedAll.filter((n) => n !== RULES.eight);
  const eightPotted = pottedAll.indexOf(RULES.eight) >= 0;
  const groupsBefore = [inp.groupsBefore[0], inp.groupsBefore[1]];
  const openBefore = !!inp.openBefore;
  const wasBreak = !!inp.wasBreak;
  const scratch = !!inp.scratch;
  const onlyEight = !!inp.onlyEightBefore;   // 开放球台但只剩 8 号（开球清光 14 颗的极端情况）
  const base = {
    shooter, pottedAll, pottedNon8, eightPotted, eightOnBreak: false, groupsAfter: groupsBefore.slice(),
    openAfter: openBefore, assignedGroup: null, keep: false, nextTurn: null,
    respotEight: false, respawnCue: false, gameover: null,
  };

  // ---- 1. 犯规判定 ----
  let foul = false, reasonKey = 'none', reasonText = '';
  if (scratch) {
    foul = true; reasonKey = 'scratch'; reasonText = '白球落袋';
  } else if (inp.firstContact < 0) {
    foul = true; reasonKey = 'no_contact'; reasonText = '空杆';
  } else {
    let legal = true, contactKey = '';
    if (wasBreak) {
      legal = true;
    } else {
      const g = groupsBefore[shooter];
      if (g) {
        if (inp.remainingBefore[shooter] === 0) {
          legal = inp.firstContact === RULES.eight;
          if (!legal) contactKey = inp.firstContact === RULES.eight ? 'first_eight' : 'first_wrong';
        } else {
          legal = groupOf(inp.firstContact) === g;
          if (!legal) contactKey = inp.firstContact === RULES.eight ? 'first_eight' : 'first_wrong';
        }
      } else if (onlyEight) {
        legal = inp.firstContact === RULES.eight;
        if (!legal) contactKey = 'first_wrong';
      } else {
        legal = inp.firstContact !== RULES.eight;
        if (!legal) contactKey = 'first_eight';
      }
    }
    if (!legal) {
      foul = true; reasonKey = contactKey;
      reasonText = contactKey === 'first_eight' ? '先碰 8 号球' : '先碰非目标球';
    } else if (pottedAll.length === 0 && !inp.railAfter) {
      foul = true; reasonKey = 'no_rail'; reasonText = '碰球后无球碰库';
    }
  }

  // ---- 2. 非开球杆打进 8 号：直接结束 ----
  if (eightPotted && !wasBreak) {
    let winner, rkey, rtext;
    if (!foul && (inp.onEightBefore || onlyEight)) {
      winner = shooter; rkey = 'eight_legal'; rtext = onlyEight && !inp.onEightBefore ? '台面只剩 8 号球 · 合法打进' : '清台后合法打进 8 号球';
    } else if (foul) {
      winner = other; rkey = 'eight_foul'; rtext = '打 8 号球时犯规（' + reasonText + '）';
    } else {
      winner = other; rkey = 'eight_early'; rtext = '提前打进 8 号球';
    }
    return Object.assign(base, {
      foul: foul, reasonKey: reasonKey, reasonText: reasonText,
      gameover: { winner: winner, reasonKey: rkey, reasonText: rtext },
      respawnCue: false, eightOnBreak: false,
    });
  }

  // ---- 3. 开放球台首次合法进球定花色（开球杆不定）----
  let groupsAfter = groupsBefore.slice();
  let openAfter = openBefore;
  let assignedGroup = null;
  if (openBefore && !wasBreak && !foul && pottedNon8.length > 0) {
    let ns = 0, nt = 0;
    for (const n of pottedNon8) {
      if (groupOf(n) === 'solid') ++ns; else if (groupOf(n) === 'stripe') ++nt;
    }
    const chosen = ns > nt ? 'solid' : (nt > ns ? 'stripe' : groupOf(pottedNon8[0]));
    if (chosen) {
      assignedGroup = chosen;
      groupsAfter[shooter] = chosen;
      groupsAfter[other] = otherGroup(chosen);
      openAfter = false;
    }
  }

  // ---- 4. 续杆 / 换人 ----
  let keep = false;
  if (wasBreak) keep = !foul && (pottedNon8.length > 0 || eightPotted);
  else if (!foul) {
    const gNow = groupsAfter[shooter];
    keep = !!(gNow && pottedNon8.some((n) => groupOf(n) === gNow));
  }
  const respotEight = eightPotted && wasBreak;
  const nextTurn = (foul || !keep) ? other : shooter;

  return Object.assign(base, {
    foul: foul, reasonKey: reasonKey, reasonText: reasonText,
    groupsAfter: groupsAfter, openAfter: openAfter, assignedGroup: assignedGroup,
    keep: keep, nextTurn: nextTurn, respotEight: respotEight, respawnCue: scratch,
    eightOnBreak: respotEight,
  });
}
