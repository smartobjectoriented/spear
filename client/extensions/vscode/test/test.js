// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
//
// Tests of what does not need VS Code: the process and its stream, and the
// Markdown of the answers. Run with `node --test`.

'use strict';

const assert = require('node:assert');
const { test } = require('node:test');
const { Session, firstConversation, newName } = require('../session');
const { parse, fileOf } = require('../media/markdown');

// A program that speaks the protocol: it answers a message with its text.

const FAKE = `
const say = (event) => console.log(JSON.stringify(event));
console.log('  checking'); console.error('from the start-up');
say({ type: 'session', protocol: +process.argv[1], history: [] });
say({ type: 'state', state: 'idle' });
require('readline').createInterface({ input: process.stdin }).on('line', (line) => {
    const request = JSON.parse(line);
    say({ type: 'state', state: 'busy' });
    process.stdout.write('{"type":"assistant","te');
    setTimeout(() => { console.log('xt":' + JSON.stringify(request.text) + '}'); say({ type: 'state', state: 'idle' }); }, 30);
}).on('close', () => process.exit(0));`;

function run(protocol) {
    const session = new Session(process.execPath, ['-e', FAKE, String(protocol)], __dirname);
    const seen = { events: [], logs: [] };

    session.on('event', (event) => seen.events.push(event));
    session.on('log', (line) => seen.logs.push(line));
    return { session, seen, until: (found) => new Promise((resolve) => {
        const look = () => { if (seen.events.some(found)) resolve(); };

        session.on('event', look);
        look();
    }) };
}

test('a session: start-up text, a message split over two writes, a clean end', async () => {
    const { session, seen, until } = run(1);

    await until((event) => event.state === 'idle');
    assert.ok(session.open && !session.busy);
    session.send({ type: 'message', text: 'é « x »\nline' });
    await until((event) => event.type === 'assistant');
    assert.equal(seen.events.find((event) => event.type === 'assistant').text, 'é « x »\nline');
    await session.stop();
    assert.deepEqual(seen.logs.sort(), ['  checking', 'from the start-up']);
    assert.equal(session.send({ type: 'message', text: 'late' }), false);
});

test('another protocol is said, and a program that is missing ends the session', async () => {
    const { session, seen, until } = run(2);

    await until((event) => event.type === 'error');
    assert.match(seen.events[0].text, /protocol 2/);
    await session.stop();

    const missing = new Session('/nonexistent/spear', [], __dirname);
    const { reason } = await new Promise((resolve) => missing.on('exit', resolve));

    assert.match(reason, /ENOENT/);
});

// The tree as text: tag(children).

function show(node) {
    return typeof node === 'string' ? node : `${node.tag}(${node.children.map(show).join('|')})`;
}

const shown = (text) => parse(text).map(show).join(' ');

test('Markdown blocks', () => {
    assert.equal(shown('# Title #\ntext\nmore\n\n---'), 'h1(Title) p(text\nmore) hr()');
    assert.equal(shown('- a\n- b\n  - c\n  - d\n\ntext'), 'ul(li(a)|li(b|ul(li(c)|li(d)))) p(text)');
    assert.equal(shown('1. a\n\n   more\n2. b'), 'ol(li(a|p(more))|li(b))');
    assert.equal(shown('1. a\n   ```c\n   x;\n\n   y;\n   ```\n2. b'), 'ol(li(a|pre(x;\n\ny;))|li(b))');
    assert.equal(shown('```make\nall:\n\tcc\n```\nend'), 'pre(all:\n\tcc) p(end)');
    assert.equal(shown('```c\nnot closed'), 'pre(not closed)');
    assert.equal(shown('| a | b |\n|---|:-:|\n| 1 \\| 2 | `x` |'), 'table(tr(th(a)|th(b))|tr(td(1 | 2)|td(code(x))))');
    assert.equal(shown('a | b\nc'), 'p(a | b\nc)');
    assert.equal(shown('> quoted\n> - a'), 'blockquote(p(quoted)|ul(li(a)))');
});

test('Markdown in a line', () => {
    assert.equal(shown('**b** and *i* and `a*b*`'), 'p(strong(b)| and |em(i)| and |code(a*b*))');
    assert.equal(shown('snake_case_name 2 * 3 * 4'), 'p(snake_case_name 2 * 3 * 4)');
    assert.equal(shown('<img src=x onerror=alert(1)>'), 'p(<img src=x onerror=alert(1)>)');
    assert.equal(parse('see https://a.ch/b.')[0].children[1].url, 'https://a.ch/b');
    assert.equal(parse('[x](javascript:alert(1))')[0].children[0].tag, 'span');
    assert.deepEqual(parse('[x](src/a.c#L12)')[0].children[0].file, { path: 'src/a.c', line: 12 });
});

test('file names', () => {
    assert.deepEqual(fileOf('src/a.c:12'), { path: 'src/a.c', line: 12 });
    assert.deepEqual(fileOf('/opt/x/Makefile'), { path: '/opt/x/Makefile', line: 0 });
    assert.deepEqual(fileOf('main.py'), { path: 'main.py', line: 0 });
    for (const text of ['a + b', 'foo()', '1.5', 'x', '--flag', 'a/', 'https://a.ch'])
        assert.equal(fileOf(text), null, text);
});

test('long lines of delimiters stay fast', () => {
    const start = Date.now();

    ['*', '_', '`', '[', '|', '- ', '~~', '**a '].forEach((part) => parse(part.repeat(4000)));
    assert.ok(Date.now() - start < 2000, `${Date.now() - start} ms`);
});

test('the first panel of a project starts a conversation, the next ones resume', () => {
    assert.match(firstConversation(undefined), /^\d{4}-\d\d-\d\d-\d{6}$/);
    assert.strictEqual(firstConversation('mine'), 'mine');
    assert.strictEqual(firstConversation(''), null);
    assert.strictEqual(newName(new Date(2026, 0, 2, 3, 4, 5)), '2026-01-02-030405');
});
