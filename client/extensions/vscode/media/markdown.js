// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
//
// Markdown of the model's answers as a tree of plain objects. It is turned
// into elements whose text is set as text: no HTML of an answer is ever read
// as HTML.

'use strict';

(function (root) {
    const PATH = /^((?:\.{0,2}\/)?[\w.+@-]+(?:\/[\w.+@-]+)*\.?[\w+-]*)(?::(\d+)(?:-\d+)?)?$/;

    function node(tag, children, attributes) { return { tag, children, ...attributes }; }

    // A name with a directory or an extension, and a line when it has one.

    function fileOf(text) {
        const match = PATH.exec(text);

        if (!match || !/[/.]/.test(match[1]) || !/[a-z]/i.test(match[1])) return null;
        if (!match[2] && !/(\/[\w.+-]+|\.[a-z][\w+]{0,9})$/i.test(match[1])) return null;
        return { path: match[1], line: match[2] ? Number(match[2]) : 0 };
    }

    const INLINE = [
        [/^(`+)([^`]|[^`][\s\S]*?[^`])\1(?!`)/, (m) => {
            const text = m[2].replace(/^ (.*) $/, '$1');
            const file = fileOf(text);

            return node('code', [text], file ? { file } : {});
        }],
        [/^\*\*(?=\S)([\s\S]*?\S)\*\*/, (m) => node('strong', inline(m[1]))],
        [/^__(?=\S)([\s\S]*?\S)__(?!\w)/, (m) => node('strong', inline(m[1]))],
        [/^\*(?=[^\s*])([^*]*?[^\s*])\*(?!\*)/, (m) => node('em', inline(m[1]))],
        [/^_(?=[^\s_])([^_]*?[^\s_])_(?!\w)/, (m) => node('em', inline(m[1]))],
        [/^~~(?=\S)([\s\S]*?\S)~~/, (m) => node('del', inline(m[1]))],
        [/^\[([^\]]+)\]\(([^()\s]+(?:\([^()\s]*\)[^()\s]*)*)\)/, (m) => link(inline(m[1]), m[2])],
        [/^https?:\/\/[^\s<>()]+[^\s<>().,;:!?'"]/, (m) => link([m[0]], m[0])],
        [/^\\([\\`*_{}[\]()#+\-.!~|>])/, (m) => m[1]]
    ];

    function link(children, target) {
        if (/^https?:\/\//.test(target)) return node('a', children, { url: target });

        const file = fileOf(target.replace(/#L(\d+).*$/, ':$1'));

        return file ? node('a', children, { file }) : node('span', children);
    }

    function inline(text) {
        const out = [];
        let plain = '', before = '';

        for (let i = 0; i < text.length;) {
            const rest = text.slice(i);
            let found = null;

            if (/[`*_~[\\h]/.test(text[i]) && !((text[i] === '_' || text[i] === 'h') && /\w/.test(before))) {
                for (const [pattern, make] of INLINE) {
                    const match = pattern.exec(rest);

                    if (match) { found = [make(match), match[0].length]; break; }
                }
            }

            if (found) {
                if (plain) out.push(plain);
                plain = '';
                out.push(found[0]);
                i += found[1];
            } else {
                plain += text[i++];
            }
            before = text[i - 1];
        }

        if (plain) out.push(plain);
        return out;
    }

    const FENCE = /^(\s*)(`{3,}|~{3,})\s*([\w+#.-]*)[^`]*$/;
    const ITEM = /^(\s*)([-*+]|\d{1,9}[.)])\s+(.*)$/;
    const HEADING = /^(#{1,6})\s+(.*?)\s*#*$/;
    const RULE = /^\s{0,3}([-*_])(\s*\1){2,}\s*$/;
    const TABLE = /^\s*\|?\s*:?-+:?\s*(\|\s*:?-+:?\s*)*\|?\s*$/;

    function cells(row) {
        return row.trim().replace(/^\||\|$/g, '').split(/(?<!\\)\|/).map((cell) => cell.replace(/\\\|/g, '|').trim());
    }

    function list(lines, at) {
        const first = ITEM.exec(lines[at]);
        const ordered = /\d/.test(first[2]);
        const items = [];

        while (at < lines.length) {
            const item = ITEM.exec(lines[at]);

            if (!item || item[1].length > first[1].length + 1 || item[1].length < first[1].length ||
                /\d/.test(item[2]) !== ordered) break;

            const indent = item[1].length + item[2].length + 1;
            const body = [item[3]];

            for (at++; at < lines.length; at++) {
                const deep = /^\s*/.exec(lines[at])[0].length;

                if (!lines[at].trim()) {
                    const next = lines[at + 1];

                    if (next === undefined || /^\s*/.exec(next)[0].length < item[1].length + 2) break;
                } else if (deep < item[1].length + 2) {
                    if (ITEM.test(lines[at]) || !body[body.length - 1].trim() ||
                        HEADING.test(lines[at]) || FENCE.test(lines[at])) break;
                }
                body.push(lines[at].slice(Math.min(indent, deep)));
            }

            const blocks = parseLines(body);

            items.push(node('li', blocks.length && blocks[0].tag === 'p'
                ? [...blocks[0].children, ...blocks.slice(1)] : blocks));
            while (at + 1 < lines.length && !lines[at].trim() && ITEM.test(lines[at + 1])) at++;
        }

        return [node(ordered ? 'ol' : 'ul', items, ordered ? { start: parseInt(first[2], 10) } : {}), at];
    }

    function parseLines(lines) {
        const out = [];

        for (let at = 0; at < lines.length;) {
            const text = lines[at];
            let match;

            if (!text.trim()) {
                at++;
            } else if ((match = FENCE.exec(text))) {
                const body = [];

                for (at++; at < lines.length && !(lines[at].trim().startsWith(match[2]) &&
                        /^[`~]+$/.test(lines[at].trim())); at++)
                    body.push(lines[at].startsWith(match[1]) ? lines[at].slice(match[1].length) : lines[at]);
                at++;
                out.push(node('pre', [body.join('\n')], { language: match[3] }));
            } else if ((match = HEADING.exec(text))) {
                out.push(node('h' + match[1].length, inline(match[2])));
                at++;
            } else if (RULE.test(text)) {
                out.push(node('hr', []));
                at++;
            } else if (/^\s{0,3}>/.test(text)) {
                const body = [];

                for (; at < lines.length && /^\s{0,3}>/.test(lines[at]); at++)
                    body.push(lines[at].replace(/^\s{0,3}> ?/, ''));
                out.push(node('blockquote', parseLines(body)));
            } else if (ITEM.test(text)) {
                const [made, next] = list(lines, at);

                out.push(made);
                at = next;
            } else if (text.includes('|') && at + 1 < lines.length && lines[at + 1].includes('-') &&
                       TABLE.test(lines[at + 1]) && cells(text).length === cells(lines[at + 1]).length) {
                const rows = [node('tr', cells(text).map((cell) => node('th', inline(cell))))];

                for (at += 2; at < lines.length && lines[at].includes('|'); at++)
                    rows.push(node('tr', cells(lines[at]).map((cell) => node('td', inline(cell)))));
                out.push(node('table', rows));
            } else {
                const body = [];

                for (; at < lines.length && lines[at].trim(); at++) {
                    if (body.length && (FENCE.test(lines[at]) || HEADING.test(lines[at]) ||
                        ITEM.test(lines[at]) || /^\s{0,3}>/.test(lines[at]))) break;
                    body.push(lines[at].trim());
                }
                out.push(node('p', inline(body.join('\n'))));
            }
        }

        return out;
    }

    root.markdown = { parse: (text) => parseLines(text.replace(/\r\n?/g, '\n').split('\n')),
                      fileOf };
    if (typeof module !== 'undefined') module.exports = root.markdown;
})(typeof window === 'undefined' ? {} : window);
