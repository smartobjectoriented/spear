// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
//
// SPEARKA's panel: one spearka-chat session per window, in the container of the
// project the window is open on.

'use strict';

const crypto = require('crypto');
const fs = require('fs');
const os = require('os');
const path = require('path');
const vscode = require('vscode');
const { Editor } = require('./editor');
const { setting } = require('./settings');
const { Session, firstConversation, newName } = require('./session');

const MODES = {
	safe: ['Read only', 'nothing is changed, no network'],
	ask: ['Ask', 'each change and each command waits for you'],
	auto: ['Automatic', 'changes and commands run without asking, on this machine too']
};

// The texts of the diffs: a change outlives the file's later states.

class Texts
{
	constructor()
	{
		this.byId = new Map();
	}

	add(text)
	{
		const id = crypto.randomUUID();

		this.byId.set(id, text || '');
		if (this.byId.size > 400)
			this.byId.delete(this.byId.keys().next().value);

		return id;
	}

	uri(id, file)
	{
		return vscode.Uri.from(
			{ scheme: 'spearka', authority: id, path: path.posix.resolve('/', file) });
	}

	provideTextDocumentContent(uri)
	{
		return this.byId.get(uri.authority) || '';
	}
}

class Chat
{
	constructor(context)
	{
		this.context = context;
		this.log = vscode.window.createOutputChannel('SPEARKA');
		this.texts = new Texts();
		this.session = null;
		this.view = null;
		this.starting = null;
		this.editor = new Editor(vscode, this);
		this.approvals = new Map();

		// What the panel shows, kept here so that a hidden panel misses nothing.

		this.events = [];
		this.conversation = firstConversation(context.workspaceState.get('conversation'),
						      context.workspaceState.get('used'));
		this.mode = null;
	}

	// ── the session ──────────────────────────────────────────────────────

	folder()
	{
		const editor = vscode.window.activeTextEditor;
		const own = editor && vscode.workspace.getWorkspaceFolder(editor.document.uri);
		const folder = own || (vscode.workspace.workspaceFolders || [])[0];

		return folder && folder.uri.scheme === 'file' ? folder.uri.fsPath : null;
	}

	command()
	{
		const set = setting(vscode, 'command');
		const data =
			process.env.XDG_DATA_HOME || path.join(os.homedir(), '.local', 'share');
		const command = set || path.join(data, 'spearka', 'chat-wrapper');

		return fs.existsSync(command) ? command : null;
	}

	start()
	{
		const folder = this.folder();
		const command = this.command();

		if (this.session || this.starting)
			return;

		this.events = [];
		this.post({ type: 'reset' });

		if (!folder) {
			this.add({
				type: 'down',
				text: 'Open the folder of a project to talk to SPEARKA.'
			});

			return;
		}

		if (!command) {
			this.add({
				type: 'down',
				text: 'SPEARKA is not set up for VS Code on this machine: run `spearka --vscode` in the project, then reload the window.'
			});

			return;
		}

		this.mode = this.mode ||
			    setting(vscode, 'permissions') || 'ask';

		const args = ['--' + this.mode];

		if (this.conversation)
			args.push('--session', this.conversation);
		this.log.appendLine(`── ${command} ${args.join(' ')} (${folder})`);
		this.add({ type: 'starting', text: 'Starting…' });

		const session = new Session(command, args, folder);

		this.session = session;
		this.held = false;
		this.opened = false;
		this.offered = false;
		session.on('log', (line) => this.log.appendLine(line));
		session.on('progress', (line) => this.add({ type: 'starting', text: line }));
		session.on('event', (event) => this.receive(event));
		session.on('exit', ({ code, reason }) => {
			this.log.appendLine(`── ended (${code})`);
			if (this.session !== session)
				return;

			this.session = null;
			this.editor.running.forEach((control) => control.abort());
			this.setBusy(false);
			if (this.starting)
				return;

			let text = 'SPEARKA did not start.\n' + reason;

			if (this.held)
				text = 'This conversation is open in another SPEARKA session, in a terminal or another window.';
			else if (session.open)
				text = 'The session has ended.';

			this.add({ type: 'down', held: this.held, text });
		});
	}

	async restart(change = {})
	{
		if (this.starting)
			return this.starting;

		Object.assign(this, change);
		this.starting = (async () => {
			const session = this.session;

			if (session) {
				this.add({ type: 'starting', text: 'Closing the session…' });
				await session.stop();
			}
			this.session = null;
		})();
		await this.starting;
		this.starting = null;
		this.start();
	}

	stop()
	{
		return this.session ? this.session.stop() : Promise.resolve();
	}

	send(request)
	{
		if (this.session && this.session.send(request))
			return true;

		vscode.window.showWarningMessage('SPEARKA is not running.', 'Start')
			.then((pick) => pick && this.start());

		return false;
	}

	setBusy(busy)
	{
		vscode.commands.executeCommand('setContext', 'spearka.busy', busy);
	}

	receive(event)
	{
		switch (event.type) {
		case 'session':
			this.mode = event.mode;
			this.remember(event.conversation);

			// An older spearka-chat does not know the request.

			if (event.editor && !this.offered) {
				this.offered = true;
				this.session.send({ type: 'editor' });
			}

			// A conversation opened again, emptied or switched to starts afresh.

			// What was typed while it started is still to be answered.

			if (event.history) {
				const typed = this.events.filter((shown) => shown.type === 'user');
				const early = this.opened ? [] : typed;

				this.opened = true;
				this.events = [];
				this.post({ type: 'reset' });
				this.add(event);
				early.forEach((message) => this.add(message));

				return;
			}
			break;
		case 'state':
			this.setBusy(event.state === 'busy');
			if (event.state === 'busy')
				this.used();
			break;
		case 'assistant':
			this.used();
			break;
		case 'change':
			event = this.change(event);
			break;
		case 'ask':
			if (event.change)
				event = {...event, change: this.change(event.change) };
			this.attention(event);
			break;
		case 'editor':
			this.act(event);

			return;
		case 'editor_done':
			if (!event.answered)
				this.editor.cancel(event.id);

			return;
		case 'conversations':
			if (this.listed)
				this.listed(event.items);

			return;
		case 'error':
			this.log.appendLine(`${event.code}: ${event.text}`);
			if (event.code === 'conversation_held') {
				this.held = true;

				return;
			}
			break;
		case 'end':
			return;
		}
		this.add(event);
	}

	remember(name)
	{
		// One picked in the list is in use, however old its last turn.

		if (this.opened && name !== this.conversation)
			this.used();
		this.conversation = name;
		this.context.workspaceState.update('conversation', name || '');
	}

	used()
	{
		this.context.workspaceState.update('used', Date.now());
	}

	// The panel gets the lines that changed; the whole texts stay here.

	change(event)
	{
		const { path: file, before, after } = event;

		return {
			type: 'change',
			path: file,
			name: this.relative(file),
			created: before === null && after !== null,
			deleted: event.exists === false,
			text: before !== null || after !== null,
			before: this.texts.add(before),
			after: this.texts.add(after),
			diff: diffLines(before || '', after || '')
		};
	}

	relative(file)
	{
		const folder = this.folder();

		return folder && file.startsWith(folder + path.sep) ? path.relative(folder, file)
								    : file;
	}

	async act(event)
	{
		const session = this.session;
		const result = await this.editor.act(event);

		if (session)
			session.send({ type: 'editor_result', id: event.id, ...result });
	}

	// A question of this side, answered in the panel like the session's own.

	approve(prompt, signal)
	{
		const id = crypto.randomUUID();

		if (signal.aborted)
			return Promise.resolve(false);

		return new Promise((resolve) => {
			const event = { type: 'ask', id, kind: 'confirm', prompt };
			const close = (approved, answered) => {
				this.approvals.delete(id);
				signal.removeEventListener('abort', interrupted);
				this.add({ type: 'asked', id, answered });
				resolve(approved);
			};
			const interrupted = () => close(false, false);

			signal.addEventListener('abort', interrupted);
			this.approvals.set(id, (approved) => close(approved, true));
			this.attention(event);
			this.add(event);
		});
	}

	attention(event)
	{
		if (this.view && this.view.visible)
			return;

		vscode.window.showInformationMessage('SPEARKA: ' + event.prompt, 'Answer')
			.then((pick) => pick && this.focus());
	}

	// ── the panel ────────────────────────────────────────────────────────

	focus()
	{
		return vscode.commands.executeCommand('spearka.chat.focus');
	}

	post(message)
	{
		if (this.view)
			this.view.webview.postMessage(message);
	}

	add(event)
	{
		// A status replaces the one before it: only the last is worth keeping.

		const last = this.events[this.events.length - 1];

		if (last && event.type === last.type &&
		    (event.type === 'status' || event.type === 'starting'))
			this.events.pop();
		this.events.push(event);
		this.post(event);
	}

	resolveWebviewView(view)
	{
		const media = vscode.Uri.joinPath(this.context.extensionUri, 'media');
		const nonce = crypto.randomBytes(16).toString('hex');
		const uri = (name) => view.webview.asWebviewUri(vscode.Uri.joinPath(media, name));

		this.view = view;
		view.webview.options = { enableScripts: true, localResourceRoots: [media] };
		view.webview.html = fs.readFileSync(path.join(media.fsPath, 'panel.html'), 'utf8')
					    .replaceAll('{csp}', view.webview.cspSource)
					    .replaceAll('{nonce}', nonce)
					    .replaceAll('{css}', uri('panel.css'))
					    .replaceAll('{markdown}', uri('markdown.js'))
					    .replaceAll('{js}', uri('panel.js'));
		view.webview.onDidReceiveMessage((message) => this.fromPanel(message));
		view.onDidDispose(() => {
			if (this.view === view)
				this.view = null;
		});
	}

	fromPanel(message)
	{
		switch (message.type) {
		case 'ready':
			this.post({ type: 'replay', events: this.events });
			this.editorChanged();
			if (!this.session)
				this.start();
			break;
		case 'message': {
			const text = message.text + (message.context ? this.contextNote() : '');

			if (this.send({ type: 'message', text }))
				this.add({ type: 'user', text: message.text });
			break;
		}
		case 'answer':
			if (this.approvals.has(message.id)) {
				this.approvals.get(message.id)(message.approved === true);
				break;
			}
			this.send({
				type: 'answer',
				id: message.id,
				approved: message.approved,
				text: message.text
			});
			break;
		case 'interrupt':
			this.interrupt();
			break;
		case 'diff':
			this.openDiff(message.change);
			break;
		case 'open':
			this.openFile(message.path, message.line);
			break;
		case 'link':
			if (/^https?:/.test(message.url))
				vscode.env.openExternal(vscode.Uri.parse(message.url));
			break;
		case 'command':
			if (['mode', 'conversations', 'newConversation', 'restart', 'showLog']
				    .includes(message.name))
				vscode.commands.executeCommand('spearka.' + message.name);
			break;
		}
	}

	interrupt()
	{
		if (this.session)
			this.session.send({ type: 'interrupt' });
	}

	// ── the editor ───────────────────────────────────────────────────────

	// Only where the user is: SPEARKA reads the file itself, as it is on disk.

	editorPlace()
	{
		const editor = vscode.window.activeTextEditor || this.lastEditor;

		if (!editor || editor.document.uri.scheme !== 'file' || editor.document.isClosed)
			return null;

		const { start, end, isEmpty } = editor.selection;
		const last = end.line > start.line && end.character === 0 ? end.line : end.line + 1;

		return {
			name: this.relative(editor.document.uri.fsPath),
			dirty: editor.document.isDirty,
			lines: isEmpty ? null : [start.line + 1, last]
		};
	}

	editorChanged()
	{
		const editor = vscode.window.activeTextEditor;

		if (editor && editor.document.uri.scheme === 'file')
			this.lastEditor = editor;
		this.post({ type: 'editor', place: this.editorPlace() });
	}

	contextNote()
	{
		const place = this.editorPlace();

		if (!place)
			return '';

		let lines = '';

		if (place.lines) {
			const [first, last] = place.lines;

			lines = first === last ? `, line ${first} selected`
					       : `, lines ${first}-${last} selected`;
		}

		return `\n\n(Open in the editor: ${place.name}${lines})`;
	}

	openDiff(change)
	{
		vscode.commands.executeCommand('vscode.diff',
					       this.texts.uri(change.before, change.path),
					       this.texts.uri(change.after, change.path),
					       `${path.basename(change.path)} (SPEARKA)`,
					       { preview: true });
	}

	async openFile(file, line)
	{
		const folder = this.folder();
		const target = path.isAbsolute(file) ? file : folder && path.join(folder, file);

		if (!target || !fs.existsSync(target) || !fs.statSync(target).isFile()) {
			vscode.window.setStatusBarMessage(`SPEARKA: no file ${file} in this project`,
							  4000);

			return;
		}

		const at = new vscode.Position(Math.max(0, (line || 1) - 1), 0);

		await vscode.window.showTextDocument(vscode.Uri.file(target), {
			preview: true,
			viewColumn: vscode.ViewColumn.One,
			selection: new vscode.Range(at, at)
		});
	}

	// ── the commands ─────────────────────────────────────────────────────

	async pickMode()
	{
		const items = Object.entries(MODES).map(
			([id, [label, detail]]) => ({
				id,
				label,
				detail,
				description: id === this.mode ? 'current' : ''
			}));
		const pick = await vscode.window.showQuickPick(
			items, { title: 'What SPEARKA may do to your files' });

		if (!pick || pick.id === this.mode)
			return;

		if (this.session)
			this.session.send({ type: 'mode', mode: pick.id });
		else
			this.mode = pick.id;
		if (this.session && this.session.busy)
			vscode.window.setStatusBarMessage(
				'SPEARKA: the permissions change after this turn', 4000);
	}

	async newConversation()
	{
		const name = newName();

		await this.focus();
		if (this.session && this.session.open)
			this.send({ type: 'message', text: '/session new ' + name });
		else
			await this.restart({ conversation: name });
	}

	async pickConversation()
	{
		if (!this.session || !this.session.open || this.session.busy) {
			vscode.window.showInformationMessage(
				'SPEARKA lists its conversations between two turns.');

			return;
		}

		const items = await new Promise((resolve) => {
			this.listed = resolve;
			this.session.send({ type: 'conversations' });
			setTimeout(resolve, 10000, []);
		});
		const when = (at) => at ? new Date(at * 1000).toLocaleString() : 'empty';

		items.sort((a, b) => b.changed - a.changed);

		const choices = items.map((item) => {
			let description = '';

			if (item.current)
				description = 'open';
			else if (item.held)
				description = 'open elsewhere';

			return {
				item,
				label: item.name || 'default',
				description,
				detail: when(item.changed)
			};
		});
		const pick = await vscode.window.showQuickPick(
			choices, { title: 'Conversations of this project' });

		if (!pick || pick.item.current)
			return;

		this.send({ type: 'message', text: '/session switch ' + pick.label });
	}
}

// The changed lines with a few around them, found from both ends. An editor's
// diff is one click away: this only says what kind of change it is.

function diffLines(before, after)
{
	const around = 2;
	const most = 60;
	const a = before.split('\n');
	const b = after.split('\n');
	let head = 0;
	let tail = 0;

	if (a[a.length - 1] === '')
		a.pop();
	if (b[b.length - 1] === '')
		b.pop();
	while (head < a.length && head < b.length && a[head] === b[head])
		head++;
	while (tail < a.length - head && tail < b.length - head &&
	       a[a.length - 1 - tail] === b[b.length - 1 - tail])
		tail++;

	const old = a.slice(head, a.length - tail);
	const now = b.slice(head, b.length - tail);
	const rows = [
		...a.slice(Math.max(0, head - around), head).map((text) => [' ', text]),
		...old.map((text) => ['-', text]),
		...now.map((text) => ['+', text]),
		...a.slice(a.length - tail, a.length - tail + around).map((text) => [' ', text])
	];

	return {
		line: head + 1,
		added: now.length,
		removed: old.length,
		rows: rows.slice(0, most),
		more: Math.max(0, rows.length - most)
	};
}

let chat;

function activate(context)
{
	chat = new Chat(context);

	const command = (name, run) => vscode.commands.registerCommand('spearka.' + name, run);

	context.subscriptions.push(
		chat.log,
		vscode.window.registerWebviewViewProvider(
			'spearka.chat', chat, { webviewOptions: { retainContextWhenHidden: true } }),
		vscode.workspace.registerTextDocumentContentProvider('spearka', chat.texts),
		vscode.window.onDidChangeActiveTextEditor(() => chat.editorChanged()),
		vscode.window.onDidChangeTextEditorSelection(() => chat.editorChanged()),
		vscode.workspace.onDidSaveTextDocument(() => chat.editorChanged()),
		command('focus', () => chat.focus()),
		command('newConversation', () => chat.newConversation()),
		command('conversations', () => chat.pickConversation()),
		command('mode', () => chat.pickMode()),
		command('restart', () => chat.restart()),
		command('interrupt', () => chat.interrupt()),
		command('showLog', () => chat.log.show()));

	return { chat };
}

function deactivate()
{
	if (chat && chat.session)
		chat.session.child.stdin.end();
}

module.exports = {
	activate,
	deactivate,
	diffLines
};
