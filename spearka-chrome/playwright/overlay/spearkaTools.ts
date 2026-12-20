/**
 * SPEARKA: tools for the whole of the user's Chrome, answered by SPEARKA
 * Chrome through the extension APIs (see the extension's spearkaCommands.ts).
 */

import * as z from 'zod';
import { defineTabTool } from './tool';
import { elementSchema } from './snapshot';

import type { Tab } from './tab';

async function spearka(tab: Tab, method: string, params: object): Promise<any> {
  const page = tab.page as any;
  const impl = page._connection?.toImpl?.(page);
  const session = impl?.delegate?._mainFrameSession?._client;
  if (!session)
    throw new Error('This tool is only available through SPEARKA Chrome');
  return await session.send(method, params);
}

function command(name: string, title: string, description: string, method: string, inputSchema: z.ZodObject<any>, readOnly: boolean) {
  return defineTabTool({
    capability: 'core',
    schema: { name, title, description, inputSchema, type: readOnly ? 'readOnly' : 'action' },
    handle: async (tab, params, response) => {
      const result = await spearka(tab, method, params);
      response.addTextResult(JSON.stringify(result, null, 1));
    },
  });
}

const history = defineTabTool({
  capability: 'core',
  schema: {
    name: 'browser_history',
    title: 'Browser history',
    description: "Read the user's Chrome browsing history, most recent first, and open chrome://history in a new tab for the user to see. Use it for any question about the history: chrome:// pages cannot be navigated or snapshotted.",
    inputSchema: z.object({
      query: z.string().optional().describe('Text to find in titles and URLs; omit for the latest entries'),
      maxResults: z.number().optional().describe('Entries to return, 1 to 100; 25 when omitted'),
    }),
    type: 'readOnly',
  },
  handle: async (tab, params, response) => {
    const { entries } = await spearka(tab, 'SPEARKA.history', params);
    const lines = entries.map((entry: any, i: number) => `${i + 1}. ${entry.visited}  ${entry.title || '(untitled)'}  ${entry.url}`);
    response.addTextResult(lines.length ? lines.join('\n') : 'No matching history entry.');
  },
});

const tabs = command('browser_chrome_tabs', 'Chrome tabs',
    "All the tabs and windows of the user's Chrome, not only the ones SPEARKA drives. action: list (every tab with its id), open (url: http, https or chrome://...), close (tabIds), activate (first of tabIds), group (tabIds, optional title).",
    'SPEARKA.tabs', z.object({
      action: z.string().optional().describe('list (default), open, close, activate or group'),
      url: z.string().optional().describe('For open'),
      tabIds: z.array(z.number()).optional().describe('Tab ids from list, for close, activate and group'),
      title: z.string().optional().describe('Group title, for group'),
    }), false);

const bookmarks = command('browser_bookmarks', 'Chrome bookmarks',
    "The user's Chrome bookmarks. action: list (whole tree with ids and folders), search (query), create (title, url, optional parentId of a folder), remove (id of a bookmark or a folder, with its content).",
    'SPEARKA.bookmarks', z.object({
      action: z.string().optional().describe('list (default), search, create or remove'),
      query: z.string().optional(),
      title: z.string().optional(),
      url: z.string().optional(),
      parentId: z.string().optional(),
      id: z.string().optional(),
    }), false);

const downloads = command('browser_downloads', 'Chrome downloads',
    "The user's Chrome downloads, most recent first, with file, source URL and state.",
    'SPEARKA.downloads', z.object({
      query: z.string().optional().describe('Text to find in file names and URLs'),
      maxResults: z.number().optional().describe('1 to 100; 25 when omitted'),
    }), true);

const clearData = command('browser_clear_data', 'Clear browsing data',
    "Delete Chrome browsing data. types: any of history, cache, cookies, downloads, formData, localStorage, indexedDB, serviceWorkers. sinceMinutes: only the last N minutes; 0 or omitted for all time. Irreversible: only on the user's explicit request.",
    'SPEARKA.clearData', z.object({
      types: z.array(z.string()).describe('Data types to delete'),
      sinceMinutes: z.number().optional(),
    }), false);

const siteSettings = command('browser_site_settings', 'Site permissions',
    "Read or change a site's permission in Chrome. action: get or set. setting: camera, microphone, notifications, popups, javascript, location, images, cookies or automaticDownloads. url: the site (http or https). value, for set: allow, block, ask or session_only.",
    'SPEARKA.siteSettings', z.object({
      action: z.string(),
      setting: z.string(),
      url: z.string(),
      value: z.string().optional(),
    }), false);

const privacy = command('browser_privacy', 'Privacy settings',
    "Chrome's privacy settings open to extensions. action: list (all, with current values), get (key) or set (key, value true or false). Keys: network.networkPredictionEnabled, services.alternateErrorPagesEnabled, services.autofillAddressEnabled, services.autofillCreditCardEnabled, services.passwordSavingEnabled, services.safeBrowsingEnabled, services.safeBrowsingExtendedReportingEnabled, services.searchSuggestEnabled, services.spellingServiceEnabled, services.translationServiceEnabled, websites.doNotTrackEnabled, websites.hyperlinkAuditingEnabled, websites.referrersEnabled, websites.thirdPartyCookiesAllowed.",
    'SPEARKA.privacy', z.object({
      action: z.string().optional().describe('list (default), get or set'),
      key: z.string().optional(),
      value: z.boolean().optional(),
    }), false);

// Models keep asking for this tool: without it they wander with keys and
// blind clicks to reach an element below the fold.
const scrollTo = defineTabTool({
  capability: 'core',
  schema: {
    name: 'browser_scroll_to',
    title: 'Scroll to element',
    description: 'Scroll the page, or the panel holding the element, until the element is in view.',
    inputSchema: elementSchema,
    type: 'readOnly',
  },
  handle: async (tab, params, response) => {
    response.setIncludeSnapshot();

    const { locator } = await tab.targetLocator(params);
    await locator.scrollIntoViewIfNeeded(tab.actionTimeoutOptions);
  },
});

export default [scrollTo, history, tabs, bookmarks, downloads, clearData, siteSettings, privacy];
