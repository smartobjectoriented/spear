/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of cli/terminal_ui: markdown rendering, diff detection, the liveness
 * clock, the progress label and the web source listing.
 */

#include <math.h>
#include <unistd.h>

#include <common/sp.h>
#include <common/sp_test.h>

#include <client/cli/terminal_ui.h>
#include <client/runtime/cancellation.h>
#include <client/state/tracing.h>

/*
 * The test links terminal_ui alone, so the three callees it reaches in other
 * blocks are replaced here by recorders.
 */

static int cancels;

/**
 * @brief Records a cancellation request and grants it.
 *
 * @param reason  Unused.
 * @param scope   Unused.
 * @return true.
 */

bool CancellationSource::cancel(const char *reason, enum cancellation_scope scope)
{
	cancels++;

	return true;
}

/**
 * @brief Gives no trace emitter.
 *
 * @return NULL.
 */

TraceEmitter *chat_settings_trace(void)
{
	return NULL;
}

/**
 * @brief Drops a trace event.
 *
 * @param event_type  Unused.
 * @param task_id     Unused.
 * @param fields      Unused.
 * @return NULL.
 */

TraceEvent *TraceEmitter::emit(enum event_type event_type, const char *task_id,
				       const struct trace_fields *fields)
{
	return NULL;
}

/**
 * @brief Rendering and detection, against the reference outputs.
 */

static void test_render(void)
{
	SP_EXPECT_STR(terminal_ui_render_md("# Title\nsome **bold** and `code`\n```\nx = 1\n```"),
		      "\x1b[1mTitle\x1b[0m\nsome \x1b[1mbold\x1b[0m and \x1b[38;5;114mcode\x1b[0m\n"
		      "  \x1b[2m│\x1b[0m \x1b[38;5;114mx = 1\x1b[0m");
	SP_EXPECT_INT(terminal_ui_vlen("\033[1mabc\033[0mé"), 4);
	SP_EXPECT(terminal_ui_looks_like_diff("@@ -1,2 +1,3 @@\n x"));
	SP_EXPECT(terminal_ui_looks_like_diff("  --- a\n+++ b"));
	SP_EXPECT(!terminal_ui_looks_like_diff("hello"));
	SP_EXPECT(!terminal_ui_looks_like_diff(NULL));
}

/**
 * @brief The liveness clock: allowance checks, silence and the watchdog decision.
 */

static void test_liveness(void)
{
	Liveness *clock = Liveness::create();
	struct liveness_watchdog_result *decision;
	struct liveness_step *step;

	SP_EXPECT(!Liveness::harness_step_enter(clock, "x", spv_str("abc"), NULL));
	SP_EXPECT_STR(sp_err_msg(), "harness step allowance must be finite and positive, got 'abc'");
	sp_err_clear();
	SP_EXPECT(!Liveness::harness_step_enter(clock, "x", spv_float(0.0), NULL));
	SP_EXPECT_STR(sp_err_msg(), "harness step allowance must be finite and positive, got 0.0");
	sp_err_clear();

	/* at + 10 - at is not exactly 10 in floating point for every value of at. */

	SP_EXPECT(fabs(Liveness::silent_for(clock, spv_float(clock->at + 10)) - 10) < 1e-6);
	decision = Liveness::watchdog(clock, NULL, 5, spv_float(clock->at + 10));
	SP_EXPECT(decision && decision->kind == LIVENESS_WATCHDOG_SILENT);
	SP_EXPECT_INT(decision ? decision->threshold : 0, 5);
	SP_EXPECT(!Liveness::watchdog(clock, NULL, 50, spv_float(clock->at + 10)));

	step = Liveness::harness_step_enter(clock, "authorize", spv_int(3), "t1");
	SP_EXPECT(step != NULL);
	SP_EXPECT(Liveness::silent_for(clock, spv_float(step->started + 1)) == 0);
	decision = Liveness::watchdog(clock, NULL, 900, spv_float(step->started + 7));
	SP_EXPECT(decision && decision->kind == LIVENESS_WATCHDOG_OVERRUN);
	SP_EXPECT_STR(decision ? decision->name : NULL, "authorize");
	Liveness::harness_step_exit(clock, step);
	SP_EXPECT(clock->step == NULL);
}

/**
 * @brief The progress label of a phase that walks a known count.
 */

static void test_progress(void)
{
	Spinner *spinner = Spinner::create(NULL);
	SpinnerProgress *progress = SpinnerProgress::create(spinner);

	SP_EXPECT_STR(spinner->label, "Thinking…");
	SpinnerProgress::call(progress, "Index", spv_int(5), spv_int(10));
	SP_EXPECT_STR(spinner->label, "[1] Index 50% (5/10)");
	SpinnerProgress::call(progress, "Index", spv_int(5), spv_int(0));
	SP_EXPECT_STR(spinner->label, "[1] Index");
}

/**
 * @brief A source line without its closing bracket is listed whole.
 *
 * The original failed on it with an exception.
 */

static void test_web_sources(void)
{
	int fds[2], saved = dup(1);
	char buf[512] = { 0 };
	ssize_t n;

	SP_EXPECT(pipe(fds) == 0);
	fflush(stdout);
	dup2(fds[1], 1);
	terminal_ui_show_web_sources("[1 no bracket\nhttp://x\n", 5);
	fflush(stdout);
	dup2(saved, 1);
	close(fds[1]);
	n = read(fds[0], buf, sizeof(buf) - 1);
	SP_EXPECT(n > 0);
	SP_EXPECT_STR(buf, "  \x1b[2m⎿  [1 no bracket\x1b[0m\n     \x1b[36mhttp://x\x1b[0m\n");
	SP_EXPECT(!sp_err());
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_render);
	SP_RUN(test_liveness);
	SP_RUN(test_progress);
	SP_RUN(test_web_sources);

	return sp_test_report();
}
