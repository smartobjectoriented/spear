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
    cursor.style.cssText = 'position:fixed;left:0;top:0;display:flex;align-items:flex-start;' +
      'z-index:2147483647;pointer-events:none;transform:translate(-80px,-40px);' +
      'filter:drop-shadow(0 1px 2px rgba(0,0,0,.5))';
    const svg = document.createElementNS(ns, 'svg');
    svg.setAttribute('width', '28');
    svg.setAttribute('height', '28');
    svg.setAttribute('viewBox', '0 0 24 24');
    const path = document.createElementNS(ns, 'path');
    path.setAttribute('d', 'M3 2l7 19 2.5-7.5L20 11z');
    path.setAttribute('fill', '#1e9e4a');
    path.setAttribute('stroke', 'white');
    path.setAttribute('stroke-width', '1.5');
    svg.appendChild(path);
    cursor.appendChild(svg);
    const label = document.createElement('span');
    label.textContent = 'SPEAR';
    label.style.cssText = 'margin:18px 0 0 -6px;padding:1px 6px;border-radius:4px;background:#1e9e4a;' +
      'color:white;font:600 11px/16px system-ui,sans-serif;letter-spacing:.04em';
    cursor.appendChild(label);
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

const POINTED = new Set(['click', 'dblclick', 'hover', 'fill', 'pressSequentially', 'press',
  'selectOption', 'check', 'uncheck', 'setChecked', 'dragTo', 'setInputFiles']);

// The cursor goes to an element only when SPEAR acts on it: a snapshot or a
// check of an element moves nothing.
export function spearPointing(page: playwright.Page, locator: playwright.Locator): playwright.Locator {
  if (!STEP_MS)
    return locator;
  return new Proxy(locator, {
    get(target, property, receiver) {
      const value = Reflect.get(target, property, receiver);
      if (typeof property !== 'string' || !POINTED.has(property) || typeof value !== 'function')
        return value;
      return async (...args: unknown[]) => {
        await spearPoint(page, target);
        return await value.apply(target, args);
      };
    },
  });
}
