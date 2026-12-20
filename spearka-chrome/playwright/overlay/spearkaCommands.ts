/**
 * SPEARKA: the browser-wide commands of SPEARKA Chrome. Chrome forbids the
 * debugger on chrome:// pages, so these go through the extension APIs.
 * Every argument is checked here, whatever the client sent.
 */

const SITE_SETTINGS = ['camera', 'microphone', 'notifications', 'popups', 'javascript', 'location', 'images', 'cookies', 'automaticDownloads'] as const;
const SITE_VALUES = ['allow', 'block', 'ask', 'session_only'];
const PRIVACY_KEYS = [
  'network.networkPredictionEnabled',
  'services.alternateErrorPagesEnabled',
  'services.autofillAddressEnabled',
  'services.autofillCreditCardEnabled',
  'services.passwordSavingEnabled',
  'services.safeBrowsingEnabled',
  'services.safeBrowsingExtendedReportingEnabled',
  'services.searchSuggestEnabled',
  'services.spellingServiceEnabled',
  'services.translationServiceEnabled',
  'websites.doNotTrackEnabled',
  'websites.hyperlinkAuditingEnabled',
  'websites.referrersEnabled',
  'websites.thirdPartyCookiesAllowed',
];
const CLEAR_TYPES = ['history', 'cache', 'cookies', 'downloads', 'formData', 'localStorage', 'indexedDB', 'serviceWorkers'];

function text(value: unknown, max = 2048): string {
  return typeof value === 'string' ? value.slice(0, max) : '';
}

function count(value: unknown, fallback: number, max: number): number {
  const n = Math.floor(Number(value));
  return Number.isFinite(n) && n > 0 ? Math.min(n, max) : fallback;
}

function oneOf<T extends string>(value: unknown, allowed: readonly T[], what: string, fallback?: T): T {
  if (value === undefined && fallback !== undefined)
    return fallback;
  if (typeof value !== 'string' || !allowed.includes(value as T))
    throw new Error(`${what} must be one of: ${allowed.join(', ')}`);
  return value as T;
}

function webUrl(value: unknown): string {
  const url = new URL(text(value));
  if (url.protocol !== 'http:' && url.protocol !== 'https:')
    throw new Error('url must be http or https');
  return url.href;
}

function openableUrl(value: unknown): string {
  const raw = text(value);
  if (/^chrome:\/\/[a-z-]+(\/[^\s]*)?$/.test(raw))
    return raw;
  return webUrl(raw);
}

function tabIds(value: unknown): number[] {
  const ids = Array.isArray(value) ? value.map(Number).filter(Number.isInteger) : [];
  if (!ids.length)
    throw new Error('tabIds must list at least one tab id from action list');
  return ids;
}

function local(time?: number): string {
  return time ? new Date(time).toLocaleString() : '';
}

async function history(params: any) {
  const query = text(params?.query, 200);
  const items = await chrome.history.search({ text: query, startTime: 0, maxResults: count(params?.maxResults, 25, 100) });
  await chrome.tabs.create({ url: 'chrome://history/' + (query ? '?q=' + encodeURIComponent(query) : ''), active: true });
  return { entries: items.map(item => ({ visited: local(item.lastVisitTime), title: item.title ?? '', url: item.url ?? '' })) };
}

async function tabs(params: any) {
  const action = oneOf(params?.action, ['list', 'open', 'close', 'activate', 'group'] as const, 'action', 'list');
  switch (action) {
    case 'list': {
      const all = await chrome.tabs.query({});
      return { tabs: all.map(tab => ({ id: tab.id, window: tab.windowId, active: tab.active, group: tab.groupId, title: tab.title ?? '', url: tab.url ?? '' })) };
    }
    case 'open': {
      const tab = await chrome.tabs.create({ url: openableUrl(params?.url), active: true });
      return { opened: { id: tab.id, url: tab.pendingUrl ?? tab.url ?? '' } };
    }
    case 'close': {
      const ids = tabIds(params?.tabIds);
      await chrome.tabs.remove(ids);
      return { closed: ids };
    }
    case 'activate': {
      const [id] = tabIds(params?.tabIds);
      const tab = await chrome.tabs.update(id, { active: true });
      if (tab?.windowId !== undefined)
        await chrome.windows.update(tab.windowId, { focused: true });
      return { activated: id };
    }
    case 'group': {
      const ids = tabIds(params?.tabIds);
      const groupId = await chrome.tabs.group({ tabIds: ids as [number, ...number[]] });
      if (params?.title)
        await chrome.tabGroups.update(groupId, { title: text(params.title, 100) });
      return { group: groupId, tabs: ids };
    }
  }
}

function flatten(nodes: chrome.bookmarks.BookmarkTreeNode[], path: string, out: any[]) {
  for (const node of nodes) {
    const here = node.title ? (path ? path + ' / ' + node.title : node.title) : path;
    if (node.url)
      out.push({ id: node.id, folder: path, title: node.title, url: node.url });
    else
      out.push({ id: node.id, folder: here, title: node.title, folderNode: true });
    if (node.children)
      flatten(node.children, here, out);
  }
  return out;
}

async function bookmarks(params: any) {
  const action = oneOf(params?.action, ['list', 'search', 'create', 'remove'] as const, 'action', 'list');
  switch (action) {
    case 'list':
      return { bookmarks: flatten(await chrome.bookmarks.getTree(), '', []).slice(0, 500) };
    case 'search':
      return { bookmarks: (await chrome.bookmarks.search(text(params?.query, 200))).slice(0, 100).map(b => ({ id: b.id, title: b.title, url: b.url ?? '' })) };
    case 'create': {
      const created = await chrome.bookmarks.create({ title: text(params?.title, 200), url: webUrl(params?.url), parentId: text(params?.parentId, 32) || undefined });
      return { created: { id: created.id, title: created.title, url: created.url } };
    }
    case 'remove': {
      const id = text(params?.id, 32);
      const [node] = await chrome.bookmarks.get(id);
      await chrome.bookmarks.removeTree(id);
      return { removed: { id, title: node.title, url: node.url ?? '(folder)' } };
    }
  }
}

async function downloads(params: any) {
  const items = await chrome.downloads.search({ query: text(params?.query, 200) ? [text(params.query, 200)] : undefined, orderBy: ['-startTime'], limit: count(params?.maxResults, 25, 100) });
  return { downloads: items.map(item => ({ started: new Date(item.startTime).toLocaleString(), file: item.filename, url: item.finalUrl || item.url, state: item.state, bytes: item.totalBytes })) };
}

async function clearData(params: any) {
  const types = Array.isArray(params?.types) ? params.types.map((t: unknown) => oneOf(t, CLEAR_TYPES, 'types entries')) : [];
  if (!types.length)
    throw new Error('types must list at least one of: ' + CLEAR_TYPES.join(', '));
  const minutes = Math.max(0, Math.floor(Number(params?.sinceMinutes) || 0));
  const since = minutes ? Date.now() - minutes * 60_000 : 0;
  await chrome.browsingData.remove({ since }, Object.fromEntries(types.map((t: string) => [t, true])));
  return { cleared: types, since: since ? new Date(since).toLocaleString() : 'the beginning' };
}

async function siteSettings(params: any) {
  const action = oneOf(params?.action, ['get', 'set'] as const, 'action');
  const setting = oneOf(params?.setting, SITE_SETTINGS, 'setting');
  const url = new URL(webUrl(params?.url));
  const api = (chrome.contentSettings as any)[setting];
  if (action === 'get') {
    const { setting: value } = await api.get({ primaryUrl: url.href });
    return { site: url.origin, setting, value };
  }
  const value = oneOf(params?.value, SITE_VALUES, 'value');
  await api.set({ primaryPattern: `${url.protocol}//${url.hostname}/*`, setting: value });
  return { site: url.origin, setting, value };
}

async function privacy(params: any) {
  const action = oneOf(params?.action, ['list', 'get', 'set'] as const, 'action', 'list');
  const read = async (key: string) => {
    const [group, name] = key.split('.');
    const { value, levelOfControl } = await (chrome.privacy as any)[group][name].get({});
    return { key, value, control: levelOfControl };
  };
  if (action === 'list')
    return { settings: await Promise.all(PRIVACY_KEYS.map(key => read(key).catch(() => ({ key, value: 'unavailable' })))) };
  const key = oneOf(params?.key, PRIVACY_KEYS, 'key');
  if (action === 'set') {
    if (typeof params?.value !== 'boolean')
      throw new Error('value must be true or false');
    const [group, name] = key.split('.');
    await (chrome.privacy as any)[group][name].set({ value: params.value });
  }
  return await read(key);
}

const COMMANDS: Record<string, (params: any) => Promise<unknown>> = {
  'SPEARKA.history': history,
  'SPEARKA.tabs': tabs,
  'SPEARKA.bookmarks': bookmarks,
  'SPEARKA.downloads': downloads,
  'SPEARKA.clearData': clearData,
  'SPEARKA.siteSettings': siteSettings,
  'SPEARKA.privacy': privacy,
};

export function isSpearkaCommand(method: string): boolean {
  return Object.prototype.hasOwnProperty.call(COMMANDS, method);
}

export async function runSpearkaCommand(method: string, params: any): Promise<unknown> {
  return await COMMANDS[method](params ?? {});
}
