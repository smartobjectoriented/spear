/**
 * SPEAR: a visible cursor in the user's tab, moved to each element SPEAR
 * acts on, then a pause, so that the user can follow every step.
 * SPEAR_BROWSER_STEP_MS sets the pause; 0 turns the cursor off.
 */

import type * as playwright from '../../..';

const STEP_MS = Math.max(0, Number(process.env.SPEAR_BROWSER_STEP_MS ?? 2000) || 0);

// Built with DOM calls only: pages enforcing Trusted Types refuse innerHTML.
function drawCursor({ x, y, moveMs }: { x: number, y: number, moveMs: number }) {
  const id = '__spear_cursor';
  let cursor = document.getElementById(id);
  if (!cursor) {
    const ns = 'http://www.w3.org/2000/svg';
    cursor = document.createElement('div');
    cursor.id = id;
    cursor.style.cssText = 'position:fixed;left:0;top:0;width:28px;height:28px;z-index:2147483647;' +
      'pointer-events:none;transform:translate(-40px,-40px);filter:drop-shadow(0 1px 2px rgba(0,0,0,.5))';
    const svg = document.createElementNS(ns, 'svg');
    svg.setAttribute('width', '28');
    svg.setAttribute('height', '28');
    svg.setAttribute('viewBox', '0 0 24 24');
    const path = document.createElementNS(ns, 'path');
    path.setAttribute('d', 'M3 2l7 19 2.5-7.5L20 11z');
    path.setAttribute('fill', '#e8462e');
    path.setAttribute('stroke', 'white');
    path.setAttribute('stroke-width', '1.5');
    svg.appendChild(path);
    cursor.appendChild(svg);
    document.documentElement.appendChild(cursor);
    // Lay out the start position first, or the first move would jump.
    cursor.getBoundingClientRect();
  }
  cursor.style.transition = `transform ${moveMs}ms ease-in-out`;
  cursor.style.transform = `translate(${x - 3}px, ${y - 2}px)`;
}

export async function spearPointAt(page: playwright.Page, x: number, y: number): Promise<void> {
  if (!STEP_MS)
    return;
  const moveMs = Math.min(450, STEP_MS / 2);
  await page.evaluate(drawCursor, { x, y, moveMs }).catch(() => {});
  await new Promise(f => setTimeout(f, STEP_MS));
}

export async function spearPoint(page: playwright.Page, locator: playwright.Locator): Promise<void> {
  if (!STEP_MS)
    return;
  await locator.scrollIntoViewIfNeeded({ timeout: 3000 }).catch(() => {});
  const box = await locator.boundingBox({ timeout: 3000 }).catch(() => null);
  if (box)
    await spearPointAt(page, box.x + box.width / 2, box.y + box.height / 2);
}

export async function spearPause(): Promise<void> {
  if (STEP_MS)
    await new Promise(f => setTimeout(f, STEP_MS));
}
