// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
//
// What SPEARKA does in VS Code and on the machine it runs on: the actions of its
// editor tool. This side is outside the container, so the permissions are
// applied here.

'use strict';

const { spawn } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const { setting } = require('./settings');

const MOST_TEXT = 30000;
const MOST_ITEMS = 200;
const WAIT = 60000;

// Changes of files wait for an approval in ask mode, like SPEARKA's own. The
// actions of HOST also need the setting spearka.host.

const CHANGES = ['save', 'format', 'rename'];
const HOST = ['run', 'command', 'terminal', 'task', 'debug', 'setting'];

// Commands that only move the view.

const VIEW = new RegExp('^workbench\\.(view\\.[\\w.]+|files\\.action\\.focusFilesExplorer|' +
			'action\\.(toggle(SidebarVisibility|Panel|AuxiliaryBar|ZenMode)|' +
			'zoom(In|Out|Reset)|splitEditor\\w*|focus\\w+|' +
			'navigate(Back|Forward)|(next|previous)Editor|output\\.toggleOutput|' +
			'problems\\.focus|showCommands|quickOpen))$');

// SPEARKA's permissions are the user's to change.

const OWN = /^spearka(\.|$)/i;

const SEVERITIES = ['error', 'warning', 'info', 'hint'];

class Refused extends Error
{
}

function cut(text, most = MOST_TEXT)
{
	return text.length > most ? text.slice(0, most) + '\n… cut' : text;
}

class Editor
{
	// `chat` gives folder(), mode and approve(prompt, signal).

	constructor(vscode, chat)
	{
		this.vscode = vscode;
		this.chat = chat;
		this.running = new Map();
	}

	async act({ id, action, arguments: args })
	{
		const control = new AbortController();

		this.running.set(id, control);

		try {
			const text = await this.perform(action, args || {}, control.signal);

			return { status: 'ok', text: cut(text || 'done') };
		} catch (error) {
			return {
				status: error instanceof Refused ? 'denied' : 'failed',
				text: cut(String(error && error.message || error))
			};
		} finally {
			this.running.delete(id);
		}
	}

	// The turn no longer waits: what still runs for it is stopped.

	cancel(id)
	{
		const control = this.running.get(id);

		if (control)
			control.abort();
	}

	async perform(action, args, signal)
	{
		const run = Object.hasOwn(ACTIONS, action) ? ACTIONS[action] : null;

		if (!run)
			throw new Error(`no action ${action}`);

		await this.permit(action, args, signal);

		return run.call(this, args, signal);
	}

	async permit(action, args, signal)
	{
		const target = action === 'command' ? args.command : args.key;

		if ((action === 'command' || action === 'setting') && OWN.test(target || ''))
			throw new Refused('SPEARKA does not change its own commands and settings');

		if (action === 'command' && VIEW.test(args.command || '') && !args.args)
			return;

		if (!CHANGES.includes(action) && !HOST.includes(action))
			return;

		if (this.chat.mode === 'safe')
			throw new Refused('the session is read only');

		if (HOST.includes(action) &&
		    !setting(this.vscode, 'host'))
			throw new Refused('spearka.host is off: SPEARKA does not act on this machine');

		if (this.chat.mode === 'auto')
			return;

		if (!await this.chat.approve(this.question(action, args), signal))
			throw new Refused('the user refused');
	}

	question(action, args)
	{
		const given = args.args && args.args.length ? ' ' + JSON.stringify(args.args) : '';

		switch (action) {
		case 'run':
			return `Run on this machine, in ${this.workdir(args.path)}?\n${args.command}`;
		case 'command':
			return `Run the VS Code command ${args.command}${given}?`;
		case 'terminal':
			return `Run in a terminal of VS Code?\n${args.text}`;
		case 'task':
			return `Run the task ${args.name}?`;
		case 'debug':
			return args.name ? `Start debugging ${args.name}?` : 'Stop debugging?';
		case 'setting':
			return args.value === undefined
				       ? `Read the setting ${args.key}?`
				       : `Set ${args.key} to ${args.value} in your settings?`;
		case 'rename':
			return `Rename ${args.symbol} to ${args.name} everywhere?`;
		case 'format':
			return `Format ${args.path}?`;
		default:
			return args.path ? `Save ${args.path}?` : 'Save every file?';
		}
	}

	// ── files and places ─────────────────────────────────────────────────

	resolve(file)
	{
		const folder = this.chat.folder() || os.homedir();
		const home = file && file.replace(/^~(?=\/|$)/, os.homedir());

		if (!home)
			throw new Error('path is needed');

		return path.resolve(folder, home);
	}

	uri(file)
	{
		const target = this.resolve(file);

		if (!fs.existsSync(target) || !fs.statSync(target).isFile())
			throw new Error(`no file ${file}`);

		return this.vscode.Uri.file(target);
	}

	workdir(file)
	{
		return file ? this.resolve(file) : this.chat.folder() || os.homedir();
	}

	name(uri)
	{
		return uri.scheme === 'file' ? this.chat.relative(uri.fsPath) : uri.toString();
	}

	// A language server wants a column; the model knows a line and a name.

	async place(args)
	{
		const uri = this.uri(args.path);
		const document = await this.vscode.workspace.openTextDocument(uri);
		const line = (args.line || 0) - 1;

		if (line < 0 || line >= document.lineCount)
			throw new Error(`line is needed, from 1 to ${document.lineCount}`);

		const text = document.lineAt(line).text;
		const word = args.symbol || '';
		const whole = word.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
		const found = word ? text.search(new RegExp(`(?<![\\w$])${whole}(?![\\w$])`))
				   : text.search(/\S/);

		if (found < 0)
			throw new Error(`${word || 'nothing'} is not on line ${args.line}: ${text}`);

		return { uri, document, position: new this.vscode.Position(line, found) };
	}

	async located(provider, args)
	{
		const { uri, position } = await this.place(args);
		const found = await this.ask(provider, uri, position) || [];
		const places = found.map((item) => {
			const range = item.targetSelectionRange || item.range || item.targetRange;

			return `${this.name(item.targetUri || item.uri)}:${range.start.line + 1}`;
		});

		return this.list([...new Set(places)], 'nothing found');
	}

	ask(command, ...args)
	{
		return this.within(this.vscode.commands.executeCommand(command, ...args));
	}

	within(promise)
	{
		let timer;
		const late = new Promise((resolve, reject) => {
			timer = setTimeout(
				() => reject(new Error(
					'no answer after a minute: it may be waiting for the user')),
				WAIT);
		});

		return Promise.race([promise, late]).finally(() => clearTimeout(timer));
	}

	list(items, none)
	{
		if (!items.length)
			return none;

		const more = items.length - MOST_ITEMS;

		return items.slice(0, MOST_ITEMS).join('\n') + (more > 0 ? `\n… ${more} more` : '');
	}

	// A command may return anything, also what JSON does not write.

	shown(value)
	{
		try {
			return JSON.stringify(value, null, 1) || String(value);
		} catch {
			return 'done; the result cannot be shown';
		}
	}

	// What the user is typing is not written to disk behind their back.

	untouched(document)
	{
		if (document.isDirty)
			throw new Error(`${this.name(document.uri)} has changes the user has not saved`);
	}

	async apply(edit)
	{
		const uris = edit.entries().map(([uri]) => uri);

		for (const document of this.vscode.workspace.textDocuments) {
			if (uris.some((uri) => uri.toString() === document.uri.toString()))
				this.untouched(document);
		}

		if (!await this.vscode.workspace.applyEdit(edit))
			throw new Error('VS Code did not apply the change');

		// SPEARKA reads the files on disk.

		for (const uri of uris) {
			const document = await this.vscode.workspace.openTextDocument(uri);

			if (!await document.save())
				throw new Error(`${this.name(uri)} changed but was not saved`);
		}

		return this.list(uris.map((uri) => `changed ${this.name(uri)}`), 'nothing to change');
	}
}

// ── the actions ──────────────────────────────────────────────────────────

const ACTIONS = {
	async state()
	{
		const { window, workspace } = this.vscode;
		const editor = window.activeTextEditor;
		const folders = (workspace.workspaceFolders || []).map((one) => one.uri.fsPath);
		const tabs = window.tabGroups.all.flatMap((group) => group.tabs);
		const lines = [`folders: ${folders.join(', ') || 'none'}`];

		if (editor) {
			const { start, end, isEmpty } = editor.selection;

			lines.push(`active: ${this.name(editor.document.uri)}:${start.line + 1}`);

			if (!isEmpty)
				lines.push(`selected, lines ${start.line + 1}-${end.line + 1}:`,
					   cut(editor.document.getText(editor.selection), 8000));
		}

		lines.push('tabs:');
		tabs.forEach((tab) => {
			const uri = tab.input && tab.input.uri;

			lines.push(`  ${uri ? this.name(uri) : tab.label}` +
				   (tab.isDirty ? ' (not saved)' : ''));
		});

		return lines.join('\n');
	},

	async problems(args)
	{
		const { languages } = this.vscode;
		const uri = args.path ? this.uri(args.path) : null;
		const all = uri ? [[uri, languages.getDiagnostics(uri)]] : languages.getDiagnostics();
		const lines = all.flatMap(([file, found]) => found.map((one) => ({
			severity: one.severity,
			text: `${this.name(file)}:${one.range.start.line + 1}: ` +
			      `${SEVERITIES[one.severity]}: ${one.message}`
		})));

		lines.sort((a, b) => a.severity - b.severity);

		return this.list(lines.map((line) => line.text),
				 'none; VS Code knows those of the files it has opened');
	},

	async symbols(args)
	{
		const { SymbolKind } = this.vscode;

		if (!args.path) {
			const found = await this.ask('vscode.executeWorkspaceSymbolProvider',
						     args.query || '') || [];

			return this.list(found.map((one) => `${one.name} (${SymbolKind[one.kind]}) ` +
							    `${this.name(one.location.uri)}:` +
							    `${one.location.range.start.line + 1}`),
					 'nothing found');
		}

		const lines = [];
		const walk = (symbols, depth) => symbols.forEach((one) => {
			const range = one.selectionRange || one.location.range;

			lines.push(`${'  '.repeat(depth)}${one.name} (${SymbolKind[one.kind]}) ` +
				   `line ${range.start.line + 1}`);
			walk(one.children || [], depth + 1);
		});

		walk(await this.ask('vscode.executeDocumentSymbolProvider', this.uri(args.path)) || [],
		     0);

		return this.list(lines, 'nothing found');
	},

	definition(args)
	{
		return this.located('vscode.executeDefinitionProvider', args);
	},

	references(args)
	{
		return this.located('vscode.executeReferenceProvider', args);
	},

	implementations(args)
	{
		return this.located('vscode.executeImplementationProvider', args);
	},

	async hover(args)
	{
		const { uri, position } = await this.place(args);
		const found = await this.ask('vscode.executeHoverProvider', uri, position) || [];

		return found.flatMap((one) => one.contents)
			       .map((part) => typeof part === 'string' ? part : part.value)
			       .join('\n\n') || 'nothing known';
	},

	async commands(args)
	{
		const words = (args.query || '').toLowerCase().split(/\s+/);
		const titles = new Map();

		this.vscode.extensions.all.forEach((one) => {
			const contributed = (one.packageJSON.contributes || {}).commands || [];

			[].concat(contributed).forEach(({ command, title }) => {
				titles.set(command, typeof title === 'string' ? title
									      : title && title.value);
			});
		});

		const ids = await this.vscode.commands.getCommands(true);
		const lines = ids.map((id) => titles.get(id) ? `${id}: ${titles.get(id)}` : id)
				      .filter((line) => words.every(
						      (word) => line.toLowerCase().includes(word)));

		return this.list(lines.sort(), 'no such command');
	},

	async tasks()
	{
		const tasks = await this.within(this.vscode.tasks.fetchTasks());
		const launch = this.vscode.workspace.getConfiguration('launch').get('configurations');

		return this.list([
			...tasks.map((task) => `task: ${task.name} (${task.source})`),
			...(launch || []).map((one) => `debug: ${one.name}`)
		], 'none');
	},

	async open(args)
	{
		const uri = this.uri(args.path);

		// What is not text opens in the viewer VS Code has for it.

		if (!args.line) {
			await this.ask('vscode.open', uri, { preview: false });

			return `opened ${this.name(uri)}`;
		}

		const { Position, Range } = this.vscode;
		const document = await this.vscode.workspace.openTextDocument(uri);
		const first = Math.min(Math.max(args.line, 1), document.lineCount) - 1;
		const last = Math.min(Math.max(args.end_line || 0, first + 1), document.lineCount) - 1;
		const start = new Position(first, 0);
		const end = args.end_line ? document.lineAt(last).range.end : start;

		await this.vscode.window.showTextDocument(
			document, { preview: false, selection: new Range(start, end) });

		return `opened ${this.name(uri)} at line ${first + 1}`;
	},

	async diff(args)
	{
		const uri = this.uri(args.path);

		if (args.other) {
			const other = this.uri(args.other);

			await this.ask('vscode.diff', other, uri,
				       `${path.basename(args.other)} ↔ ${path.basename(args.path)}`);
		} else {
			await this.ask('git.openChange', uri);
		}

		return 'shown';
	},

	async close(args)
	{
		const target = args.path ? this.resolve(args.path) : null;
		const { tabGroups } = this.vscode.window;
		const tabs = tabGroups.all.flatMap((group) => group.tabs).filter((tab) => {
			const uri = tab.input && tab.input.uri;

			return target ? uri && uri.fsPath === target : tab.isActive;
		});

		if (!tabs.length)
			throw new Error('it is not open');
		if (tabs.some((tab) => tab.isDirty))
			throw new Error('it has changes the user has not saved');
		await tabGroups.close(tabs);

		return 'closed';
	},

	async save(args)
	{
		if (!args.path)
			return await this.vscode.workspace.saveAll() ? 'saved' : 'not everything saved';

		const target = this.resolve(args.path);
		const document = this.vscode.workspace.textDocuments.find(
			(one) => one.uri.fsPath === target);

		if (!document)
			throw new Error('it is not open');
		if (!await document.save())
			throw new Error('VS Code did not save it');

		return 'saved';
	},

	async format(args)
	{
		const uri = this.uri(args.path);
		const document = await this.vscode.workspace.openTextDocument(uri);
		const options = this.vscode.workspace.getConfiguration('editor', uri);
		const edits = await this.ask('vscode.executeFormatDocumentProvider', uri, {
			tabSize: options.get('tabSize'),
			insertSpaces: options.get('insertSpaces')
		});

		this.untouched(document);
		if (!edits || !edits.length)
			return 'nothing to change, or no formatter for this file';

		const edit = new this.vscode.WorkspaceEdit();

		edit.set(uri, edits);

		return this.apply(edit);
	},

	async rename(args)
	{
		if (!args.symbol || !args.name)
			throw new Error('symbol and name are needed');

		const { uri, position } = await this.place(args);
		const edit = await this.ask('vscode.executeDocumentRenameProvider', uri, position,
					    args.name);

		if (!edit || !edit.size)
			throw new Error('no language server renames this');

		return this.apply(edit);
	},

	run(args, signal)
	{
		const seconds = Math.min(Math.max(args.timeout || 120, 1), 3600);

		if (!args.command)
			throw new Error('command is needed');

		return new Promise((resolve, reject) => {
			const child = spawn(args.command, {
				shell: fs.existsSync('/bin/bash') ? '/bin/bash' : true,
				cwd: this.workdir(args.path),
				stdio: ['ignore', 'pipe', 'pipe'],
				detached: process.platform !== 'win32'
			});
			const limit = MOST_TEXT / 2;
			let head = '';
			let tail = '';
			let ended = '';
			const take = (chunk) => {
				const room = limit - head.length;

				head += chunk.slice(0, Math.max(0, room));
				tail += chunk.slice(Math.max(0, room));
				if (tail.length > limit)
					tail = '\n… cut …\n' + tail.slice(-limit + 20);
			};
			const stop = (why) => {
				ended = why;

				// The shell's own children go with it.

				try {
					process.kill(-child.pid, 'SIGKILL');
				} catch {
					child.kill('SIGKILL');
				}
			};
			const timer = setTimeout(stop, seconds * 1000, `stopped after ${seconds} s`);
			const interrupted = () => stop('interrupted');
			const finish = () => {
				clearTimeout(timer);
				signal.removeEventListener('abort', interrupted);
			};

			signal.addEventListener('abort', interrupted);
			child.stdout.setEncoding('utf8').on('data', take);
			child.stderr.setEncoding('utf8').on('data', take);
			child.on('error', (error) => {
				finish();
				reject(error);
			});
			child.on('close', (code) => {
				const text = `${head}${tail}`.trimEnd();

				finish();
				if (ended || code)
					reject(new Error(`${ended || `exit ${code}`}\n${text}`));
				else
					resolve(text || 'done, no output');
			});
		});
	},

	async command(args)
	{
		const ids = await this.vscode.commands.getCommands();

		if (!ids.includes(args.command))
			throw new Error(`no command ${args.command}: search it with commands`);

		const result = await this.ask(args.command, ...(args.args || []));

		return result === undefined ? 'done' : this.shown(result);
	},

	async terminal(args)
	{
		const { window } = this.vscode;

		if (!args.text)
			throw new Error('text is needed');
		if (!this.shell || this.shell.exitStatus)
			this.shell = window.createTerminal({ name: 'SPEARKA', cwd: this.chat.folder() });
		this.shell.show(true);
		this.shell.sendText(args.text);

		return 'sent to the terminal named SPEARKA';
	},

	async task(args)
	{
		const tasks = await this.within(this.vscode.tasks.fetchTasks());
		const task = tasks.find((one) => one.name === args.name);

		if (!task)
			throw new Error(`no task ${args.name}: list them with tasks`);
		await this.vscode.tasks.executeTask(task);

		return 'started';
	},

	async debug(args)
	{
		const { debug, workspace } = this.vscode;

		if (!args.name) {
			await debug.stopDebugging();

			return 'stopped';
		}

		const folder = (workspace.workspaceFolders || [])[0];

		if (!await this.within(debug.startDebugging(folder, args.name)))
			throw new Error('it did not start');

		return 'started';
	},

	async setting(args)
	{
		if (!args.key)
			throw new Error('key is needed');

		const configuration = this.vscode.workspace.getConfiguration();

		if (args.value === undefined)
			return this.shown(configuration.get(args.key));

		let value = args.value;

		try {
			value = JSON.parse(args.value);
		} catch {
			// A text given without its quotes.
		}

		await configuration.update(args.key, value, this.vscode.ConfigurationTarget.Global);

		return `${args.key} is ${JSON.stringify(value)}`;
	}
};

module.exports = { Editor };
