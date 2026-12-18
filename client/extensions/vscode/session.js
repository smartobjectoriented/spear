// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
//
// One spear-chat process and its stream of events (spear-chat --events).
// Nothing here knows VS Code, so that the tests run it alone.

'use strict';

const { spawn } = require('child_process');
const { EventEmitter } = require('events');
const { StringDecoder } = require('string_decoder');

const PROTOCOL = 1;

// Emits 'event' for each event, 'log' for anything else the programs print,
// 'progress' for the steps of the start-up, which go to the error output, and
// 'exit' once, with the last lines of their error output.

class Session extends EventEmitter {
    constructor(command, args, cwd) {
        super();
        this.busy = false;
        this.open = false;
        this.ended = false;
        this.errors = [];
        this.child = spawn(command, args, { cwd, stdio: 'pipe' });
        this.lines(this.child.stdout, (line) => this.line(line));
        this.lines(this.child.stderr, (line) => {
            this.errors = [...this.errors, line].slice(-12);
            this.emit('log', line);
            if (!this.open && line.trim()) this.emit('progress', line.trim());
        });
        this.child.stdin.on('error', () => {});
        this.child.on('error', (error) => this.end(null, error.message));
        this.child.on('close', (code) => this.end(code, this.errors.join('\n')));
    }

    lines(stream, take) {
        const decoder = new StringDecoder('utf8');
        let rest = '';

        stream.on('data', (chunk) => {
            const parts = (rest + decoder.write(chunk)).split('\n');

            rest = parts.pop();
            parts.forEach(take);
        });
        stream.on('end', () => { if (rest) take(rest); });
    }

    // Before its first event, the container's start-up checks print text.

    line(text) {
        let event = null;

        if (text.startsWith('{')) {
            try { event = JSON.parse(text); } catch { /* printed text */ }
        }

        if (!event || typeof event.type !== 'string') {
            this.emit('log', text);
            return;
        }

        if (event.type === 'session') {
            this.open = true;

            if (event.protocol !== PROTOCOL) {
                event = { type: 'error', code: 'protocol',
                          text: `spear-chat speaks protocol ${event.protocol}, this extension ${PROTOCOL}` };
            }
        } else if (event.type === 'state') {
            this.busy = event.state === 'busy';
        }

        this.emit('event', event);
    }

    end(code, reason) {
        if (this.ended) return;
        this.ended = true;
        this.busy = false;
        this.emit('exit', { code, reason });
    }

    send(request) {
        if (this.ended || !this.child.stdin.writable) return false;
        this.child.stdin.write(JSON.stringify(request) + '\n');
        return true;
    }

    // The end of the input ends spear-chat, which `docker exec` would leave
    // running if its own process were killed. Resolves once it has ended:
    // only then is the conversation free for the next process.

    stop() {
        if (this.ended) return Promise.resolve();

        return new Promise((resolve) => {
            const force = setTimeout(() => this.child.kill(), 45000);

            this.once('exit', () => { clearTimeout(force); resolve(); });
            this.child.stdin.end();
        });
    }
}

// The name of a conversation started now, as the terminal names one.

function newName(now = new Date()) {
    const two = (n) => String(n).padStart(2, '0');

    return `${now.getFullYear()}-${two(now.getMonth() + 1)}-${two(now.getDate())}-` +
           `${two(now.getHours())}${two(now.getMinutes())}${two(now.getSeconds())}`;
}

// What a window opens: the conversation it had last, '' being the project's
// default one. The first time it is a new one, since the default holds what
// was said in terminals.

function firstConversation(last) { return last === undefined ? newName() : last || null; }

module.exports = { Session, PROTOCOL, firstConversation, newName };
