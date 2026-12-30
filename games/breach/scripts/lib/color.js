/* sRGB → linear. PBR 材质吃线性颜色；HUD 标签/精灵吃直接 sRGB 0..1。 */
export function srgb(c) {
  return c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4);
}
export function srgb3(a) { return [srgb(a[0]), srgb(a[1]), srgb(a[2])]; }
export function hex3(hex) {
  const v = parseInt(hex.slice(1), 16);
  return srgb3([((v >> 16) & 255) / 255, ((v >> 8) & 255) / 255, (v & 255) / 255]);
}
