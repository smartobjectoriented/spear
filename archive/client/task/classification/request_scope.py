"""What a turn asked about, and where its work is allowed to land.

Three boundaries, all read from the operator's own words and the tree, never
from what the model found along the way:

  a question is not a write      -- see request_intent.advisory
  a named target is not the tree -- sibling_write_refusal
  this project is not the disk   -- outside_project_refusal

The second and third exist because of the same run. Asked whether an artifact
of ONE named target could live in another directory, a turn grepped, found the
same line in seven analogous files for seven other targets, and edited all
seven: similarity was read as instruction. Its build command then did not exist
at the root it guessed, so it searched the whole home directory, found a
build.sh in an unrelated repository, and read that project's scripts as if
they described this one.

Investigation is not bounded here: reading a sibling target to understand a
shared mechanism is how the mechanism is understood. Only WRITING to a sibling,
and SEARCHING outside the project, are.
"""

from __future__ import annotations

import os
import re
import shlex
from dataclasses import dataclass, field
from pathlib import Path

from task.classification import request_intent

# ---------------------------------------------------------------------------
# Scope anchors.

# The words a request names things with. Deliberately permissive: a token only
# ever matters when it is ALSO the distinguishing part of a file name in the
# tree, so ordinary words cost nothing.
_TOKEN_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]*[A-Za-z0-9]|[A-Za-z0-9]")

# The operator widened the scope in so many words. A target family named in
# the plural with a quantifier, or "everywhere": these, and only these, are
# permission to touch the siblings.
_BROADENED_RE = re.compile(
    r"\b(?:all|every|each)\s+(?:of\s+the\s+|the\s+)?(?:\w+[\s-]){0,2}?"
    r"(?:platforms?|targets?|boards?|variants?|configurations?|configs?|"
    r"modules?|machines?|architectures?|archs?|files?|places?|occurrences?|"
    r"instances?|backends?|drivers?|flavou?rs?|builds?)\b"
    r"|\beverywhere\b|\bacross\s+(?:the\s+)?(?:board|tree|codebase|repo)\b"
    r"|\b(?:toutes?|tous)\s+les\s+\w+|\bpartout\b"
    # An explicit grant beyond the named file outranks the family inference:
    # "you are authorized to modify the related bridge modules too".
    r"|\b(?:authori[sz]ed|allowed|permitted|free|may|can)\b(?!\s+(?:not|never)\b)"
    r"(?:\s+\S+){0,3}?\s+"
    r"(?:modify|change|edit|touch|update|create|add|write)\b(?:\s+\S+){0,4}?\s+"
    r"(?:related|other|sibling|neighbou?ring|adjacent|any|new)\s+(?:\S+\s+)?"
    r"(?:modules?|files?|sources?)\b"
    r"|\b(?:autoris[ée]e?s?|peux|pouvez)\b(?!\s+pas\b)(?:\s+\S+){0,3}?\s+"
    r"(?:modifier|changer|cr[ée]er|ajouter|toucher)\b(?:\s+\S+){0,4}?\s+"
    r"(?:modules?|fichiers?)\s+(?:voisins|li[ée]s|connexes|associ[ée]s)\b",
    re.I)

# Directory or file names that denote shared implementation by convention,
# not a member of a target family. A target called "common" is the place the
# named target's shared code lives.
_SHARED_NAMES = frozenset({"common", "shared", "generic", "default", "base",
                           "core", "include", "lib", "all", "util", "utils"})

# How many analogous entries make a family. Two could be a coincidence of
# naming; three is a pattern somebody set up.
_FAMILY_MIN = 3

# Where the harness writes the tool results of a turn into its own history.
# Anchors are read from the operator's words, not from what grep printed.
_HARNESS_SUFFIX = re.compile(r"\n\s*\[Tools executed during this turn", re.S)


def operator_text(text: str) -> str:
    """The operator's words, without the tool transcript history appends."""
    match = _HARNESS_SUFFIX.search(text or "")

    return (text or "")[:match.start()] if match else (text or "")


# Words that name nothing, whatever a tree calls its files.
_STOPWORDS = frozenset("""
a an and are as at be by can could do does for from have how i if in instead
is it its make me my no not of on or our please should so that the then this
to us we what when where which why will with would yes you
""".split())


def anchors(text: str) -> frozenset[str]:
    """The tokens a request could be naming a target with, case-folded."""
    return frozenset(token.casefold()
                     for token in _TOKEN_RE.findall(operator_text(text))
                     if len(token) > 1 and token.casefold() not in _STOPWORDS)


def broadened(text: str) -> bool:
    """Did the operator ask for the change on every member of a family?"""
    return bool(_BROADENED_RE.search(operator_text(text)))


# ---------------------------------------------------------------------------
# Paths the operator designated.
#
# An anchor is any word, so the word "events" in a request about
# bridge_subscriptions.py made that file the analogue of bridge_events.py.
# A path the operator wrote out and asked to change is not inferred: it is
# the target, and outranks the inference. Only a path with a directory
# counts -- a bare file name exists once per member of a family -- and only
# the path itself: its siblings stay under the inference.

_DESIGNATED_PATH = re.compile(r"/?(?:[\w.+@-]+/)+[\w.+@-]+")

_WRITE_VERBS = frozenset("""
modify modifies modified modifying edit edits edited editing change changes
changed changing fix fixes fixed fixing update updates updated updating patch
patches patched patching write writes rewrite rewrites rewriting refactor
refactors refactoring touch correct corrects corrected correcting implement
implements implementing add adds adding extend extends extending adjust
adjusts adjusting amend amends amending repair repairs repairing rework
reworks reworking create creates creating rename renames renaming delete
deletes deleting remove removes removing replace replaces replacing move
moves moving tweak tweaks tweaking alter alters altering improve improves
improving clean cleans cleaning complete completes completing finish finishes
put insert inserts inserting
modifie modifier modifiez corrige corriger corrigez ajoute ajouter ajoutez
change changer changez édite éditer éditez complète compléter complétez
crée créer créez supprime supprimer supprimez remplace remplacer remplacez
touche toucher touchez écris écrire écrivez implémente implémenter
implémentez adapte adapter adaptez modifié modifiée modifiés modifiées
corrigé corrigée corrigés corrigées édité éditée édités éditées
""".split())

# Words that grant writing as a state, not an action: "the authorised paths
# are", "x.py is writable". The grant holds to the end of its sentence -- "les
# chemins autorisés pour SE-07 sont a, b et c" -- unless a contrast ends it.

_GRANT_WORDS = frozenset("""
authorized authorised allowed permitted writable editable
autorise autoriser autorisez autorisé autorisée autorisés autorisées
""".split())

_FORBID_WORDS = frozenset("""
forbidden prohibited off-limits interdit interdite interdits interdites
""".split())

# Words after which a path is read, compared with or copied from, not changed.
_REFERENCE_WORDS = frozenset("""
see cf compare compared comparing like read reading look looking check
checking consult mirror mirrors mirroring match matching follow following
similar reference referencing use using based model example against versus vs
inspired per unlike inspect inspects inspecting read-only readonly reuse
reuses reusing reutilise réutilise réutiliser
voir vois comme lire lis compare comparer selon modèle exemple inspecte
inspecter inspectez consulte consulter lecture
""".split())

_NEGATIONS = frozenset("""
not no never without except excluding nor don't dont doesn't won't avoid
ne pas jamais sans sauf ni
""".split())

# Words that end the reach of a verb: what follows is another statement.
_CLAUSE_BREAKS = frozenset("""
but so that because since when while until unless if where which whereas
after before then also mais pour car quand si avant après puis lorsque
puisque où dont
""".split())

# Clause breaks that make what follows hypothetical: a path there is not
# asked for by a verb further on ("if the cap is in x.py and a change is
# needed, explain it").

_CONDITIONALS = frozenset("if unless when whether si quand lorsque".split())

# Clause breaks that also end a grant: what follows is set against it. A
# conditional ends one too.

_CONTRASTS = frozenset("""
but whereas however otherwise mais cependant toutefois sinon
""".split())

# What a negated verb after a path may take as its object and still mean
# that path: "x.py -- do not touch it".
_BACK_REFERENCES = frozenset("""
it them this that these those anything nothing here there its at in
le la les y rien
""".split())

_LEAVE_WORDS = frozenset({"leave", "laisse", "laisser", "laissez"})

# After a path, these words say it is to be left as it is.
_LEFT_ALONE = re.compile(r"^(?:\S+\s+){0,2}?(?:unchanged|untouched|intact|"
                         r"alone|as\s+is|tel\s+quel|inchangé)", re.I)

# After a path, these say it is only to be read.

_READ_ONLY = re.compile(r"^[(\[]?(?:read[-\s]?only|reference[-\s]only|"
                        r"for\s+reference|(?:en\s+)?lecture\s+seule|"
                        r"pour\s+r[ée]f[ée]rence)", re.I)

# What joins the paths of one list.

_LIST_WORDS = frozenset({"", ",", "&", "and", "or", "et", "ou", "as", "well"})

# A list item, and a heading: each starts a statement of its own.

_ITEM = re.compile(r"^\s*(?:[-*•+]|\d+[.)])\s")
_HEADING = re.compile(r"^\s*#")

# What a cue makes of the paths after it.
_WRITE, _REFERENCE, _PROHIBIT, _NEUTRAL = "write", "reference", "prohibit", ""

# How many words a negation reaches forward to a verb: "do not ever touch",
# but not "do not hesitate to fix".
_NEGATION_REACH = 2


# What wraps a word in prose: quotes, brackets, punctuation. A leading dot
# is kept -- it is part of ./x -- a trailing one ends the sentence.
_WRAPPING = "`'\"()[]{}<>,;:!?*"


def _bare(raw: str) -> str:
    return raw.lstrip(_WRAPPING).rstrip(_WRAPPING + ".")


def _path_word(word: str) -> str:
    """`word` as a path the operator wrote, or ""."""
    word = _bare(word)

    if "://" in word or not _DESIGNATED_PATH.fullmatch(word):
        return ""

    return word


def _ends_statement(raw: str) -> bool:
    return raw.rstrip("`'\")]}>*").endswith((".", ";", "!", "?"))


def _cue_word(raw: str) -> str:
    word = _bare(raw).casefold().replace("’", "'")

    return re.sub(r"^(?:n|l|d|t|j|s|m|c|qu)'", "", word)


def _lines(text: str):
    """The operator's words, and where each line starts.

    Returns (words, starts): starts maps the index of a line's first word to
    (blank line before, list item, heading).
    """
    words, starts, blank = [], {}, False

    for line in operator_text(text).splitlines():
        found = re.findall(r"\S+", line)

        if not found:
            blank = True
            continue

        item = _ITEM.match(line)

        if item:
            found = re.findall(r"\S+", line[item.end():]) or ["-"]

        starts[len(words)] = (blank, bool(item), bool(_HEADING.match(line)))
        words.extend(found)
        blank = False

    return words, starts


def _designations(text: str):
    """(path, cue) for every path in the operator's words, in order.

    Read left to right: a write verb makes the paths after it targets, a
    reference word makes them things to read, a negation before a verb (or
    directly before the path) makes them things not to touch. A clause
    break or the end of a sentence clears the cue. A path ahead of any cue
    takes the first cue after it in its clause ("x/y.py needs fixing").

    A blank line or a heading starts afresh. A list item is a statement of
    its own that takes the cue its list was introduced with: "Authorised
    files:" or "Ne pas modifier :" governs every item below it.
    """
    found = []
    cue, negated, grant, lead = _NEUTRAL, None, False, _NEUTRAL
    listing, conditional = False, False
    words, starts = _lines(text)

    for index, raw in enumerate(words):
        if index in starts:
            blank, item, heading = starts[index]

            # The cue a list's items take is the one its introduction ended
            # with: the last line before the first item.

            if item and not listing:
                lead = cue

            listing = item

            if item:
                cue, negated, grant = lead, None, lead != _NEUTRAL
            elif blank or heading:
                cue, negated, grant = _NEUTRAL, None, False

            conditional = conditional and not (item or blank or heading)

        path = _path_word(raw)
        word = _cue_word(raw)

        if path:
            state = _PROHIBIT if negated is not None and index - negated == 1 \
                else cue
            rest = " ".join(words[index + 1:index + 4])

            if _LEFT_ALONE.match(rest):
                state = _PROHIBIT
            elif state == _WRITE and _READ_ONLY.match(rest):
                state = _REFERENCE

            found.append([path, state, index, conditional])
        elif word in _NEGATIONS and not raw.endswith(","):
            negated = index
            cue = _NEUTRAL if cue != _PROHIBIT else cue
            grant = grant and cue == _PROHIBIT
        elif word in _WRITE_VERBS or word in _GRANT_WORDS:
            cue = _PROHIBIT if negated is not None \
                and index - negated <= _NEGATION_REACH else _WRITE
            grant, negated = word in _GRANT_WORDS, None
        elif word in _FORBID_WORDS:
            cue, negated, grant = _PROHIBIT, None, True
        elif word in _REFERENCE_WORDS:
            cue, negated, grant = _REFERENCE, None, False
        elif word in _LEAVE_WORDS:
            cue, negated, grant = _PROHIBIT, None, False
        elif word in _CONTRASTS or word in _CONDITIONALS \
                or (word in _CLAUSE_BREAKS and not grant):
            cue, negated, grant = _NEUTRAL, None, False

        if word in _CONDITIONALS:
            conditional = True
        elif word in _CLAUSE_BREAKS or word in _WRITE_VERBS:
            conditional = False

        if negated is not None and index - negated > _NEGATION_REACH:
            negated = None

        if _ends_statement(raw):
            cue, negated, grant = _NEUTRAL, None, False
            conditional = False

    for item in found:
        if item[1] == _NEUTRAL and not item[3] \
                and not _ends_statement(words[item[2]]):
            item[1] = _trailing_cue(words, starts, item[2])

    return [(path, state) for path, state, _, _ in found]


def _trailing_cue(words, starts, index) -> str:
    """The cue a path ahead of any takes from the rest of its clause.

    Further paths are part of the same list while only list words join them:
    "a/x.py, a/y.py and a/z.py are authorised" designates all three, "move
    a/x.py into a/y.py and fix it" only the last.
    """
    negated, listing = None, True

    for position in range(index + 1, len(words)):
        if position in starts and any(starts[position]):
            return _NEUTRAL

        raw = words[position]
        word = _cue_word(raw)

        if negated is not None and position - negated > _NEGATION_REACH:
            return _NEUTRAL

        if word in _WRITE_VERBS or word in _GRANT_WORDS:
            if negated is None:
                return _WRITE

            # "x.py: do not touch it" forbids x.py; "x.py, without changing
            # what the model reads" forbids something else, named after the
            # verb.
            following = (_cue_word(words[position + 1])
                         if position + 1 < len(words) and not _ends_statement(raw)
                         else "")

            return (_PROHIBIT if not following or following in _BACK_REFERENCES
                    else _NEUTRAL)

        if word in _FORBID_WORDS:
            return _PROHIBIT

        if _path_word(raw):
            if not listing:
                return _NEUTRAL
        elif word in _NEGATIONS and not raw.endswith(","):
            negated = position
        elif word in _REFERENCE_WORDS or word in _CLAUSE_BREAKS:
            return _NEUTRAL

        listing = listing and (bool(_path_word(raw)) or word in _LIST_WORDS)

        # A comma after the path's own words closes its clause: in "reuse
        # x.py and its config, do not add a loop" the negated verb has an
        # object of its own. "x.py, do not touch it" still binds: there the
        # comma is on the path.
        if _ends_statement(raw) or (raw.endswith(",") and not _path_word(raw)):
            return _NEUTRAL

    return _NEUTRAL


def _canonical(root: str, path: str, *, follow: bool = False) -> str:
    """The one name `path` has in the project, or "" if it has none.

    The directories are resolved, so `./a/../b/x` and an absolute spelling
    meet; the file itself is not, so a link cannot stand for its target, and
    a link names nothing. A path outside the project or a word with shell
    syntax in it (glob, variable, home) names nothing either.

    `follow` resolves the file too: what a prohibition names is the file
    behind every spelling of it, links included.
    """
    if not root or not path or any(char in path for char in "*?[]$~{}"):
        return ""

    base = os.path.realpath(root)
    full = os.path.normpath(path if os.path.isabs(path)
                            else os.path.join(root, path))

    if follow:
        key = os.path.realpath(full)
    elif os.path.islink(full):
        return ""
    else:
        key = os.path.join(os.path.realpath(os.path.dirname(full)),
                           os.path.basename(full))

    if not key.startswith(base.rstrip("/") + "/"):
        return ""

    return key


def designated_paths(text: str, root: str) -> tuple[frozenset[str], frozenset[str]]:
    """(paths to change, paths not to touch), as the operator wrote them.

    A path both asked for and forbidden is forbidden. A path only read,
    compared or quoted as an example is in neither.
    """
    writes, prohibited = set(), set()

    for path, state in _designations(text):
        if state == _WRITE:
            writes.add(_canonical(root, path))
        elif state == _PROHIBIT:
            prohibited.add(_canonical(root, path, follow=True))

    # A path asked for and forbidden is forbidden, whichever spelling it had.
    writes = {key for key in writes
              if key and _canonical(root, key, follow=True) not in prohibited}

    return frozenset(writes), frozenset(prohibited - {""})


@dataclass(frozen=True)
class RequestScope:
    """What this turn asked about, in the tree it runs in."""

    root: str = ""
    text: str = ""
    anchors: frozenset[str] = field(default_factory=frozenset)
    broadened: bool = False
    extra_roots: tuple[str, ...] = ()
    # The workspace's own name and every declared project id, case-folded:
    # words that name a project, never one file of it.
    referents: frozenset[str] = field(default_factory=frozenset)
    # The exact paths the operator asked to change, and those they forbade
    # (designated_paths), as _canonical names them.
    designated: frozenset[str] = field(default_factory=frozenset)
    prohibited: frozenset[str] = field(default_factory=frozenset)

    @classmethod
    def of(cls, current: str, *, previous: str = "", root: str = "",
           extra_roots=(), referents=()) -> "RequestScope":
        """The scope of the current turn.

        A follow-up that only says "yes, do it" names nothing: what it agrees
        to was named by the turn before, so that turn's anchors carry. Any
        other turn stands on its own words -- the previous question is not a
        second instruction.
        """
        current = operator_text(current)
        words = current

        if previous and request_intent.follow_up(current):
            words = operator_text(previous) + "\n" + current

        designated, prohibited = designated_paths(words, str(root or ""))

        return cls(root=str(root or ""), text=words, anchors=anchors(words),
                   broadened=broadened(words),
                   extra_roots=tuple(str(item) for item in extra_roots or ()),
                   referents=frozenset(str(item).casefold() for item in referents or ()),
                   designated=designated, prohibited=prohibited)

    @property
    def roots(self) -> tuple[str, ...]:
        return tuple(item for item in (self.root, *self.extra_roots) if item)


def _split_name(name: str) -> tuple[str, str]:
    """(stem, extension) of a directory entry; directories have no extension."""
    stem, dot, ext = name.partition(".")

    return (stem, dot + ext) if stem else (name, "")


def _entries(directory: Path):
    try:
        return [entry for entry in os.scandir(directory)
                if not entry.name.startswith(".")]
    except OSError:
        return []


def _affix(sibling: str, anchor: str, candidate: str):
    """(head, tail) when `candidate` is `sibling` with `anchor` swapped out.

    alpha.cfg   -> beta.cfg          ("", ".cfg")
    a_guest.cfg -> b_x_guest.cfg     ("", "_guest.cfg")
    net-x.mk    -> app.mk            None: the rest of the name differs too
    """
    at = sibling.casefold().find(anchor)

    if at < 0:
        return None

    head, tail = sibling[:at].casefold(), sibling[at + len(anchor):].casefold()
    member = _member(candidate, head, tail)

    # The member must be a name in its own right, and not the anchor wearing
    # a suffix: "alpha_guest" is a variant of "alpha", not a sibling.
    if not member or anchor in member \
            or re.fullmatch(r"[a-z0-9][a-z0-9_-]*", member) is None:
        return None

    return head, tail


def _member(name: str, head: str, tail: str) -> str:
    """The part of `name` that differs within the family, or ""."""
    name = name.casefold()

    if len(name) <= len(head) + len(tail) \
            or not (name.startswith(head) and name.endswith(tail)):
        return ""

    return name[len(head):len(name) - len(tail)]


def _children(path: str) -> frozenset[str]:
    return frozenset(entry.name for entry in _entries(Path(path)))


def _alike(first: str, second: str) -> bool:
    """Do two directories hold the same kind of thing?

    Two members of one family are laid out alike -- each target directory
    carries the same handful of files. A directory that merely sits next to
    one is not its analogue: a project's build/ is not a sibling of its
    linux/ because both are top-level names. Nor are two directories that
    share only sub-directories: BitBake layers all hold classes/ and conf/,
    and what makes each one is its own recipes-<name>/. Targets share files.
    """
    a, b = _children(first), _children(second)

    if not a or not b:
        return False

    shared = a & b

    if not any(os.path.isfile(os.path.join(first, name)) for name in shared):
        return False

    return len(shared) * 2 >= len(a | b)


def _sibling_of(directory: Path, component: str, scope: RequestScope,
                places: frozenset[str] = frozenset()):
    """The anchor-bearing entry `component` is an analogue of, or None.

    `places` are words that name where the target is rather than which file
    it is: the project and the directories on the target's own path. Such a
    word does not make a file of the same stem the named target ("the driver
    used by alpha" is not about alpha.h); naming that file in full does.
    """
    stem, ext = _split_name(component)

    if stem.casefold() in _SHARED_NAMES:
        return None

    path = directory / component
    candidate_is_dir = path.is_dir() or (not path.exists() and not ext)
    analogous = [entry for entry in _entries(directory)
                 if entry.name != component
                 and entry.is_dir() == candidate_is_dir
                 and _split_name(entry.name)[1] == ext]

    if len(analogous) + 1 < _FAMILY_MIN:
        return None

    for entry in analogous:
        entry_stem = _split_name(entry.name)[0].casefold()

        # Only a whole segment of the neighbour's name is an anchor: "a"
        # inside "bsp-linux" names nothing.
        segments = set(re.split(r"[_.-]", entry_stem)) | {entry_stem}

        for anchor in scope.anchors & segments:
            if anchor in places and not entry.is_dir() \
                    and entry.name.casefold() not in scope.anchors:
                continue

            affix = _affix(entry.name, anchor, component)

            if affix is None:
                continue

            # A request that names two members of a family is not narrowed
            # to either: it spans the family. "move it from a/x to b/y" names
            # the layers a and b as places, and neither is a target. Unless
            # the operator wrote out the paths to change: then the request is
            # narrowed to them, and two words of the family span nothing.
            members = {_member(item.name, *affix) for item in analogous}
            members.add(_member(component, *affix))

            if not scope.designated and len(scope.anchors & members) > 1:
                continue

            # Directories are a family only when they hold the same kind of
            # content: meta-a and meta-b are two layers, not two targets, and
            # a name shared around them is not a reason to call them one.
            if candidate_is_dir and not _alike(entry.path, str(path)):
                continue

            return entry.name, anchor

    return None


def _designated_sibling(directory: Path, component: str, scope: RequestScope):
    """The designated entry `component` is an analogue of, or None.

    Once the operator wrote out the files to change, a family that holds one
    of them is judged against it, not against the words of the request:
    "events" in a request about bridge_subscriptions.py does not make
    bridge_events.py a target too.
    """
    prefix = str(directory).rstrip("/") + "/"
    named = {key[len(prefix):].split("/")[0] for key in scope.designated
             if key.startswith(prefix)}

    if not named or component in named:
        return None

    stem, ext = _split_name(component)

    if stem.casefold() in _SHARED_NAMES:
        return None

    path = directory / component
    candidate_is_dir = path.is_dir() or (not path.exists() and not ext)
    analogous = [entry for entry in _entries(directory)
                 if entry.name != component
                 and entry.is_dir() == candidate_is_dir
                 and _split_name(entry.name)[1] == ext]

    if len(analogous) + 1 < _FAMILY_MIN:
        return None

    for entry in analogous:
        if entry.name not in named:
            continue

        for segment in set(re.split(r"[_.-]", _split_name(entry.name)[0].casefold())):
            affix = _affix(entry.name, segment, component) if segment else None

            if affix is None:
                continue

            # Files sharing only an extension are a directory, not a family:
            # naming src/main.c says nothing about src/parser.c. Directories
            # are a family when laid out alike.
            if candidate_is_dir:
                if not _alike(entry.path, str(path)):
                    continue
            elif affix == ("", ext.casefold()):
                continue

            return entry.name, segment

    return None


def sibling_write_refusal(scope: RequestScope | None, target: str) -> str:
    """Why a write to `target` is outside what the turn asked for, or "".

    A shared file the named target depends on passes: nothing in its name is
    the analogue of an anchor. A file whose name is another member of the
    family the anchor belongs to is refused, unless the operator widened the
    request to the whole family. The refusal is not permanent: a write that
    states in `scope_reason` why the named target cannot be changed without
    it (a shared source that would otherwise leave the tree inconsistent) is
    recorded and let through by the caller.
    """
    if scope is None or scope.broadened or not scope.anchors or not target:
        return ""

    if _canonical(scope.root, target) in scope.designated:
        return ""

    root = Path(scope.root or ".")
    path = Path(target)

    if not path.is_absolute():
        path = root / path

    try:
        relative = path.resolve(strict=False).relative_to(root.resolve())
    except (ValueError, OSError):
        return ""

    directory = root.resolve()
    places = scope.referents | {part.casefold() for part in relative.parts[:-1]}

    for component in relative.parts:
        found = _designated_sibling(directory, component, scope)

        if found is not None:
            return (
                f"the operator named '{found[0]}' to change, and "
                f"'{relative}' is another member of its family. Naming one "
                f"file is not permission to change its siblings: keep the "
                f"change on the files named. If this file genuinely has to "
                f"change for them to work -- a shared source that would "
                f"otherwise leave the tree inconsistent or unbuildable -- "
                f"call again with scope_reason saying exactly why. If the "
                f"user wants it changed too, that is theirs to ask for: name "
                f"it in your answer instead.")

        found = _sibling_of(directory, component, scope, places)

        if found is not None:
            neighbour, anchor = found

            return (
                f"the request is about '{anchor}', and '{relative}' belongs to "
                f"another member of the same family ('{component}' is the "
                f"analogue of '{neighbour}'). A similar line in a sibling is "
                f"not a reason to change it: keep the change on '{anchor}'. "
                f"If this file genuinely has to change for '{anchor}' to work "
                f"-- a shared source that would otherwise leave the tree "
                f"inconsistent or unbuildable -- call again with scope_reason "
                f"saying exactly why. If the user wants every target changed, "
                f"that is theirs to ask for: name the other files in your "
                f"answer instead.")

        directory = directory / component

    return ""


def prohibited_write_refusal(scope: RequestScope | None, target: str) -> str:
    """Why `target` is one the operator said not to change, or "".

    Not lifted by "all files" nor by a scope_reason: the operator named this
    file and said no.
    """
    if scope is None or not scope.prohibited or not target:
        return ""

    if _canonical(scope.root, target, follow=True) not in scope.prohibited:
        return ""

    return (f"the operator said not to change '{target}' in this request. "
            f"Leave it as it is, and say in your answer what would have to "
            f"change there and why.")


# ---------------------------------------------------------------------------
# Shell writes.

# Programs whose file operands are what they write. The destination of cp,
# mv, install and ln is the last operand; every other operand of these is a
# target in its own right.
_LAST_OPERAND_WRITERS = frozenset({"cp", "mv", "install", "ln", "rsync"})
_ALL_OPERAND_WRITERS = frozenset({"rm", "rmdir", "touch", "mkdir", "truncate",
                                  "chmod", "chown", "tee", "unlink", "shred"})

# An interpreter handed its program inline: what it writes is not visible to
# any parser here. It is judged by the paths its text mentions.
_INLINE_CODE = {"python": {"-c"}, "python3": {"-c"}, "perl": {"-e", "-i", "-pi",
                "-pie", "-ne"}, "ruby": {"-e"}, "node": {"-e"},
                "sh": {"-c"}, "bash": {"-c"}, "zsh": {"-c"}, "awk": set(),
                "gawk": set()}
_REDIRECT = re.compile(r"^\d*>{1,2}\|?(.*)$")


def _shell_destinations(argv):
    """The paths one shell stage writes, as far as its words say."""
    binary = Path(argv[0]).name
    operands = [arg for arg in argv[1:] if not arg.startswith("-")]
    found = []

    for index, arg in enumerate(argv):
        match = _REDIRECT.match(arg)

        if match and index:
            target = match.group(1) or (argv[index + 1]
                                        if index + 1 < len(argv) else "")

            if target and not target.startswith("&"):
                found.append(target)

    if binary in _LAST_OPERAND_WRITERS and len(operands) >= 2:
        found.append(operands[-1])
        if binary == "mv":
            found.extend(operands[:-1])    # a move also writes its source away
    elif binary in _ALL_OPERAND_WRITERS:
        found.extend(operands[1:] if binary in {"chmod", "chown"} else operands)
    elif binary == "sed" and any(arg.startswith("-i") or arg == "--in-place"
                                 for arg in argv[1:]):
        found.extend(operands[1:])
    elif binary == "dd":
        found.extend(arg[3:] for arg in argv[1:] if arg.startswith("of="))

    return [item for item in found if item and not item.startswith("/dev/")]


def _opaque(argv):
    binary = Path(argv[0]).name.rstrip("0123456789.") or Path(argv[0]).name
    flags = _INLINE_CODE.get(Path(argv[0]).name, _INLINE_CODE.get(binary))

    if flags is None:
        return False

    return not flags or any(arg in flags or (binary == "perl"
                                             and arg.startswith("-i"))
                            for arg in argv[1:])


def _expand_in(scope: RequestScope, token: str) -> list[str]:
    """`token` as the project paths it denotes: globs expanded, or itself."""
    if not any(char in token for char in "*?["):
        return [token]

    import glob

    base = scope.root or "."
    pattern = token if token.startswith("/") else os.path.join(base, token)

    return sorted(glob.glob(pattern))[:200] or [token]


# A safety scan is the gate a command passes before it runs, so it cannot
# spend unbounded time on a tree it would be refused over anyway: `find /`
# once held a turn for minutes before the command was denied for another
# reason. Two bounds on every walk a scan performs, both checked as entries
# arrive, not after the walk returns.

# Entries a walk may visit before it is cut. Visited, not matched: a -name
# pattern that matches nothing would otherwise hide a large tree.
_SCAN_MAX_ENTRIES = 100_000

# Wall seconds a walk may take. The entry bound protects a slow cache; this
# one protects a fast disk whose entries arrive before any count would.
_SCAN_MAX_SECONDS = 0.5

# A directory a scan could not list in full: the writer it feeds cannot be
# named, so the command is refused. The cut is not a path and is named in a
# target list by this marker, one per cut directory; every caller of
# shell_write_targets checks for it before judging the list.
_SCAN_CUT = "\x01scan-cut\x01"


def _scan_cut(directory: str) -> str:
    return f"{_SCAN_CUT}{directory}"


def scan_cut(target) -> str | None:
    """The directory a target list names as a cut scan, or None."""
    if isinstance(target, str) and target.startswith(_SCAN_CUT):
        return target[len(_SCAN_CUT):]

    return None


def scan_cut_refusal(target) -> str:
    """Why a command whose writes cannot be named is refused, or ""."""
    directory = scan_cut(target)

    if directory is None:
        return ""

    return (f"the command's writes could not be checked: {directory} holds "
            "too many entries to tell what this command writes, so it is "
            "refused. Name a narrower directory.")


def _children_matching(scope: RequestScope, path: str, patterns):
    """The entries under a directory a find over it could hand to a writer.

    At any depth, as find walks: `find board -name post_image.sh | xargs
    sed -i` reaches board/<platform>/post_image.sh, two levels down.

    The traversal is incremental and bounded, and both bounds are enforced
    as entries arrive: os.walk buffers a whole directory into a list before
    the caller sees it, so one huge directory is listed in full however
    tight the bound. A tree too large to list, or one that cannot be listed
    at all, is returned cut -- judged on a partial list, a write the scan
    never reached would pass, and an incomplete list is not a judgement.
    """
    import fnmatch
    import stat
    import time

    full = path if os.path.isabs(path) else os.path.join(scope.root or ".", path)

    # The kind of the starting directory is classified explicitly: an
    # absent path or an ordinary non-directory is nothing to walk, but any
    # other error (permission, I/O) leaves the list unknown, and an unknown
    # list is a cut, not a False that hides behind os.path.isdir.
    #
    # The kind is asked with the symlink followed: a starting directory
    # named through a link -- os.walk opened its root through the link --
    # is walked through it, and the entries under the target take part in
    # the judgement.
    #
    # A link whose target is absent is a case apart, not the plain absent
    # path above: os.stat also raises FileNotFoundError for it, and the
    # link's target may exist but be unreadable or unresolved here. A
    # link is therefore classified before it is followed: the genuinely
    # absent path keeps the empty expansion; the link whose target cannot
    # be known marks the scan cut, never a quiet empty listing.
    if os.path.islink(full):
        try:
            target = os.path.realpath(full)
        except OSError:
            return [_scan_cut(full)]

        # A starting link is opened only where the scan is allowed to
        # look: its canonical destination must sit in an authorised root.
        # A destination elsewhere is refused, and one that cannot be
        # resolved at all is uncertain, which is also a cut. Nothing
        # under the root descends a link, so this is the only place a
        # link can lead the walk anywhere.
        if not _inside(target, (os.path.realpath(item)
                                for item in scope.roots)):
            return [_scan_cut(full)]

        # The target of a link that resolves inside the roots is still
        # not known until it can be opened: a link to a path that is
        # absent there, or to one that cannot be opened, leaves the list
        # unknown -- a cut, not an empty listing.
        try:
            mode = os.stat(target).st_mode
        except OSError:
            return [_scan_cut(full)]

        if not stat.S_ISDIR(mode):
            return []
    else:
        try:
            mode = os.stat(full).st_mode
        except FileNotFoundError:
            return []
        except OSError:
            return [_scan_cut(full)]

        if not stat.S_ISDIR(mode):
            return []

    found = []
    deadline = time.monotonic() + _SCAN_MAX_SECONDS

    # An explicit stack, so every entry is seen at the moment it arrives
    # and the bounds below can stop the scan before the next directory is
    # opened. os.walk is left behind for exactly that reason.
    pending = [full]
    visited = 0

    while pending:
        # The deadline is checked before each directory is opened, so even
        # empty directories -- which list no entry to trip the check --
        # cannot carry a walk past the bound.
        if time.monotonic() > deadline:
            return [_scan_cut(full)]

        directory = pending.pop()
        subdirectories, files = [], []

        try:
            with os.scandir(directory) as entries:
                for entry in entries:
                    # The bounds are checked per entry, as it arrives: a
                    # single directory of any size is cut mid-listing, and
                    # the next directory is never opened past them.
                    visited += 1

                    if visited > _SCAN_MAX_ENTRIES \
                            or time.monotonic() > deadline:
                        return [_scan_cut(full)]

                    # A stat that fails leaves the entry's kind unknown:
                    # the list is incomplete, and an incomplete list is a
                    # cut, not a file quietly counted as one or the other.
                    try:
                        is_dir = entry.is_dir(follow_symlinks=False)
                    except OSError:
                        return [_scan_cut(full)]

                    if is_dir:
                        # Hidden directories are not entered and not
                        # matched, as the walk they replace pruned them;
                        # hidden files stay matchable, as its listing kept
                        # them.
                        if not entry.name.startswith("."):
                            subdirectories.append(entry.name)
                    else:
                        files.append(entry.name)
        except OSError:
            # The listing cannot be finished: the entries under this
            # directory cannot be named, so the scan is cut, not shortened.
            return [_scan_cut(full)]

        for name in files:
            if not patterns or any(fnmatch.fnmatch(name, pattern)
                                   for pattern in patterns):
                found.append(os.path.join(directory, name))

        for name in subdirectories:
            if not patterns or any(fnmatch.fnmatch(name, pattern)
                                   for pattern in patterns):
                found.append(os.path.join(directory, name))

            pending.append(os.path.join(directory, name))

    # The deadline holds for the completed listing too: a walk that ended
    # just past it took longer than a gate may spend, and its list is
    # returned cut like any other that exceeded the bound.
    if time.monotonic() > deadline:
        return [_scan_cut(full)]

    return found


def _writes_fed(argv) -> bool:
    """A writer whose files arrive from stdin or from find: xargs, -exec."""
    words = [Path(arg).name for arg in argv]

    if words[0] == "xargs" or "-exec" in argv or "-execdir" in argv:
        rest = argv[1:]

        return any(Path(arg).name in (_ALL_OPERAND_WRITERS
                                      | _LAST_OPERAND_WRITERS | {"sed", "perl"})
                   for arg in rest) and (
            "-i" in rest or any(arg.startswith("-i") for arg in rest)
            or any(Path(arg).name in _ALL_OPERAND_WRITERS
                   | _LAST_OPERAND_WRITERS for arg in rest))

    return False


def _walked_consumed(argv) -> bool:
    """Whether `argv`'s targets include the walked list rather than `mentioned`.

    The loop adds `walked` (not `mentioned`) only for a stage that both enters
    the run-time-destination branch and is fed. That is the only way the walk's
    result can reach a verdict, so it is the only reason to run the walk at all.
    Mirrors that branch exactly: change one, change both.
    """
    destinations = _shell_destinations(argv)
    fed = _writes_fed(argv) or any("{}" in item for item in destinations)

    if not fed:
        return False

    return _runtime_destination(argv, destinations)


def _runtime_destination(argv, destinations=None) -> bool:
    """Whether `argv` writes to a destination only known at run time.

    The loop's entry into the run-time-destination branch: an opaque writer,
    a destination holding `$` or `{}`, or a fed writer that names no file of
    its own. The walked or mentioned list then stands in for what it could
    touch. `destinations` is re-derived when left unset.
    """
    if destinations is None:
        destinations = _shell_destinations(argv)

    return _opaque(argv) or any("$" in item or "{}" in item
                                for item in destinations) or (
        _writes_fed(argv) and not destinations)


_WORD_PATH = re.compile(r"[\w./-]*/[\w./-]+|[\w-]+\.[A-Za-z]\w{0,6}")


def _stage_directories(stages, start: str) -> list[str]:
    """The directory each stage runs in: `start`, moved by every `cd`."""
    directories = []
    directory = start

    for argv in stages:
        directories.append(directory)

        if Path(argv[0]).name in ("cd", "pushd") and len(argv) > 1 \
                and "$" not in argv[1] and argv[1] != "-":
            directory = os.path.normpath(os.path.join(directory, _expand(argv[1])))

    return directories


def _at(directory: str, token: str) -> str:
    """A path operand as the stage running in `directory` means it.

    A redirection written against its file (`>>x`) and dd's `of=x` keep
    their prefix. A word that is not a path -- inline code, quoted text --
    is left as it is.
    """
    redirect = _REDIRECT.match(token)

    if redirect:
        target = redirect.group(1)

        if not target or target.startswith("&"):
            return token

        return token[:len(token) - len(target)] + _at(directory, target)

    if token.startswith("of="):
        return "of=" + _at(directory, token[3:])

    if (not token or token.startswith(("/", "$", "~", "-", ">", "<"))
            or re.search(r"[\s'\"()=;]", token)):
        return token

    return os.path.join(directory, token)


_VARIABLE = re.compile(r"\$(?:\{(\w+)\}|(\w+))")
_LITERAL_ASSIGNMENT = re.compile(r"^([A-Za-z_]\w*)=([^$`]*)$")


def _with_assignments(stages):
    """Each stage with the variables assigned literally before it substituted.

    `F=board/x; echo P >> $F` writes board/x. A value the command computes is
    left as `$F`, which counts as a destination known only at run time.
    """
    values = {}
    found = []

    for argv in stages:
        argv = [_VARIABLE.sub(lambda match: values.get(match.group(1) or match.group(2),
                                                       match.group(0)), token)
                for token in argv]

        for token in (argv[1:] if argv[0] in ("export", "local", "readonly") else argv):
            assignment = _LITERAL_ASSIGNMENT.match(token)

            if not assignment:
                break

            values[assignment.group(1)] = assignment.group(2)

        found.append(argv)

    return found


def _copied_into(argv) -> list[str]:
    """What `cp src dir/` writes: dir/src's name, not the directory."""
    if Path(argv[0]).name not in ("cp", "mv", "install"):
        return []

    operands = [arg for arg in argv[1:] if not arg.startswith("-")]

    if len(operands) < 2 or not (operands[-1].endswith("/") or os.path.isdir(operands[-1])):
        return []

    return [os.path.join(operands[-1], os.path.basename(source.rstrip("/")))
            for source in operands[:-1]]


def shell_write_targets(command: str, scope: RequestScope, cwd: str | None = None) -> list[str]:
    """Every path a shell command may write: a redirection, the destination
    of cp/mv/install/ln, the operands of rm/touch/mkdir/tee/truncate/sed -i.
    An interpreter given its program inline (python -c, perl -i, sh -c, awk)
    cannot be parsed for its writes, so every path its text mentions counts
    as one -- and so does every path a command names when its destination is
    only decided at run time (`$f` in a loop, `find -exec ... {}`, xargs).

    A relative operand is taken from the directory its stage runs in: `cwd`
    (where the session stands, or the command's workdir), moved by every
    `cd` before it. Read from the project root instead, `cd board && echo >
    rpi4/x` wrote to a sibling the same redirect by full path could not.
    """
    if not command:
        return []

    words = _with_assignments(list(_split_stages(command)))
    patterns = [argv[index + 1] for argv in words
                for index, arg in enumerate(argv[:-1])
                if arg in ("-name", "-iname")]
    directories = _stage_directories(words, cwd or scope.root or ".")
    stages = [[argv[0]] + [token if index and argv[index - 1] in ("-name", "-iname")
                           else _at(directory, token)
                           for index, token in enumerate(argv) if index]
              for argv, directory in zip(words, directories)]
    # What the whole command names, globs expanded in the project: the
    # candidates when a write's destination is only known at run time. A
    # directory a stage only enters (`cd`) is where it runs, not a file it
    # names. What lies inside a named directory is reached only by a writer
    # fed from a walk of it (find -exec, xargs): counted for every unknown
    # destination, `cd root && build.sh > $LOG` was refused for the first
    # generated file the walk of the whole project met.
    mentioned = [path for argv in stages if Path(argv[0]).name not in ("cd", "pushd")
                 for token in argv[1:] for path in _expand_in(scope, token)]
    # A walk names what a writer fed from a walk could write. It is the
    # expensive step a command pays before it is authorised, so it runs only
    # when its result can change the verdict -- i.e. some stage actually
    # consumes the walked list (a writer fed by find/xargs, or an opaque
    # writer whose destination it leaves to the walk). `ls /` and `grep -r x
    # /usr` pay nothing: their stages write nothing, or what they write is
    # already named. A cut walk names its directory in the list it returns;
    # the caller refuses the command on it (scan_cut_refusal).
    needs_walk = any(_walked_consumed(argv) for argv in stages)
    walked = mentioned if not needs_walk else mentioned + [
        path for item in list(mentioned)
        for path in _children_matching(scope, item, patterns)]
    targets = []

    for argv in stages:
        destinations = _shell_destinations(argv)
        targets += [path for item in destinations for path in _expand_in(scope, item)]
        targets += _copied_into(argv)
        fed = _writes_fed(argv) or any("{}" in item for item in destinations)

        if _runtime_destination(argv, destinations):
            targets += walked if fed else mentioned
            targets += _WORD_PATH.findall(" ".join(argv[1:]))

    return list(dict.fromkeys(targets))


def shell_overwrite_targets(command: str, scope: RequestScope,
                            cwd: str | None = None) -> list[str]:
    """The files a shell command writes by name: a redirection, tee,
    truncate, dd of=, and the destination of cp, install, ln and rsync (a
    directory's entry named after each source). A destination only decided
    at run time is "$" in the result: what it reaches cannot be read."""
    if not command:
        return []

    words = _with_assignments(list(_split_stages(command)))
    directories = _stage_directories(words, cwd or scope.root or ".")
    found = []

    # Scratch is no start file: /tmp, and a directory mktemp made.

    scratch = re.findall(r"\b([A-Za-z_]\w*)=[\"']?(?:\$\(mktemp\b|/tmp/)", command)

    def at_scratch(target):
        return target.startswith("/tmp/") or any(
            re.search(rf"(?:^|/)[\"']?\$\{{?{name}\b", target) for name in scratch)

    # Where a `cd` to a name read at run time leads is not known here: a
    # patch run after it changes files that cannot be named.

    entered = "known"

    for argv, directory in zip(words, directories):
        binary = Path(argv[0]).name
        operands = [arg for arg in argv[1:] if not arg.startswith("-")]

        if binary in ("cd", "pushd") and operands and re.search(r"[$`]", operands[0]):
            entered = "scratch" if at_scratch(operands[0]) else "unknown"

        named = [target for target in _shell_destinations(argv)
                 if binary not in ("rm", "rmdir", "unlink", "touch", "mkdir", "chmod",
                                   "chown", "shred", "mv")]

        if binary in ("cp", "install", "ln", "rsync") and len(operands) >= 2:
            destination = _at(directory, operands[-1])

            if os.path.isdir(destination):
                named = [target for target in named if target != operands[-1]]
                found += [os.path.join(destination, os.path.basename(source.rstrip("/")))
                          for source in operands[:-1]]

        for target in named:
            if at_scratch(target):
                continue

            found.append("$" if "$" in target or "`" in target else _at(directory, target))

        if binary == "patch" and entered == "unknown":
            found.append("$")
        elif binary == "patch" and entered == "known" and not directory.startswith("/tmp"):
            found += _patched_files(argv, directory)

    return list(dict.fromkeys(found))


def _patched_files(argv, directory):
    """The files a `patch` run changes, read from its diff: "$" when the
    diff or the files cannot be read, none for a dry run."""
    if "--dry-run" in argv:
        return []

    strip, source, named = 0, "", []
    index = 1

    while index < len(argv):
        arg = argv[index]
        value = argv[index + 1] if index + 1 < len(argv) else ""

        if arg in ("-d", "--directory"):
            directory, index = _at(directory, value), index + 2
            continue

        if arg in ("-i", "--input", "<"):
            source, index = value, index + 2
            continue

        if arg.startswith("--input="):
            source = arg.split("=", 1)[1]
        elif arg.startswith("--directory="):
            directory = _at(directory, arg.split("=", 1)[1])
        elif re.fullmatch(r"-p\d+", arg):
            strip = int(arg[2:])
        elif arg in ("-p", "--strip") and value.isdigit():
            strip, index = int(value), index + 2
            continue
        elif not arg.startswith("-"):
            named.append(arg)

        index += 1

    if named:
        return [_at(directory, named[0])]

    if not source or "$" in source:
        return ["$"]

    try:
        with open(_at(directory, source), encoding="utf-8", errors="replace") as handle:
            lines = handle.read(4_000_000).splitlines()
    except OSError:
        return ["$"]

    found = []

    for previous, line in zip([""] + lines, lines):
        if not line.startswith("+++ ") or not previous.startswith("--- "):
            continue

        name = line[4:].split("\t")[0].strip()

        if name == "/dev/null":
            name = previous[4:].split("\t")[0].strip()

        parts = name.split("/")[strip:]

        if parts:
            found.append(_at(directory, "/".join(parts)))

    return found


def shell_removal_targets(command: str, scope: RequestScope, cwd: str | None = None) -> list[str]:
    """The paths a command removes by name: rm, rmdir and unlink operands,
    and the start points of a find that deletes. A subset of
    shell_write_targets, judged as deletions (target_policy, provenance)."""
    if not command:
        return []

    words = _with_assignments(list(_split_stages(command)))
    directories = _stage_directories(words, cwd or scope.root or ".")
    found = []

    for argv, directory in zip(words, directories):
        name = Path(argv[0]).name

        if name in ("rm", "rmdir", "unlink"):
            found += [_at(directory, arg) for arg in argv[1:] if not arg.startswith("-")]
        elif name == "find" and ("-delete" in argv or any(
                argv[index] == "-exec" and index + 1 < len(argv) and argv[index + 1] in ("rm", "rmdir")
                for index in range(len(argv)))):
            starts = []

            for arg in argv[1:]:
                if arg.startswith(("-", "(", "!")):
                    break

                starts.append(_at(directory, arg))

            found += starts

    return list(dict.fromkeys(found))


def shell_write_refusal(command: str, scope: RequestScope | None,
                        cwd: str | None = None) -> str:
    """Why this command writes outside the requested target, or "".

    The same judgement as sibling_write_refusal, applied to every path the
    command writes (shell_write_targets). Builds and tests name no sibling
    destination and pass.
    """
    judged = scope is not None and not scope.broadened and bool(scope.anchors)

    if scope is None or not command:
        return ""

    targets = shell_write_targets(command, scope, cwd)

    # An unfinished scan refuses the command whoever's scope it is: the
    # writes cannot be named, so they cannot be judged, and a broadened or
    # anchorless scope is not a scan that succeeded. The check stands
    # before every judgement below, which such a scope may skip.
    for target in targets:
        cut = scan_cut_refusal(target)

        if cut:
            return cut

    if not (judged or scope.prohibited):
        return ""

    for target in targets:
        refusal = prohibited_write_refusal(scope, target)

        if refusal:
            return refusal + " A shell command is not a way around this."

    if not judged:
        return ""

    for target in targets:
        refusal = sibling_write_refusal(scope, target)

        if refusal:
            return (refusal.split(" If this file genuinely")[0]
                    + " A shell command is not a way "
                    "around this: make the change with edit_file, on "
                    "the requested target, or give scope_reason there.")

    return ""


# ---------------------------------------------------------------------------
# Workspace discipline.

# Commands that walk a tree. Pointed outside the project they are a search of
# somebody else's disk, which is what the observed run did.
_SEARCHERS = frozenset({"find", "locate", "mlocate", "plocate", "fd", "fdfind",
                        "tree", "du", "rg", "ag", "ack"})
_RECURSIVE_FLAG = re.compile(r"^-(?:[a-zA-Z]*[rR][a-zA-Z]*|-recursive)$")

_PATH_TOKEN = re.compile(r"(?:~|\$HOME|\$\{HOME\})(?:/[^\s'\";|&<>()]*)?"
                         r"|/[^\s'\";|&<>()]*")


# Words that open a compound command; the program is the word after them.
_SHELL_KEYWORDS = frozenset({"do", "then", "else", "elif", "time", "!", "{",
                             "(", "exec", "nohup", "env", "sudo", "command"})


def _detach_redirections(stage: str) -> str:
    """`echo P>>t` as `echo P >>t`: an unquoted `>` ends the word before it.

    Left joined, shlex hands over `P>>t` as one word and the file it writes
    is never seen. A word of digits before it is the descriptor (`2>x`).
    """
    out: list[str] = []
    word: list[str] = []
    quote = ""

    for char in stage:
        if quote:
            quote = "" if char == quote else quote
        elif char in "'\"":
            quote = char
        elif (char == ">" and word and word[-1] not in ">&|<"
              and not "".join(word).isdigit()):
            out.append("".join(word) + " ")
            word = []

        if char.isspace() and not quote:
            out.append("".join(word) + char)
            word = []
        else:
            word.append(char)

    return "".join(out) + "".join(word)


def _split_stages(command: str):
    # find's `-exec ... \;` terminator is not a command separator; `+` ends
    # the same -exec without looking like one.
    command = command.replace("\\;", "+").replace("';'", "+")

    for stage in re.split(r"&&|\|\||[;|\n]", command):
        stage = _detach_redirections(stage)

        try:
            argv = shlex.split(stage, posix=True)
        except ValueError:
            argv = stage.split()

        while argv and argv[0] in _SHELL_KEYWORDS:
            argv = argv[1:]

        if argv:
            yield argv


def _expand(token: str) -> str:
    home = str(Path.home())

    for prefix in ("${HOME}", "$HOME", "~"):
        if token.startswith(prefix):
            return os.path.normpath(home + token[len(prefix):])

    return os.path.normpath(token)


def _inside(path: str, roots) -> bool:
    return any(path == root or path.startswith(root.rstrip("/") + "/")
               for root in roots)


def _named_by_operator(path: str, text: str) -> bool:
    folded = (text or "").casefold()

    return bool(path) and (path.casefold() in folded
                           or path.replace(str(Path.home()), "~").casefold()
                           in folded)


def outside_project_refusal(command: str, scope: RequestScope | None) -> str:
    """Why this command leaves the project it runs in, or "".

    Allowed: anything under the project's own roots, and system paths read
    by name (a header, a toolchain binary). Refused, unless the operator
    named the path this turn:

      - a search (find, locate, grep -r, ...) rooted outside the project,
        or with no root at all when it is a database search like locate;
      - any path in the operator's home directory outside the project --
        another checkout is another project, not a source of this one's
        build commands.
    """
    if scope is None or not scope.roots or not command:
        return ""

    roots = [os.path.normpath(root) for root in scope.roots]
    roots += ["/workspace"]
    home = str(Path.home())

    for argv in _split_stages(command):
        binary = Path(argv[0]).name
        searching = binary in _SEARCHERS or (
            binary in {"grep", "egrep", "fgrep", "ls"}
            and any(_RECURSIVE_FLAG.match(arg) for arg in argv[1:]))

        if binary in {"locate", "mlocate", "plocate"}:
            return (f"'{binary}' searches the whole machine, not this "
                    f"project. {discovery_hint(scope)}")

        for token in argv[1:]:
            if not _PATH_TOKEN.fullmatch(token):
                continue

            path = _expand(token)

            if _inside(path, roots) or _named_by_operator(token, scope.text) \
                    or _named_by_operator(path, scope.text):
                continue

            above_project = any(_inside(root, [path]) for root in roots)
            in_home = _inside(path, [home])

            if searching and (above_project or in_home
                              or not path.startswith(("/usr/include",
                                                      "/usr/share/doc"))):
                return (f"'{token}' is outside the project, and a search there "
                        f"looks through other people's trees for this one's "
                        f"answers. {discovery_hint(scope)}")

            if in_home:
                return (f"'{token}' is in another tree than this project "
                        f"({roots[0]}). What is there describes that project, "
                        f"not this one. {discovery_hint(scope)}")

    return ""


# ---------------------------------------------------------------------------
# Build discovery.

# The places a tree says how it is built, in the order they are worth reading.
_TOP_LEVEL_BUILD = ("Makefile", "makefile", "GNUmakefile", "CMakeLists.txt",
                    "meson.build", "build.sh", "Cargo.toml", "go.mod",
                    "package.json", "pyproject.toml", "setup.py", "configure",
                    "env.sh")
_SCRIPT_DIRS = ("scripts", "script", "tools", "bin", "build")
_DOCS = ("README.md", "README.rst", "README", "README.txt", "BUILDING.md",
         "INSTALL.md", "CONTRIBUTING.md", "doc", "docs")
_CI = (".gitlab-ci.yml", ".github/workflows", "Jenkinsfile", ".travis.yml",
       "azure-pipelines.yml")
_ENTRY_RE = re.compile(r"(?:^|[-_])(?:build|make|compile|test|check|run)"
                       r"(?:[-_.]|$)", re.I)


def discover_build_entrypoints(root: str, limit: int = 12) -> list[str]:
    """Project-local files that say how this tree is built, bounded.

    Reads only the root and the conventional first-level script directories;
    never walks, never leaves the root. Order: top-level build files, script
    entry points, CI, docs.
    """
    base = Path(root or ".")
    found: list[str] = []

    def add(relative):
        if relative not in found and len(found) < limit:
            found.append(relative)

    for name in _TOP_LEVEL_BUILD:
        if (base / name).is_file():
            add(name)

    for directory in _SCRIPT_DIRS:
        for entry in sorted(_entries(base / directory), key=lambda e: e.name):
            if entry.is_file() and _ENTRY_RE.search(entry.name) \
                    and (entry.name.endswith((".sh", ".py", ".mk"))
                         or os.access(entry.path, os.X_OK)):
                add(f"{directory}/{entry.name}")

    for name in _CI + _DOCS:
        if (base / name).exists():
            add(name)

    return found


def discovery_hint(scope: RequestScope | None) -> str:
    """The bounded order to find this project's commands in, with results."""
    root = scope.root if scope is not None else ""
    found = discover_build_entrypoints(root) if root else []
    listed = (" Found in this project: " + ", ".join(found) + "."
              if found else "")

    return ("Do not guess another command and do not search outside the "
            f"project. Find its own: `git rev-parse --show-toplevel`, then "
            f"the top level, scripts/, README/docs and CI configuration, and "
            f"choose the command from what they say.{listed}")


# The shell's own words for "that program is not there".
_MISSING_RE = re.compile(r"(?:command not found|No such file or directory|"
                         r"not found)\s*$", re.M)


def missing_command_hint(command: str, output: str, exit_code,
                         scope: RequestScope | None) -> str:
    """What to say when the command a turn guessed does not exist, or "".

    Exit 127 is the shell's "no such program"; 126 with ENOENT is a script
    path that is not there. Anything else is the program's own failure and
    is left to its own output.
    """
    if exit_code not in (126, 127) and not (
            exit_code not in (0, None) and _MISSING_RE.search(output or "")
            and _first_program(command) in (output or "")):
        return ""

    return f"\n'{_first_program(command)}' does not exist here. " \
        + discovery_hint(scope)


def _first_program(command: str) -> str:
    for argv in _split_stages(command or ""):
        if argv[0] in {"cd", "export", "set", "source", "."}:
            continue

        return argv[0]

    return ""
