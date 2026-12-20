/**
 * SPEARKA: a green glowing frame around the page of each tab SPEARKA controls,
 * shown while its debugger is attached, so that the user sees at a glance
 * which window SPEARKA is working in.
 */

const framed = new Set<number>();

// Built with DOM calls only: pages enforcing Trusted Types refuse innerHTML.
function drawFrame(shown: boolean) {
  const id = '__spearka_frame';
  let frame = document.getElementById(id);

  if (!shown) {
    frame?.remove();
    return;
  }

  if (frame)
    return;

  frame = document.createElement('div');
  frame.id = id;
  frame.style.cssText = 'position:fixed;inset:0;z-index:2147483646;pointer-events:none;' +
    'border:3px solid #1e9e4a;border-image:linear-gradient(135deg,#2ecc71,#1e9e4a 40%,#0b6b2f 70%,#2ecc71) 1;' +
    'box-shadow:inset 0 0 18px 4px rgba(46,204,113,.45),inset 0 0 48px 12px rgba(30,158,74,.18)';
  document.documentElement.appendChild(frame);
}

async function paint(tabId: number, shown: boolean): Promise<void> {
  // Chrome's own pages and other extensions' pages refuse scripts.
  await chrome.scripting.executeScript({ target: { tabId }, func: drawFrame, args: [shown] })
      .catch(() => {});
}

export function showSpearkaFrame(tabId: number, shown: boolean): void {
  if (shown)
    framed.add(tabId);
  else
    framed.delete(tabId);
  void paint(tabId, shown);
}

// A new document starts without the frame: draw it again once it loads.
chrome.tabs.onUpdated.addListener((tabId, changeInfo) => {
  if (changeInfo.status === 'complete' && framed.has(tabId))
    void paint(tabId, true);
});

chrome.tabs.onRemoved.addListener(tabId => framed.delete(tabId));
