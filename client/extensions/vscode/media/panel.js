// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
//
// The panel: it draws the events the extension forwards. Its state is those
// events, so a panel opened again is drawn again from them.

'use strict';

const host = acquireVsCodeApi();
const $ = (id) => document.getElementById(id);
const log = $('log'), input = $('input'), menu = $('menu');

const MODES = { safe: 'Read only', ask: 'Ask', auto: 'Automatic' };
const COMMANDS = [
    ['/undo', 'Undo the last turn\'s changes'], ['/new', 'Empty this conversation'],
    ['/rules', 'The rules in force'], ['/skills', 'The skills available'],
    ['/search ', 'Search the index'], ['/reindex', 'Rebuild the index'],
    ['/corpus', 'The corpora of this machine'], ['/knowledge', 'What is remembered of this workspace'],
    ['/remember ', 'Remember a fact'], ['/standard status', 'The standard answers are checked against'],
    ['/model', 'The model in use'], ['/budget ', 'Limit the tool calls of a turn'],
    ['/fix ', 'Say what the last answer got wrong'], ['/good', 'Rate the last answer well'],
    ['/bad', 'Rate the last answer badly'], ['/history', 'The conversation so far'], ['/tools', 'Every command and tool']
];

let busy = false, place = null, withPlace = true, steps = null, stopping = false, down = null;

function el(tag, className, ...children) {
    const made = document.createElement(tag);

    if (className) made.className = className;
    made.append(...children);
    return made;
}

function button(text, className, run) {
    const made = el('button', className, text);

    made.type = 'button';
    made.addEventListener('click', run);
    return made;
}

// ── answers ────────────────────────────────────────────────────────────────

function build(node) {
    if (typeof node === 'string') return document.createTextNode(node);

    if (node.tag === 'pre') {
        const text = node.children[0];
        const copy = button('Copy', 'copy', () => {
            navigator.clipboard.writeText(text).then(() => {
                copy.textContent = 'Copied';
                setTimeout(() => { copy.textContent = 'Copy'; }, 1500);
            });
        });

        return el('div', 'code', el('div', 'code-head', el('span', '', node.language || ''), copy),
            el('pre', '', el('code', '', text)));
    }

    if (node.tag === 'table') return el('div', 'table', el('table', '', ...node.children.map(build)));

    const made = el(node.tag, '', ...node.children.map(build));

    if (node.start > 1) made.start = node.start;
    if (node.file) activate(made, 'file', 'Open ' + node.file.path, { type: 'open', ...node.file });
    if (node.url) activate(made, '', node.url, { type: 'link', url: node.url });
    return made;
}

function activate(element, className, title, message) {
    const run = (event) => { event.preventDefault(); host.postMessage(message); };

    if (className) element.classList.add(className);
    element.title = title;
    element.tabIndex = 0;
    element.setAttribute('role', 'link');
    element.addEventListener('click', run);
    element.addEventListener('keydown', (event) => { if (event.key === 'Enter') run(event); });
}

function answer(text) { return el('section', 'answer', ...markdown.parse(text).map(build)); }

// ── the steps of a turn ────────────────────────────────────────────────────

// What the harness says and the tools it runs fold under one line, the last.

function stepList() {
    if (steps) return steps;

    const list = el('div', 'step-list');
    const title = el('summary', '', 'Working…');
    const box = el('details', 'steps', title, list);

    log.append(box);
    steps = { box, list, title, count: 0, last: null, lastKey: '' };
    return steps;
}

function closeSteps() {
    if (!steps) return;
    steps.title.textContent = steps.count
        ? `${steps.count} step${steps.count > 1 ? 's' : ''}` : 'Notes';
    if (!steps.list.childElementCount) steps.box.remove();
    steps = null;
}

function tool({ name, arg }) {
    const into = stepList();
    const key = name + '\0' + arg;

    // The core announces a call, then its handler does: one step.

    if (into.lastKey === key) return;
    into.lastKey = key;
    into.count++;
    into.last = el('div', 'step', el('div', 'step-head', el('b', '', name), ' ', el('span', 'arg', arg)));
    into.last.title = arg;
    into.list.append(into.last);
    into.title.textContent = `${name} ${arg.split('\n')[0]}`;
}

function toolResult(text) {
    const into = stepList();

    into.lastKey = '';
    (into.last || into.list).append(el('pre', 'result', text.trimEnd() || '(empty)'));
}

function note(text) {
    const clean = text.replace(/^\s*⎿ ?/gm, '  ').replace(/\n{2,}/g, '\n').replace(/^\n+|\s+$/g, '');

    if (!clean) return;

    // Outside a turn's steps, it is the answer to a command.

    if (command) {
        if (!command.output) { command.output = el('pre', 'output'); log.append(command.output); }
        command.output.textContent += (command.output.textContent ? '\n' : '') + clean;
        return;
    }

    if (!busy) return;

    // How a turn ended other than by its answer, and the reason under it.

    const ended = /^\s*⏺ ?(?!stopping)/.test(clean);

    if (ended || (outcome && outcome === log.lastElementChild)) {
        closeSteps();
        if (ended) { outcome = el('section', 'outcome'); log.append(outcome); }
        outcome.textContent += (ended ? '' : '\n') + clean.replace(/^\s*⏺ ?/, '').trim();
        return;
    }
    stepList().list.append(el('div', 'note', clean.trim()));
}

let command = null, outcome = null;

// ── changes and questions ──────────────────────────────────────────────────

function diff(change) {
    const { rows, more, added, removed } = change.diff;
    const verb = change.deleted ? 'Deleted' : change.created ? 'Created' : 'Changed';
    const name = el('span', 'name', change.name);
    const head = el('div', 'change-head', el('span', 'verb', verb), ' ', name);

    if (!change.deleted) activate(name, 'file', 'Open ' + change.path,
        { type: 'open', path: change.path, line: change.diff.line });
    if (!change.text) return el('div', 'change', head);
    head.append(el('span', 'count', el('span', 'plus', `+${added}`), ' ', el('span', 'minus', `−${removed}`)),
        button('Open diff', 'link', () => host.postMessage({ type: 'diff', change })));
    return el('div', 'change', head, rowsOf(rows, more));
}

function rowsOf(rows, more) {
    const body = el('pre', 'rows', ...rows.map(([sign, text]) =>
        el('div', sign === '+' ? 'row-plus' : sign === '-' ? 'row-minus' : 'row', sign + text)));

    if (more) body.append(el('div', 'row more', `… ${more} more lines`));
    return body;
}

const asks = new Map();

function ask(event) {
    const box = el('section', 'ask', el('div', 'prompt', event.prompt));
    const reply = (message) => { host.postMessage({ type: 'answer', id: event.id, ...message }); };
    const row = el('div', 'choices');

    if (event.change) {
        const shown = diff(event.change);

        shown.querySelector('.verb').textContent = event.change.created ? 'New file' : 'Proposed';
        box.append(shown);
    }

    if (event.kind === 'input') {
        const field = el('input', 'field');

        field.setAttribute('aria-label', event.prompt);
        field.addEventListener('keydown', (key) => { if (key.key === 'Enter') reply({ text: field.value }); });
        row.append(field, button('Answer', 'primary', () => reply({ text: field.value })));
    } else {
        row.append(button('Allow', 'primary', () => reply({ approved: true })),
            button('Refuse', '', () => reply({ approved: false })));
    }

    box.append(row);
    log.append(box);
    asks.set(event.id, { box, row });
    if (!replaying) (row.querySelector('.field') || row.querySelector('button')).focus({ preventScroll: true });
}

function asked({ id, answered }) {
    const question = asks.get(id);

    if (!question) return;
    asks.delete(id);

    // The change itself follows, or a refusal in the steps.

    question.box.remove();
    if (!answered) stepList().list.append(el('div', 'note', 'Not answered: ' + question.box.querySelector('.prompt').textContent));
    if (!asks.size && !replaying) input.focus();
}

// ── the session ────────────────────────────────────────────────────────────

function user(text) {
    closeSteps();
    command = /^[/!]/.test(text) && !text.startsWith('//') ? {} : null;
    log.append(el('section', 'user', text));
}

function session(event) {
    $('mode').textContent = MODES[event.mode] || event.mode;
    $('mode').dataset.mode = event.mode;
    if (!event.history) return;

    const name = event.conversation ? `Conversation ${event.conversation}` : 'Default conversation';

    log.append(el('header', 'about', el('b', '', event.corpus), ` · ${event.model}`, el('br'), name));
    event.history.forEach((message) =>
        log.append(message.role === 'user' ? el('section', 'user', message.text) : answer(message.text)));
}

function state(now) {
    busy = now;
    stopping = false;
    $('stop').hidden = !now;
    $('send').hidden = now;
    $('stop').textContent = 'Stop';
    if (now) return;
    closeSteps();
    command = null;
    status('');
}

function status(text) {
    $('status').hidden = !text;
    $('status-text').textContent = text;
}

function duration(seconds) {
    return seconds < 60 ? `${seconds}s` : `${Math.floor(seconds / 60)}m${String(seconds % 60).padStart(2, '0')}s`;
}

function showDown(event) {
    state(false);
    down = el('section', 'down', el('div', '', event.text),
        el('div', 'choices', event.held
            ? button('Open another conversation', 'primary', () => host.postMessage({ type: 'command', name: 'newConversation' }))
            : '',
        button('Start again', event.held ? '' : 'primary', () => host.postMessage({ type: 'command', name: 'restart' })),
        button('Show the log', '', () => host.postMessage({ type: 'command', name: 'showLog' }))));
    log.append(down);
}

function draw(event) {
    switch (event.type) {
    case 'reset':
        log.replaceChildren();
        asks.clear();
        steps = down = command = outcome = null;
        state(false);
        break;
    case 'starting': status(event.text); break;
    case 'session': session(event); break;
    case 'state': state(event.state === 'busy'); break;
    case 'status':
        if (busy && !stopping)
            status(`${event.text} ${duration(event.elapsed)}${event.tokens ? ` · ${event.tokens} tokens` : ''}`);
        break;
    case 'user': user(event.text); break;
    case 'assistant': closeSteps(); log.append(answer(event.text)); break;
    case 'tool': tool(event); break;
    case 'tool_result': toolResult(event.text); break;
    case 'text': note(event.text); break;
    case 'change': closeSteps(); log.append(diff(event)); break;
    case 'ask': ask(event); break;
    case 'asked': asked(event); break;
    case 'error': log.append(el('section', 'down', event.text)); break;
    case 'down': showDown(event); break;
    case 'editor': showPlace(event.place); break;
    }
}

// ── following the end of the conversation ──────────────────────────────────

let replaying = false;

function atEnd() { return log.scrollHeight - log.scrollTop - log.clientHeight < 60; }

window.addEventListener('message', ({ data }) => {
    const follow = data.type === 'user' || data.type === 'ask' || data.type === 'replay' || atEnd();

    if (data.type === 'replay') {
        replaying = true;
        draw({ type: 'reset' });
        data.events.forEach(draw);
        replaying = false;
    } else {
        draw(data);
    }

    if (follow) log.scrollTop = log.scrollHeight;
});

// ── the message ────────────────────────────────────────────────────────────

function showPlace(now) {
    place = now;

    const chip = $('place');

    chip.hidden = !place;
    if (!place) return;

    const lines = !place.lines ? '' : place.lines[0] === place.lines[1] ? `:${place.lines[0]}` : `:${place.lines[0]}-${place.lines[1]}`;

    chip.textContent = place.name.split('/').pop() + lines;
    chip.classList.toggle('off', !withPlace);
    chip.setAttribute('aria-pressed', String(withPlace));
    chip.title = (withPlace ? 'SPEAR is told you have this open: ' : 'SPEAR is not told what you have open: ') +
        place.name + lines + (place.dirty ? '\nNot saved yet: SPEAR reads the file on disk.' : '');
}

function size() {
    input.style.height = 'auto';
    input.style.height = Math.min(input.scrollHeight, 220) + 'px';
}

const sent = [];
let recalled = -1;

function submit() {
    const text = input.value.trim();

    if (!text) return;
    host.postMessage({ type: 'message', text, context: withPlace && place && !/^[/!]/.test(text) });
    sent.push(text);
    recalled = -1;
    input.value = '';
    size();
    suggest();
}

let chosen = 0;

function suggest() {
    const text = input.value;
    const found = /^\/\w*$/.test(text) ? COMMANDS.filter(([name]) => name.startsWith(text) && name !== text) : [];

    menu.hidden = !found.length;
    chosen = Math.min(chosen, Math.max(0, found.length - 1));
    menu.replaceChildren(...found.map(([name, what], at) => {
        const item = el('div', at === chosen ? 'item chosen' : 'item', el('b', '', name.trim()), el('span', '', what));

        item.setAttribute('role', 'option');
        item.setAttribute('aria-selected', String(at === chosen));
        item.addEventListener('mousedown', (event) => { event.preventDefault(); pick(name); });
        return item;
    }));
    if (found.length) menu.children[chosen].scrollIntoView({ block: 'nearest' });
    return found;
}

function pick(name) {
    input.value = name;
    chosen = 0;
    suggest();
    size();
    input.focus();
}

input.addEventListener('input', () => { chosen = 0; size(); suggest(); });
input.addEventListener('keydown', (event) => {
    const found = menu.hidden ? [] : suggest();

    if (event.isComposing) return;

    if (found.length && (event.key === 'ArrowDown' || event.key === 'ArrowUp')) {
        chosen = (chosen + (event.key === 'ArrowDown' ? 1 : found.length - 1)) % found.length;
        suggest();
    } else if (found.length && (event.key === 'Tab' || (event.key === 'Enter' && input.value !== '/'))) {
        pick(found[chosen][0]);
    } else if (event.key === 'Escape' && found.length) {
        menu.hidden = true;
    } else if (event.key === 'Enter' && !event.shiftKey) {
        submit();
    } else if (sent.length && ((event.key === 'ArrowUp' && (!input.value || recalled >= 0)) ||
                               (event.key === 'ArrowDown' && recalled >= 0))) {
        recalled = event.key === 'ArrowUp' ? (recalled < 0 ? sent.length - 1 : Math.max(0, recalled - 1))
            : recalled + 1;
        if (recalled >= sent.length) recalled = -1;
        input.value = recalled < 0 ? '' : sent[recalled];
        size();
    } else {
        return;
    }
    event.preventDefault();
});
input.addEventListener('blur', () => { menu.hidden = true; });

$('form').addEventListener('submit', (event) => { event.preventDefault(); submit(); });
$('mode').addEventListener('click', () => host.postMessage({ type: 'command', name: 'mode' }));
$('place').addEventListener('click', () => { withPlace = !withPlace; showPlace(place); });

// The first stop lets the model finish its sentence, the second does not.

$('stop').addEventListener('click', () => {
    host.postMessage({ type: 'interrupt' });
    status(stopping ? 'Stopping now…' : 'Stopping…');
    stopping = true;
    $('stop').textContent = 'Force stop';
});

host.postMessage({ type: 'ready' });
