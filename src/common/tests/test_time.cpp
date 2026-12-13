/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the clocks, of strftime/strptime and of the date-time values. The
 * expected strings are the reference output; the process runs in UTC so
 * that local time is predictable.
 */

#include <stdlib.h>

#include <common/sp_test.h>
#include <common/sp_time.h>

/**
 * @brief Builds an aware UTC value or fails the test run.
 *
 * @return 2024-02-29T13:05:09.000250+00:00.
 */

static struct sp_datetime sample(void)
{
	struct sp_datetime dt;

	SP_EXPECT(sp_datetime_make(2024, 2, 29, 13, 5, 9, 250, true, 0, &dt) == 0);

	return dt;
}

/**
 * @brief Parses ISO text and gives it back in ISO form, or the error message.
 *
 * @param text  Text to parse.
 * @return The isoformat() of the result, or "Type: message".
 */

static const char *iso_round(const char *text)
{
	struct sp_datetime dt;
	const char *out;

	if (sp_datetime_fromisoformat(text, &dt) < 0) {
		out = sp_err_format();
		sp_err_clear();

		return out;
	}

	return sp_datetime_isoformat(&dt, 'T', NULL);
}

/**
 * @brief isoformat() under every timespec, offsets and separators.
 */

static void test_isoformat(void)
{
	struct sp_datetime dt = sample(), naive, off;

	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', NULL), "2024-02-29T13:05:09.000250+00:00");
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', "seconds"), "2024-02-29T13:05:09+00:00");
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', "milliseconds"),
		      "2024-02-29T13:05:09.000+00:00");
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, ' ', "minutes"), "2024-02-29 13:05+00:00");
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', "hours"), "2024-02-29T13+00:00");
	SP_EXPECT(!sp_datetime_isoformat(&dt, 'T', "bad"));
	SP_EXPECT_STR(sp_err_format(), "ValueError: Unknown timespec value");
	sp_err_clear();

	sp_datetime_make(2024, 1, 1, 0, 0, 0, 0, false, 0, &naive);
	SP_EXPECT_STR(sp_datetime_isoformat(&naive, 'T', NULL), "2024-01-01T00:00:00");
	sp_datetime_make(2024, 1, 1, 0, 0, 0, 0, true, -(5 * 3600 + 1800), &off);
	SP_EXPECT_STR(sp_datetime_isoformat(&off, 'T', NULL), "2024-01-01T00:00:00-05:30");
	sp_datetime_make(2024, 1, 1, 0, 0, 0, 0, true, 3601, &off);
	SP_EXPECT_STR(sp_datetime_isoformat(&off, 'T', NULL), "2024-01-01T00:00:00+01:00:01");
	SP_EXPECT_STR(sp_datetime_date_isoformat(&dt), "2024-02-29");
}

/**
 * @brief fromisoformat() on every accepted form and on malformed text.
 */

static void test_fromisoformat(void)
{
	struct sp_datetime dt;

	SP_EXPECT_STR(iso_round("2024-05-01"), "2024-05-01T00:00:00");
	SP_EXPECT_STR(iso_round("2024-05-01T12:30"), "2024-05-01T12:30:00");
	SP_EXPECT_STR(iso_round("2024-05-01T12:30:00Z"), "2024-05-01T12:30:00+00:00");
	SP_EXPECT_STR(iso_round("2024-05-01 12:30:00.123+02:00"),
		      "2024-05-01T12:30:00.123000+02:00");
	SP_EXPECT_STR(iso_round("20240501T123000"), "2024-05-01T12:30:00");
	SP_EXPECT_STR(iso_round("2024-05-01T12"), "2024-05-01T12:00:00");
	SP_EXPECT_STR(iso_round("2024-W01-1"), "2024-01-01T00:00:00");
	SP_EXPECT_STR(iso_round("2024W013"), "2024-01-03T00:00:00");
	SP_EXPECT_STR(iso_round("2020-W53-7"), "2021-01-03T00:00:00");
	SP_EXPECT_STR(iso_round("2024-05-01T12:30:00.1234567"), "2024-05-01T12:30:00.123456");
	SP_EXPECT_STR(iso_round("2024-05-01T12:30:00,5-0130"), "2024-05-01T12:30:00.500000-01:30");
	SP_EXPECT_STR(iso_round("2024-05-01T24:00"), "ValueError: hour must be in 0..23");
	SP_EXPECT_STR(iso_round("2024-13-01"), "ValueError: month must be in 1..12");
	SP_EXPECT_STR(iso_round("2024-02-30"), "ValueError: day is out of range for month");
	SP_EXPECT_STR(iso_round("2024-05-01T"), "ValueError: Invalid isoformat string: '2024-05-01T'");
	SP_EXPECT_STR(iso_round("2024-05"), "ValueError: Invalid isoformat string: '2024-05'");
	SP_EXPECT_STR(iso_round("2024-05-01T12:30:00+0"),
		      "ValueError: Invalid isoformat string: '2024-05-01T12:30:00+0'");
	SP_EXPECT_STR(iso_round("2021-W53-1"), "ValueError: Invalid isoformat string: '2021-W53-1'");
	SP_EXPECT_STR(iso_round("2024-05-01T12:3"),
		      "ValueError: Invalid isoformat string: '2024-05-01T12:3'");

	SP_EXPECT(sp_datetime_fromisoformat("2024-05-01 12:30:00.123+02:00", &dt) == 0);
	SP_EXPECT(sp_datetime_timestamp(&dt) == 1714559400.123);
	SP_EXPECT(sp_datetime_fromisoformat("2024-05-01T12:30:00,5-0130", &dt) == 0);
	SP_EXPECT(sp_datetime_timestamp(&dt) == 1714572000.5);
}

/**
 * @brief fromtimestamp() rounding and the timestamp() round trip.
 */

static void test_timestamp(void)
{
	struct sp_datetime dt, local;

	SP_EXPECT(sp_datetime_fromtimestamp(1700000000.1234565, true, &dt) == 0);
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', NULL), "2023-11-14T22:13:20.123456+00:00");
	SP_EXPECT(sp_datetime_timestamp(&dt) == 1700000000.123456);
	sp_datetime_fromtimestamp(-1.5, true, &dt);
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', NULL), "1969-12-31T23:59:58.500000+00:00");
	sp_datetime_fromtimestamp(0.0000005, true, &dt);
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', NULL), "1970-01-01T00:00:00+00:00");
	sp_datetime_fromtimestamp(0.0000015, true, &dt);
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', NULL), "1970-01-01T00:00:00.000002+00:00");

	SP_EXPECT(sp_datetime_fromtimestamp(1700000000.5, false, &local) == 0);
	SP_EXPECT(!local.aware);
	SP_EXPECT_STR(sp_datetime_isoformat(&local, 'T', NULL), "2023-11-14T22:13:20.500000");
	SP_EXPECT(sp_datetime_timestamp(&local) == 1700000000.5);
	dt = sp_datetime_astimezone(&local, true);
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', NULL), "2023-11-14T22:13:20.500000+00:00");
}

/**
 * @brief strftime() of date-times and of broken-down times.
 */

static void test_strftime(void)
{
	struct sp_datetime dt = sample(), naive, off;

	SP_EXPECT_STR(sp_datetime_strftime(&dt, "%Y-%m-%d %H:%M:%S.%f %z %Z %:z %A %B %j %a %b %%"),
		      "2024-02-29 13:05:09.000250 +0000 UTC +00:00 Thursday February 060 Thu Feb %");
	sp_datetime_make(2024, 1, 1, 0, 0, 0, 0, false, 0, &naive);
	SP_EXPECT_STR(sp_datetime_strftime(&naive, "[%z][%Z]"), "[][]");
	SP_EXPECT_STR(sp_datetime_strftime(&naive, ""), "");
	sp_datetime_make(2024, 1, 1, 0, 0, 0, 0, true, 3600, &off);
	SP_EXPECT_STR(sp_datetime_strftime(&off, "%Z %z"), "UTC+01:00 +0100");

	SP_EXPECT_STR(sp_time_strftime("%Y-%m-%dT%H:%M:%SZ", 1700000000, false),
		      "2023-11-14T22:13:20Z");
	SP_EXPECT_STR(sp_time_strftime("%Z %z", 0, false), "GMT +0000");
	SP_EXPECT_STR(sp_time_strftime("%a %b %d", 86400 * 3, false), "Sun Jan 04");
	SP_EXPECT_STR(sp_time_strftime("%Y-%m-%dT%H:%M:%S%z", 1700000000.9, true),
		      "2023-11-14T22:13:20+0000");
}

/**
 * @brief Parses with strptime and formats the fields, or gives the error.
 *
 * @param text  Text to parse.
 * @param fmt   Format.
 * @return "Y M D h m s wday yday" with C conventions, or "Type: message".
 */

static const char *strp(const char *text, const char *fmt)
{
	struct tm tm;
	const char *out;

	if (sp_time_strptime(text, fmt, &tm, NULL) < 0) {
		out = sp_err_format();
		sp_err_clear();

		return out;
	}

	return sp_fmt("%d %d %d %d %d %d %d %d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		      tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_wday, tm.tm_yday + 1);
}

/**
 * @brief strptime() with backtracking numeric fields, names and errors.
 */

static void test_strptime(void)
{
	struct sp_datetime dt;
	struct tm tm;

	SP_EXPECT_STR(strp("2024-05-01T12:30:00", "%Y-%m-%dT%H:%M:%S"), "2024 5 1 12 30 0 3 122");
	SP_EXPECT_STR(strp("1/2/24", "%m/%d/%y"), "2024 1 2 0 0 0 2 2");
	SP_EXPECT_STR(strp("12", "%m%d"), "1900 1 2 0 0 0 2 2");
	SP_EXPECT_STR(strp("123", "%m%d"), "1900 12 3 0 0 0 1 337");
	SP_EXPECT_STR(strp("Mon Feb  5 2024", "%a %b %d %Y"), "2024 2 5 0 0 0 1 36");
	SP_EXPECT_STR(strp("07 pm", "%I %p"), "1900 1 1 19 0 0 1 1");
	SP_EXPECT_STR(strp("2024 060", "%Y %j"), "2024 2 29 0 0 0 4 60");
	SP_EXPECT_STR(strp("MAY 1", "%B %d"), "1900 5 1 0 0 0 2 121");
	SP_EXPECT_STR(strp("t", "T"), "1900 1 1 0 0 0 1 1");
	SP_EXPECT_STR(strp("2024-05-01x", "%Y-%m-%d"), "ValueError: unconverted data remains: x");
	SP_EXPECT_STR(strp("2024-02-30", "%Y-%m-%d"), "ValueError: day is out of range for month");
	SP_EXPECT_STR(strp("x", "%Q"), "ValueError: 'Q' is a bad directive in format '%Q'");
	SP_EXPECT_STR(strp("  5", "%d"), "ValueError: time data '  5' does not match format '%d'");

	SP_EXPECT(sp_time_strptime("2024-05-01T12:30:00", "%Y-%m-%dT%H:%M:%S", &tm, NULL) == 0);
	SP_EXPECT(sp_time_mktime(&tm) == 1714566600.0);
	SP_EXPECT(sp_datetime_strptime("2024-05-01T12:30:00.5+0200", "%Y-%m-%dT%H:%M:%S.%f%z",
				       &dt) == 0);
	SP_EXPECT_STR(sp_datetime_isoformat(&dt, 'T', NULL), "2024-05-01T12:30:00.500000+02:00");
}

/**
 * @brief Arithmetic, comparison and field checks.
 */

static void test_arith(void)
{
	struct sp_datetime dt = sample(), later, start, naive, end;

	SP_EXPECT(sp_datetime_add(&dt, 86400.5, &later) == 0);
	SP_EXPECT_STR(sp_datetime_isoformat(&later, 'T', NULL), "2024-03-01T13:05:09.500250+00:00");
	sp_datetime_make(2024, 1, 1, 0, 0, 0, 0, true, 0, &start);
	SP_EXPECT(sp_datetime_diff(&dt, &start) == 5144709.00025);
	SP_EXPECT(sp_datetime_cmp(&dt, &start) > 0);
	sp_datetime_make(2024, 1, 1, 0, 0, 0, 0, false, 0, &naive);
	sp_datetime_diff(&dt, &naive);
	SP_EXPECT_STR(sp_err_format(),
		      "TypeError: can't subtract offset-naive and offset-aware datetimes");
	sp_err_clear();
	sp_datetime_make(9999, 12, 31, 0, 0, 0, 0, false, 0, &end);
	SP_EXPECT(sp_datetime_add(&end, 86400, &later) < 0);
	SP_EXPECT_STR(sp_err_format(), "OverflowError: date value out of range");
	sp_err_clear();

	SP_EXPECT(sp_datetime_make(0, 1, 1, 0, 0, 0, 0, false, 0, &naive) < 0);
	SP_EXPECT_STR(sp_err_msg(), "year 0 is out of range");
	sp_err_clear();
	SP_EXPECT(sp_datetime_make(2023, 2, 29, 0, 0, 0, 0, false, 0, &naive) < 0);
	SP_EXPECT_STR(sp_err_msg(), "day is out of range for month");
	sp_err_clear();
}

/**
 * @brief Clocks advance and sleep refuses a negative length.
 */

static void test_clocks(void)
{
	double t0 = sp_time_monotonic(), now = sp_time_now();
	int64_t n0 = sp_time_monotonic_ns();
	struct sp_datetime dt;

	SP_EXPECT(sp_time_sleep(0.02) == 0);
	SP_EXPECT(sp_time_monotonic() - t0 >= 0.019);
	SP_EXPECT(sp_time_monotonic_ns() - n0 >= 19000000);
	SP_EXPECT(sp_time_perf_counter() > 0);
	SP_EXPECT(now > 1.7e9 && sp_time_ns() / 1000000000 >= (int64_t)now);
	SP_EXPECT(sp_time_sleep(-1) < 0);
	SP_EXPECT_STR(sp_err_format(), "ValueError: sleep length must be non-negative");
	sp_err_clear();

	dt = sp_datetime_now(true);
	SP_EXPECT(dt.aware && sp_endswith(sp_datetime_now_iso(true, "seconds"), "+00:00"));
	SP_EXPECT(strlen(sp_date_today_isoformat()) == 10);
	SP_EXPECT(strlen(sp_datetime_now_iso(false, "seconds")) == 19);
}

/**
 * @brief Runs every test in UTC.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	setenv("TZ", "UTC", 1);
	tzset();
	SP_RUN(test_isoformat);
	SP_RUN(test_fromisoformat);
	SP_RUN(test_timestamp);
	SP_RUN(test_strftime);
	SP_RUN(test_strptime);
	SP_RUN(test_arith);
	SP_RUN(test_clocks);

	return sp_test_report();
}
