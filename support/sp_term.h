/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The terminal: ANSI sequences and visible widths, tty modes, key reading,
 * the status line and its spinner, line input with editing, history and
 * completion (libedit), and password input.
 *
 * Standard output is shared with a status line that a thread repaints:
 * everything a program prints while a status may be shown goes through
 * sp_term_write() / sp_term_printf() / sp_term_puts(), which take the line
 * back first. Line editing is off until sp_term_readline_init() is called,
 * and is only ever used when both standard input and output are terminals.
 */

#ifndef SP_TERM_H
#define SP_TERM_H

#include <termios.h>

#include "sp_core.h"
#include "sp_str.h"

/* SGR sequences. */

#define SP_TERM_RESET "\033[0m"
#define SP_TERM_BOLD "\033[1m"
#define SP_TERM_DIM "\033[2m"
#define SP_TERM_ITALIC "\033[3m"
#define SP_TERM_UNDERLINE "\033[4m"
#define SP_TERM_REVERSE "\033[7m"
#define SP_TERM_BLACK "\033[30m"
#define SP_TERM_RED "\033[31m"
#define SP_TERM_GREEN "\033[32m"
#define SP_TERM_YELLOW "\033[33m"
#define SP_TERM_BLUE "\033[34m"
#define SP_TERM_MAGENTA "\033[35m"
#define SP_TERM_CYAN "\033[36m"
#define SP_TERM_WHITE "\033[37m"
#define SP_TERM_BRIGHT_GREEN "\033[92m"
#define SP_TERM_BRIGHT_CYAN "\033[96m"
#define SP_TERM_BRIGHT_WHITE "\033[97m"
#define SP_TERM_BG_BLUE "\033[44m"

/* Palette and direct colours, from literal numbers: SP_TERM_FG256(77). */

#define SP_TERM_FG256(n) "\033[38;5;" #n "m"
#define SP_TERM_BG256(n) "\033[48;5;" #n "m"
#define SP_TERM_FGRGB(r, g, b) "\033[38;2;" #r ";" #g ";" #b "m"
#define SP_TERM_BGRGB(r, g, b) "\033[48;2;" #r ";" #g ";" #b "m"

/* Cursor and erase sequences. */

#define SP_TERM_ERASE_EOL "\033[K"
#define SP_TERM_ERASE_EOS "\033[J"
#define SP_TERM_ERASE_LINE "\r\033[K"
#define SP_TERM_CURSOR_SAVE "\0337"
#define SP_TERM_CURSOR_RESTORE "\0338"
#define SP_TERM_CURSOR_HIDE "\033[?25l"
#define SP_TERM_CURSOR_SHOW "\033[?25h"

/* Bracketed paste: the markers around pasted text, and the mode switches. */

#define SP_TERM_PASTE_START "\033[200~"
#define SP_TERM_PASTE_END "\033[201~"
#define SP_TERM_PASTE_ON "\033[?2004h"
#define SP_TERM_PASTE_OFF "\033[?2004l"

/* Around the parts of a prompt that take no column, for the line editor. */

#define SP_TERM_IGNORE_START "\001"
#define SP_TERM_IGNORE_END "\002"

#define SP_TERM_SPINNER_FRAMES "·✢✳✶✻✶✳✢"
#define SP_TERM_SPINNER_INTERVAL 0.12

/* A failed tty attribute call; the message reads "(25, 'Inappropriate ioctl for device')". */

SP_EXC_DECLARE(TermiosError);

/**
 * @brief Removes the colour sequences, and only those: ESC [ digits and ';' m.
 *
 * @param s  Text, NULL reads as "".
 * @return The text without its SGR sequences.
 */

char *sp_term_strip_sgr(const char *s);

/**
 * @brief Counts the code points left once the colour sequences are removed.
 *
 * @param s  Text, NULL reads as "".
 * @return Its visible length in code points (wide characters count for one).
 */

size_t sp_term_vlen(const char *s);

/**
 * @brief Removes every CSI sequence, every terminated OSC sequence and the
 *        prompt ignore markers.
 *
 * An unterminated sequence is left as it is.
 *
 * @param s  Text, NULL reads as "".
 * @return The text as a terminal would show it.
 */

char *sp_term_strip_ansi(const char *s);

/**
 * @brief Columns one code point takes on a terminal.
 *
 * @param cp  Code point.
 * @return 2 for East Asian wide and fullwidth characters, 0 for controls,
 *         combining marks and format characters, else 1.
 */

int sp_term_cp_width(uint32_t cp);

/**
 * @brief Columns a string takes on a terminal, escape sequences left out.
 *
 * @param s  Text, NULL reads as "".
 * @return The sum of sp_term_cp_width() over sp_term_strip_ansi(s).
 */

size_t sp_term_width(const char *s);

/**
 * @brief Wraps the escape sequences of a prompt in the ignore markers, so the
 *        line editor does not count them as columns.
 *
 * Sequences already between markers are left alone.
 *
 * @param prompt  Prompt with CSI or OSC sequences.
 * @return The prompt to give to sp_term_input().
 */

char *sp_term_prompt_escape(const char *prompt);

/**
 * @brief Tells whether a file descriptor is a terminal.
 *
 * @param fd  File descriptor.
 * @return True for a tty; false for anything else, a closed descriptor included.
 */

bool sp_term_isatty(int fd);

/**
 * @brief Size of the terminal, with 80 columns and 24 lines as the fallback.
 *
 * @param cols   Receives the columns, may be NULL.
 * @param lines  Receives the lines, may be NULL.
 */

void sp_term_size(int *cols, int *lines);

/**
 * @brief Size of the terminal.
 *
 * COLUMNS and LINES win when they hold a positive integer; a dimension
 * they do not give is asked to the terminal on standard output, and the
 * fallback is used when that is not a terminal or reports zero.
 *
 * @param cols      Receives the columns, may be NULL.
 * @param lines     Receives the lines, may be NULL.
 * @param fb_cols   Columns when nothing else is known.
 * @param fb_lines  Lines when nothing else is known.
 */

void sp_term_size_fallback(int *cols, int *lines, int fb_cols, int fb_lines);

/**
 * @brief Window size of the terminal behind a file descriptor.
 *
 * @param fd     File descriptor of a tty.
 * @param cols   Receives the columns, may be NULL.
 * @param lines  Receives the lines, may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception OSError when fd is not a terminal.
 */

int sp_term_fd_size(int fd, int *cols, int *lines);

/** What the environment says the terminal can show. */

enum sp_term_color_depth {
	SP_TERM_COLOR_NONE,  /**< NO_COLOR is set, or TERM is empty or "dumb". */
	SP_TERM_COLOR_16,    /**< The basic and bright SGR colours. */
	SP_TERM_COLOR_256,   /**< TERM names a 256-colour terminal. */
	SP_TERM_COLOR_TRUE,  /**< COLORTERM or TERM announces direct colour. */
};

/**
 * @brief Reads the colour rule from NO_COLOR, TERM and COLORTERM.
 *
 * NO_COLOR counts as soon as it is defined, even empty. Whether the output
 * is a terminal is not part of this rule: see sp_term_color_enabled().
 *
 * @return The depth to style for.
 */

enum sp_term_color_depth sp_term_color_depth(void);

/**
 * @brief Tells whether colours should be written to a descriptor.
 *
 * @param fd  Output descriptor.
 * @return True when fd is a terminal and the environment allows colours.
 */

bool sp_term_color_enabled(int fd);

/**
 * @brief Reads the attributes of a tty.
 *
 * @param fd     File descriptor of a tty.
 * @param attrs  Receives the attributes.
 * @return 0, or -1 with a pending error.
 * @exception TermiosError when fd is not a terminal.
 */

int sp_term_getattr(int fd, struct termios *attrs);

/**
 * @brief Sets the attributes of a tty.
 *
 * @param fd     File descriptor of a tty.
 * @param when   TCSANOW, TCSADRAIN or TCSAFLUSH.
 * @param attrs  Attributes to install.
 * @return 0, or -1 with a pending error.
 * @exception TermiosError when the terminal refuses.
 */

int sp_term_setattr(int fd, int when, const struct termios *attrs);

/**
 * @brief Turns attributes into raw mode: no input or output processing, no
 *        echo, no signals, bytes delivered one by one.
 *
 * @param attrs  Attributes to change in place.
 */

void sp_term_cfmakeraw(struct termios *attrs);

/**
 * @brief Turns attributes into cbreak mode: no echo and no line assembly,
 *        signals and output processing kept.
 *
 * @param attrs  Attributes to change in place.
 */

void sp_term_cfmakecbreak(struct termios *attrs);

/**
 * @brief Puts a tty in raw mode, after pending output is written and pending
 *        input discarded.
 *
 * @param fd     File descriptor of a tty.
 * @param saved  Receives the attributes to restore later, may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception TermiosError when fd is not a terminal.
 */

int sp_term_setraw(int fd, struct termios *saved);

/**
 * @brief Puts a tty in cbreak mode, after pending output is written and
 *        pending input discarded.
 *
 * @param fd     File descriptor of a tty.
 * @param saved  Receives the attributes to restore later, may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception TermiosError when fd is not a terminal.
 */

int sp_term_setcbreak(int fd, struct termios *saved);

/**
 * @brief Restores, when the process exits, the attributes a tty has now.
 *
 * A program that changes modes calls this first, so an exit path that
 * skips its own restore does not leave the shell with a raw terminal.
 * Does nothing when fd is not a terminal.
 *
 * @param fd  File descriptor of a tty.
 */

void sp_term_restore_at_exit(int fd);

/**
 * @brief Waits until a descriptor can be read.
 *
 * End of file and hang-up count as readable, as a read() would not block.
 *
 * @param fd       File descriptor.
 * @param timeout  Seconds to wait; negative waits without limit.
 * @return 1 when readable, 0 on timeout, -1 with a pending error.
 * @exception KeyboardInterrupt when SIGINT arrived while waiting.
 * @exception OSError when the descriptor is not valid.
 */

int sp_term_select(int fd, double timeout);

/**
 * @brief Switches a descriptor between blocking and non-blocking reads.
 *
 * @param fd  File descriptor.
 * @param on  True for non-blocking.
 * @return 1 when it was non-blocking before, 0 when it was blocking, -1 with
 *         a pending error.
 * @exception OSError when the descriptor is not valid.
 */

int sp_term_set_nonblocking(int fd, bool on);

/**
 * @brief Reads once from a descriptor, without any buffering.
 *
 * @param fd    File descriptor.
 * @param buf   Receives the bytes.
 * @param size  Room in buf.
 * @return The bytes read, 0 at end of file, -1 with a pending error.
 * @exception BlockingIOError when fd is non-blocking and nothing is pending.
 * @exception KeyboardInterrupt when SIGINT arrived while reading.
 * @exception OSError for any other failure.
 */

ssize_t sp_term_read(int fd, void *buf, size_t size);

/**
 * @brief Collects what arrives on a descriptor right after a line: the rest
 *        of a multi-line paste that carries no paste markers.
 *
 * Waits `gap` seconds for a first block; once one arrived, a paste is under
 * way and every later block is given `paste_gap` seconds. The descriptor is
 * read without blocking and gets its mode back before returning.
 *
 * @param fd         File descriptor, normally 0.
 * @param gap        Seconds to wait for the first block.
 * @param paste_gap  Seconds to wait for each block after the first.
 * @return The text read, invalid UTF-8 replaced by U+FFFD; "" when nothing
 *         came; NULL with a pending error.
 * @exception KeyboardInterrupt when SIGINT arrived while waiting.
 * @exception OSError when reading fails.
 */

char *sp_term_slurp(int fd, double gap, double paste_gap);

/** The keys sp_term_key_decode() tells apart. */

enum sp_term_key_code {
	SP_TERM_KEY_NONE,
	SP_TERM_KEY_CHAR,        /**< A character: cp holds it. */
	SP_TERM_KEY_ENTER,
	SP_TERM_KEY_TAB,
	SP_TERM_KEY_BACKSPACE,
	SP_TERM_KEY_ESCAPE,
	SP_TERM_KEY_UP,
	SP_TERM_KEY_DOWN,
	SP_TERM_KEY_RIGHT,
	SP_TERM_KEY_LEFT,
	SP_TERM_KEY_HOME,
	SP_TERM_KEY_END,
	SP_TERM_KEY_INSERT,
	SP_TERM_KEY_DELETE,
	SP_TERM_KEY_PAGE_UP,
	SP_TERM_KEY_PAGE_DOWN,
	SP_TERM_KEY_F1,          /**< F1 to F12 are consecutive. */
	SP_TERM_KEY_F2,
	SP_TERM_KEY_F3,
	SP_TERM_KEY_F4,
	SP_TERM_KEY_F5,
	SP_TERM_KEY_F6,
	SP_TERM_KEY_F7,
	SP_TERM_KEY_F8,
	SP_TERM_KEY_F9,
	SP_TERM_KEY_F10,
	SP_TERM_KEY_F11,
	SP_TERM_KEY_F12,
	SP_TERM_KEY_PASTE_START, /**< The terminal starts sending pasted text. */
	SP_TERM_KEY_PASTE_END,
	SP_TERM_KEY_UNKNOWN,     /**< An escape sequence with no meaning here. */
};

/** One key press, decoded. */

struct sp_term_key {
	enum sp_term_key_code code;
	uint32_t cp;  /**< For SP_TERM_KEY_CHAR; with ctrl, the letter in lower case. */
	bool ctrl;
	bool alt;
	bool shift;
	char seq[32]; /**< The bytes the terminal sent, NUL-terminated. */
	size_t len;
};

/**
 * @brief Decodes the key at the start of a buffer of terminal input.
 *
 * Understands control characters, UTF-8, the CSI and SS3 sequences of the
 * cursor, editing and function keys with their modifiers, ESC as the Alt
 * prefix and the bracketed-paste markers.
 *
 * @param buf    Bytes read from the terminal.
 * @param len    How many there are.
 * @param final  True when no more bytes are coming: a lone ESC is then the
 *               Escape key, and a cut sequence is SP_TERM_KEY_UNKNOWN.
 * @param key    Receives the key.
 * @return The bytes the key took; 0 when more bytes are needed to tell.
 */

size_t sp_term_key_decode(const char *buf, size_t len, bool final, struct sp_term_key *key);

/**
 * @brief Reads one key from a tty in raw or cbreak mode.
 *
 * Reads byte by byte and never past the key. After an ESC, the rest of
 * the sequence must follow within 50 ms, or the key is Escape.
 *
 * @param fd       File descriptor of the terminal.
 * @param timeout  Seconds to wait for the key; negative waits without limit.
 * @param key      Receives the key.
 * @return 1 with a key, 0 on timeout, -1 with a pending error.
 * @exception EOFError at end of input.
 * @exception KeyboardInterrupt when SIGINT arrived while waiting.
 * @exception OSError when reading fails.
 */

int sp_term_read_key(int fd, double timeout, struct sp_term_key *key);

/**
 * @brief Names a key: "up", "f5", "ctrl+c", "alt+x", "shift+tab", "é".
 *
 * @param key  Decoded key.
 * @return Modifiers in the order ctrl, alt, shift, then the key.
 */

char *sp_term_key_name(const struct sp_term_key *key);

/**
 * @brief Takes the lock that serialises terminal output between threads.
 *
 * Reentrant. Held around a group of lines that the status line must not
 * be repainted through.
 */

void sp_term_lock(void);

/**
 * @brief Releases the lock taken by sp_term_lock().
 */

void sp_term_unlock(void);

/**
 * @brief Paints the status line: carriage return, erase to end of line, text.
 *
 * The text stays until another status replaces it or something is
 * printed through sp_term_write(). No newline is written.
 *
 * @param text  What the program is doing right now.
 */

void sp_term_status_show(const char *text);

/**
 * @brief Erases the status line, if one is shown.
 */

void sp_term_status_clear(void);

/**
 * @brief Tells whether a status line is shown.
 *
 * @return True between sp_term_status_show() and the next clear or print.
 */

bool sp_term_status_pending(void);

/**
 * @brief Writes text on standard output, taking the status line back first.
 *
 * Nothing is flushed: standard output keeps its own buffering.
 *
 * @param text  Text to write; NULL and "" write nothing and keep the status.
 */

void sp_term_write(const char *text);

/**
 * @brief Formats and writes on standard output, as sp_term_write().
 *
 * @param fmt  printf format.
 */

void sp_term_printf(const char *fmt, ...) SP_PRINTF(1, 2);

/**
 * @brief Writes a line on standard output, as sp_term_write(), and its newline.
 *
 * @param line  Text of the line, NULL reads as "".
 */

void sp_term_puts(const char *line);

/**
 * @brief Flushes standard output.
 */

void sp_term_flush(void);

/**
 * @brief Moves the cursor up.
 *
 * @param n  Lines; nothing is written for n <= 0.
 */

void sp_term_cursor_up(int n);

/**
 * @brief Moves the cursor down.
 *
 * @param n  Lines; nothing is written for n <= 0.
 */

void sp_term_cursor_down(int n);

/**
 * @brief Moves the cursor to a column of its line.
 *
 * @param col  Column, 1 being the first.
 */

void sp_term_cursor_column(int col);

/**
 * @brief Remembers the cursor position.
 */

void sp_term_cursor_save(void);

/**
 * @brief Moves the cursor back to the remembered position.
 */

void sp_term_cursor_restore(void);

/**
 * @brief Shows or hides the cursor.
 *
 * @param visible  True to show it.
 */

void sp_term_cursor_visible(bool visible);

/**
 * @brief Erases the cursor's line and leaves the cursor at its start.
 */

void sp_term_clear_line(void);

/**
 * @brief Erases from the cursor to the end of its line.
 */

void sp_term_clear_eol(void);

/**
 * @brief Erases from the cursor to the end of the screen.
 */

void sp_term_clear_eos(void);

/**
 * @brief Asks the terminal to bracket pasted text with the paste markers,
 *        or to stop doing so.
 *
 * The line editor does this by itself around each line it reads; this is
 * for a program that reads keys on its own.
 *
 * @param fd  Descriptor of the terminal to write the mode switch to.
 * @param on  True to turn the mode on.
 */

void sp_term_bracketed_paste(int fd, bool on);

/**
 * @brief Text of the status line for one tick of a ticker.
 *
 * @param ctx   The context given to sp_term_ticker_start().
 * @param tick  0 for the first frame, then 1, 2, ...
 * @return The text to show, or NULL to leave the line as it is.
 */

typedef char *(*sp_term_frame_fn)(void *ctx, int64_t tick);

struct sp_term_ticker;

/**
 * @brief Starts a thread that repaints the status line at a fixed pace.
 *
 * The first frame is painted at once. The thread only ever writes through
 * sp_term_status_show(), under the terminal lock.
 *
 * @param interval  Seconds between two frames.
 * @param frame     Gives the text of each frame.
 * @param ctx       Passed to frame.
 * @return The ticker; NULL with a pending error when no thread could start.
 * @exception RuntimeError when the thread cannot be created.
 */

struct sp_term_ticker *sp_term_ticker_start(double interval, sp_term_frame_fn frame, void *ctx);

/**
 * @brief Stops a ticker and waits for its thread.
 *
 * The status line is left as the last frame painted it: the caller shows
 * a final text or clears it.
 *
 * @param ticker   Ticker to stop; NULL does nothing.
 * @param timeout  Seconds to wait for the thread; negative waits without
 *                 limit. A thread still busy after that is left to finish
 *                 by itself.
 */

void sp_term_ticker_stop(struct sp_term_ticker *ticker, double timeout);

struct sp_term_spinner;

/**
 * @brief Starts a spinner on the status line: an animated glyph and a label.
 *
 * Does nothing, and returns a spinner whose other calls do nothing, when
 * standard output is not a terminal.
 *
 * @param label  Text beside the glyph.
 * @return The spinner, never NULL.
 */

struct sp_term_spinner *sp_term_spinner_start(const char *label);

/**
 * @brief Changes the label of a running spinner.
 *
 * @param spinner  Spinner.
 * @param label    New text, shown from the next frame.
 */

void sp_term_spinner_update(struct sp_term_spinner *spinner, const char *label);

/**
 * @brief Seconds since a spinner was started.
 *
 * @param spinner  Spinner.
 * @return Elapsed wall time.
 */

double sp_term_spinner_elapsed(const struct sp_term_spinner *spinner);

/**
 * @brief Stops a spinner.
 *
 * @param spinner     Spinner; NULL does nothing.
 * @param final_text  Left on the status line; NULL erases the line.
 */

void sp_term_spinner_stop(struct sp_term_spinner *spinner, const char *final_text);

/**
 * @brief Turns line editing on for sp_term_input().
 *
 * Until then a line typed on a terminal is read as the kernel assembles
 * it. Nothing touches the terminal before the first line is read.
 */

void sp_term_readline_init(void);

/**
 * @brief Names the line-editing library, for code that binds keys in its syntax.
 *
 * @return "libedit".
 */

const char *sp_term_readline_backend(void);

/**
 * @brief Reads one line from standard input, after writing a prompt.
 *
 * When standard input and output are both terminals and line editing is
 * on, the line is edited with libedit: history, completion and pasted
 * text, which comes back in one piece with its newlines. The prompt's
 * escape sequences must then sit between the ignore markers. A non-empty
 * line is added to the history unless it repeats the last entry.
 *
 * Otherwise the prompt is written as it is on standard output (on
 * standard error for a terminal without line editing) and a line is read
 * from the stdin stream.
 *
 * @param prompt  Prompt, NULL for none.
 * @return The line without its newline; NULL with a pending error.
 * @exception EOFError at end of input before any character.
 * @exception KeyboardInterrupt when SIGINT arrived while waiting.
 */

char *sp_term_input(const char *prompt);

/**
 * @brief Reads one line from the stdin stream, newline kept.
 *
 * Shares its buffer with sp_term_input() when that reads from a pipe, so
 * the two can alternate on the same input.
 *
 * @return The line with its "\n" when it has one; "" at end of input; NULL
 *         with a pending error.
 * @exception KeyboardInterrupt when SIGINT arrived while waiting.
 * @exception OSError when reading fails.
 */

char *sp_term_stdin_readline(void);

/**
 * @brief Chooses whether the line editor handles bracketed paste.
 *
 * On by default: the editor turns the terminal mode on around each line,
 * and pasted text is inserted in the line whole, a pasted newline not
 * ending it.
 *
 * @param on  False to leave pasted text to the terminal's own handling.
 */

void sp_term_set_bracketed_paste(bool on);

/**
 * @brief Chooses whether sp_term_input() records edited lines in the history.
 *
 * @param on  True by default.
 */

void sp_term_set_auto_history(bool on);

/**
 * @brief Appends a line to the history.
 *
 * @param line  Entry to add.
 */

void sp_term_history_add(const char *line);

/**
 * @brief Empties the history.
 */

void sp_term_history_clear(void);

/**
 * @brief Number of entries in the history.
 *
 * @return The count, which is also the index of the last entry.
 */

int64_t sp_term_history_length(void);

/**
 * @brief Reads an entry of the history.
 *
 * @param index  1 for the oldest entry.
 * @return The entry, or NULL when there is none at that index.
 */

const char *sp_term_history_item(int64_t index);

/**
 * @brief Removes an entry of the history.
 *
 * @param pos  0 for the oldest entry.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when pos is negative or past the last entry.
 */

int sp_term_history_remove(int64_t pos);

/**
 * @brief Replaces an entry of the history.
 *
 * @param pos   0 for the oldest entry.
 * @param line  New text.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when pos is negative or past the last entry.
 */

int sp_term_history_replace(int64_t pos, const char *line);

/**
 * @brief Sets how many lines sp_term_history_write() keeps in the file.
 *
 * The history in memory is not shortened.
 *
 * @param length  Lines to keep; negative for no limit, the default.
 */

void sp_term_history_set_length(int64_t length);

/**
 * @brief Reads the limit set by sp_term_history_set_length().
 *
 * @return The limit, negative when there is none.
 */

int64_t sp_term_history_get_length(void);

/**
 * @brief Appends the lines of a history file to the history.
 *
 * The file holds one entry per line; empty lines are skipped, and so is a
 * last line that no newline ends.
 *
 * @param path  File to read; NULL for ~/.history.
 * @return 0, or -1 with a pending error.
 * @exception FileNotFoundError when the file does not exist.
 * @exception PermissionError when it cannot be read.
 * @exception OSError for any other failure.
 */

int sp_term_history_read(const char *path);

/**
 * @brief Writes the history to a file, replacing it, one entry per line.
 *
 * Only the last lines are kept when a limit is set. The file is created
 * readable by its owner alone.
 *
 * @param path  File to write; NULL for ~/.history.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the file cannot be written.
 */

int sp_term_history_write(const char *path);

/**
 * @brief Writes the history to a file when the process exits.
 *
 * A failure at that point is ignored.
 *
 * @param path  File to write.
 */

void sp_term_history_write_at_exit(const char *path);

/**
 * @brief Offers the completions of a word, one per call.
 *
 * @param ctx    The context given to sp_term_set_completer().
 * @param text   The word being completed.
 * @param state  0 for the first candidate, then 1, 2, ...
 * @return The candidate, or NULL when there are no more.
 */

typedef const char *(*sp_term_completer_fn)(void *ctx, const char *text, int state);

/**
 * @brief Sets the function the completion key asks for candidates.
 *
 * The key itself is bound with sp_term_parse_and_bind(). When the
 * function offers nothing, the editor completes file names.
 *
 * @param fn   Completer, NULL to remove it.
 * @param ctx  Passed to fn.
 */

void sp_term_set_completer(sp_term_completer_fn fn, void *ctx);

/**
 * @brief Sets the characters that separate the words completion works on.
 *
 * @param delims  Delimiters.
 */

void sp_term_set_completer_delims(const char *delims);

/**
 * @brief Reads the completion word delimiters.
 *
 * @return The delimiters in use.
 */

const char *sp_term_get_completer_delims(void);

/**
 * @brief The line being edited.
 *
 * @return Its text so far, "" outside of line editing.
 */

const char *sp_term_get_line_buffer(void);

/**
 * @brief Where the word being completed starts in the line.
 *
 * @return An index in code points, valid inside a completer.
 */

int64_t sp_term_get_begidx(void);

/**
 * @brief Where the word being completed ends in the line.
 *
 * @return An index in code points, valid inside a completer.
 */

int64_t sp_term_get_endidx(void);

/**
 * @brief Inserts text in the line being edited, at the cursor.
 *
 * @param text  Text to insert.
 */

void sp_term_insert_text(const char *text);

/**
 * @brief Repaints the line being edited.
 */

void sp_term_redisplay(void);

/**
 * @brief Gives the line editor one line of its configuration.
 *
 * In libedit's syntax ("bind ^I rl_complete"). "tab: complete",
 * "set editing-mode emacs|vi" and "set enable-bracketed-paste on|off"
 * are understood too. A line given before the editor starts is applied
 * when it does.
 *
 * @param line  Configuration line.
 */

void sp_term_parse_and_bind(const char *line);

/**
 * @brief Asks for a password without showing it.
 *
 * Talks to the controlling terminal; without one, to standard input with
 * the prompt on standard error. When echo cannot be turned off, a warning
 * is written on standard error and the password is read all the same.
 * The terminal gets its attributes back before returning.
 *
 * @param prompt  Prompt, NULL for "Password: ".
 * @return The password without its newline; NULL with a pending error.
 * @exception EOFError when the input was closed.
 * @exception KeyboardInterrupt when SIGINT arrived while waiting.
 */

char *sp_term_getpass(const char *prompt);

/**
 * @brief Name of the user running the process.
 *
 * The first non-empty of LOGNAME, USER, LNAME and USERNAME, else the
 * account database.
 *
 * @return The login name; NULL with a pending error.
 * @exception KeyError when the user id has no account.
 */

char *sp_term_getuser(void);

#endif
