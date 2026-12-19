# SPEAR for VS Code

`spear-chat` in a panel of VS Code. VS Code stays on your machine; the session
runs in the SPEAR container of the project the folder belongs to, with its
rules, skills and corpus index.

* Answers with links to the files they name.
* Each change as a diff, opened in the editor with one click, and shown before
  it is made when SPEAR asks first.
* The file and the lines you have selected go with the question.
* SPEAR opens files, finds definitions, renames, runs tasks and commands on your
  machine, with your approval unless you chose *Automatic*.
* The project's conversations, shared with `spear-chat` in a terminal.

`spear --vscode`, run once in a project, installs it. See *Using VS Code* in
SPEAR's documentation.

## For developers

No dependency and no build step.

    node --test test/                 the tests that need no VS Code
    ./package.py VERSION FILE.vsix    the package `spear --vscode` installs
    code --extensionDevelopmentPath="$PWD" <project>

`session.js` runs the process and reads its events (`spear-chat --events`,
*The session as events* in the documentation), `extension.js` is the side of VS
Code, `editor.js` what SPEAR does in it and on the machine, and `media/` is the panel.
