/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Clocks, sleeping, broken-down times and date-time values.
 *
 * The sp_time_ functions work on seconds since the epoch as a double and on
 * struct tm; Datetime is a date-time value with an optional fixed
 * UTC offset, formatted and parsed in ISO 8601 the way the rest of the
 * harness writes its timestamps. Names of days and months are always the
 * English ones, whatever the locale.
 */

#ifndef SP_TIME_H
#define SP_TIME_H

#include <time.h>

#include <common/sp_core.h>

class Datetime;

/**
 * @brief Current time in seconds since the epoch.
 *
 * @return The time, with sub-second precision.
 */

double sp_time_now(void);

/**
 * @brief Current time in nanoseconds since the epoch.
 *
 * @return The time.
 */

int64_t sp_time_ns(void);

/**
 * @brief Seconds of a clock that never goes back, for measuring intervals.
 *
 * @return The clock's value; only differences are meaningful.
 */

double sp_time_monotonic(void);

/**
 * @brief sp_time_monotonic() in nanoseconds.
 *
 * @return The clock's value.
 */

int64_t sp_time_monotonic_ns(void);

/**
 * @brief Seconds of the highest-resolution clock, for timing code.
 *
 * @return The clock's value; only differences are meaningful.
 */

double sp_time_perf_counter(void);

/**
 * @brief sp_time_perf_counter() in nanoseconds.
 *
 * @return The clock's value.
 */

int64_t sp_time_perf_counter_ns(void);

/**
 * @brief Suspends the calling thread, waking up early for SIGINT.
 *
 * Other signals do not shorten the sleep.
 *
 * @param seconds  Duration.
 * @return 0, or -1 with a pending error.
 * @exception ValueError "sleep length must be non-negative".
 * @exception KeyboardInterrupt when SIGINT arrived before or during the sleep.
 */

int sp_time_sleep(double seconds);

/**
 * @brief Short name of sp_time_sleep().
 */

#define sp_sleep(seconds) sp_time_sleep(seconds)

/**
 * @brief Breaks a time down in the local time zone.
 *
 * The fraction of a second is dropped (rounded towards minus infinity).
 *
 * @param when  Seconds since the epoch.
 * @param out   Receives the fields, tm_gmtoff and tm_zone included.
 * @return 0, or -1 with a pending error.
 * @exception OverflowError "timestamp out of range for platform time_t".
 */

int sp_time_localtime(double when, struct tm *out);

/**
 * @brief Breaks a time down in UTC; tm_zone is "GMT", as %Z prints it.
 *
 * @param when  Seconds since the epoch.
 * @param out   Receives the fields.
 * @return 0, or -1 with a pending error.
 * @exception OverflowError "timestamp out of range for platform time_t".
 */

int sp_time_gmtime(double when, struct tm *out);

/**
 * @brief Seconds since the epoch of a local broken-down time.
 *
 * A tm_isdst of -1 lets the system find whether summer time applies.
 *
 * @param tm  Fields; the input is not modified.
 * @return The time; -1 with a pending error (test sp_err()).
 * @exception OverflowError "mktime argument out of range".
 */

double sp_time_mktime(const struct tm *tm);

/**
 * @brief Formats a broken-down time with strftime() directives.
 *
 * @param fmt  Format.
 * @param tm   Fields, as given by sp_time_localtime() or sp_time_gmtime().
 * @return The text.
 */

char *sp_time_strftime_tm(const char *fmt, const struct tm *tm);

/**
 * @brief Formats a moment with strftime() directives, in local time or UTC.
 *
 * sp_time_strftime(fmt, sp_time_now(), true) formats the current local time.
 *
 * @param fmt    Format.
 * @param when   Seconds since the epoch.
 * @param local  Local time zone; false is UTC.
 * @return The text; NULL with a pending error.
 * @exception OverflowError when when is out of range.
 */

char *sp_time_strftime(const char *fmt, double when, bool local);

/**
 * @brief Parses a time with strptime directives, as the time module does.
 *
 * Supported: %Y %y %m %d %H %I %M %S %f %j %p %b %B %a %A %z %Z %%; any
 * other directive is refused. Names and AM/PM are case-insensitive, whitespace in the
 * format matches one or more white-space characters, and a numeric field
 * takes the most digits that keep the rest of the text matching. Missing
 * fields default to 1900-01-01 00:00:00; tm_wday and tm_yday are computed
 * and tm_isdst is -1 (1 or 0 with %Z naming the local zone).
 *
 * @param text  Text to parse.
 * @param fmt   Format.
 * @param out   Receives the fields.
 * @param us    Receives the %f microseconds; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception ValueError "time data '...' does not match format '...'",
 *            "unconverted data remains: ...", or "'%q' is a bad directive in
 *            format '...'".
 */

int sp_time_strptime(const char *text, const char *fmt, struct tm *out, int *us);

/**
 * @brief A date and time, with or without a fixed UTC offset.
 *
 * For an aware value, us is the instant (microseconds since
 * 1970-01-01T00:00:00Z) and the fields read on its clock are us plus
 * offset. For a naive value, us is the wall-clock time counted as if it were
 * UTC, and offset is 0.
 */

class Datetime {
public:
	int64_t us;		/**< Microseconds, see above. */
	int32_t offset;		/**< UTC offset in seconds of an aware value. */
	bool aware;		/**< Carries a UTC offset. */
	const char *tzname;	/**< Zone name of an aware value; NULL derives it from offset. */

	/**
	 * @brief Builds a date-time from its fields, checking each.
	 *
	 * @param year    1 to 9999.
	 * @param month   1 to 12.
	 * @param day     1 to the length of the month.
	 * @param hour    0 to 23.
	 * @param minute  0 to 59.
	 * @param second  0 to 59.
	 * @param us      0 to 999999.
	 * @param aware   Attach the offset.
	 * @param offset  UTC offset in seconds, strictly between -86400 and 86400.
	 * @param out     Receives the value.
	 * @return 0, or -1 with a pending error.
	 * @exception ValueError "year 0 is out of range", "month must be in 1..12",
	 *            "day is out of range for month", "hour must be in 0..23", ...
	 */

	static int make(int year, int month, int day, int hour, int minute, int second, int us,
			bool aware, int32_t offset, Datetime *out);

	/**
	 * @brief The current date-time.
	 *
	 * @param utc  An aware value in UTC; false gives the naive local time.
	 * @return The value.
	 */

	static Datetime now(bool utc);

	/**
	 * @brief The current UTC date-time as a naive value.
	 *
	 * @return The value.
	 */

	static Datetime utcnow();

	/**
	 * @brief The date-time of a timestamp.
	 *
	 * The timestamp is rounded to the microsecond, halves to even.
	 *
	 * @param when  Seconds since the epoch.
	 * @param utc   An aware value in UTC; false gives the naive local time.
	 * @param out   Receives the value.
	 * @return 0, or -1 with a pending error.
	 * @exception ValueError "year 10000 is out of range".
	 * @exception OverflowError "timestamp out of range for platform time_t".
	 */

	static int fromtimestamp(double when, bool utc, Datetime *out);

	/**
	 * @brief Seconds since the epoch of a date-time.
	 *
	 * A naive value is taken as local time.
	 *
	 * @return The timestamp.
	 */

	double timestamp() const;

	/**
	 * @brief Converts a date-time to UTC or to the local time zone.
	 *
	 * A naive value is taken as local time first. The result is aware.
	 *
	 * @param utc  Convert to UTC; false converts to the local zone and its offset.
	 * @return The converted value.
	 */

	Datetime astimezone(bool utc) const;

	/**
	 * @brief Fields of a date-time on its own clock.
	 *
	 * @param tm  Receives year to second, tm_wday, tm_yday, tm_gmtoff and tm_zone;
	 *            tm_isdst is -1.
	 * @param us  Receives the microseconds; may be NULL.
	 */

	void fields(struct tm *tm, int *us) const;

	/**
	 * @brief ISO 8601 text of a date-time: "2024-05-01T12:30:00.250000+00:00".
	 *
	 * The microseconds are left out when they are 0 under timespec "auto", and
	 * the offset is written for an aware value only.
	 *
	 * @param sep       Character between date and time, usually 'T'.
	 * @param timespec  "auto", "hours", "minutes", "seconds", "milliseconds" or
	 *                  "microseconds"; NULL is "auto".
	 * @return The text; NULL with a pending error.
	 * @exception ValueError "Unknown timespec value".
	 */

	char *isoformat(char sep, const char *timespec) const;

	/**
	 * @brief ISO 8601 text of the date part: "2024-05-01".
	 *
	 * @return The text.
	 */

	char *date_isoformat() const;

	/**
	 * @brief The current date-time in ISO 8601, in one call.
	 *
	 * Datetime::now_iso(true, "seconds") gives "2024-05-01T12:30:00+00:00".
	 *
	 * @param utc       Aware UTC value; false is the naive local time.
	 * @param timespec  As Datetime::isoformat(); NULL is "auto".
	 * @return The text; NULL with a pending error.
	 * @exception ValueError "Unknown timespec value".
	 */

	static char *now_iso(bool utc, const char *timespec);

	/**
	 * @brief Parses ISO 8601 text as the date-time constructor from it does.
	 *
	 * Accepts "YYYY-MM-DD", "YYYYMMDD" and week dates "YYYY-Www[-D]", followed
	 * by any separator character and a time "HH[:MM[:SS[.f...]]]" or
	 * "HHMM[SS[.f...]]" ("," also starts the fraction; digits past the sixth
	 * are dropped), then "Z" or an offset "+HH[:MM[:SS[.ffffff]]]".
	 *
	 * @param text  Text to parse.
	 * @param out   Receives the value; aware when an offset was given.
	 * @return 0, or -1 with a pending error.
	 * @exception ValueError "Invalid isoformat string: '...'" for a malformed
	 *            text; a field out of range gets the message of
	 *            Datetime::make(), such as "month must be in 1..12".
	 */

	static int fromisoformat(const char *text, Datetime *out);

	/**
	 * @brief Formats a date-time with strftime() directives.
	 *
	 * %f is the microseconds on six digits, %z the offset "+HHMM" ("" for a
	 * naive value), %:z the offset "+HH:MM" and %Z the zone name ("UTC" for
	 * offset 0, "UTC+01:00" for an unnamed offset, "" for a naive value).
	 *
	 * @param fmt  Format.
	 * @return The text.
	 */

	char *strftime(const char *fmt) const;

	/**
	 * @brief Parses a date-time with strptime directives.
	 *
	 * Same directives as sp_time_strptime(); a %z in the text makes the value
	 * aware.
	 *
	 * @param text  Text to parse.
	 * @param fmt   Format.
	 * @param out   Receives the value.
	 * @return 0, or -1 with a pending error.
	 * @exception ValueError as sp_time_strptime().
	 */

	static int strptime(const char *text, const char *fmt, Datetime *out);

	/**
	 * @brief Adds a duration to a date-time.
	 *
	 * @param seconds  Duration, negative to go back; rounded to the microsecond.
	 * @param out      Receives the result, with the offset of dt.
	 * @return 0, or -1 with a pending error.
	 * @exception OverflowError "date value out of range".
	 */

	int add(double seconds, Datetime *out) const;

	/**
	 * @brief Duration from b to a, in seconds: a - b.
	 *
	 * @param b  Earlier value.
	 * @return The difference; 0 with a pending error (test sp_err()).
	 * @exception TypeError "can't subtract offset-naive and offset-aware datetimes".
	 */

	double diff(const Datetime *b) const;

	/**
	 * @brief Orders two date-times by the instant they denote.
	 *
	 * @param b  Second value.
	 * @return Negative, zero or positive; 0 with a pending error (test sp_err()).
	 * @exception TypeError "can't compare offset-naive and offset-aware datetimes".
	 */

	int cmp(const Datetime *b) const;
};

/**
 * @brief Today's local date in ISO 8601: "2024-05-01".
 *
 * @return The text.
 */

char *sp_date_today_isoformat(void);

#endif
