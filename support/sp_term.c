/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The terminal: ANSI sequences and visible widths, tty modes, key reading,
 * the status line and its spinner, line input with editing, history and
 * completion (libedit), and password input.
 */

#include "sp_term.h"

#include <editline/readline.h>
#include <errno.h>
#include <fcntl.h>
#include <langinfo.h>
#include <locale.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "sp_coll.h"

#define ESC_TIMEOUT 0.05
#define QUOTE_NEXT 0x16

const struct sp_exc_type TermiosError = { "termios.error", &Exception };

/** An inclusive range of code points. */

struct cp_range {
	uint32_t first;
	uint32_t last;
};

/*
 * Unicode 15.0. Zero width: the nonspacing and enclosing marks, the format
 * characters but the soft hyphen, and the Hangul medial and final jamo.
 * Wide: East Asian Width W and F.
 */

static const struct cp_range zero_width[] = {
	{ 0x0300, 0x036F }, { 0x0483, 0x0489 }, { 0x0591, 0x05BD }, { 0x05BF, 0x05BF },
	{ 0x05C1, 0x05C2 }, { 0x05C4, 0x05C5 }, { 0x05C7, 0x05C7 }, { 0x0600, 0x0605 },
	{ 0x0610, 0x061A }, { 0x061C, 0x061C }, { 0x064B, 0x065F }, { 0x0670, 0x0670 },
	{ 0x06D6, 0x06DD }, { 0x06DF, 0x06E4 }, { 0x06E7, 0x06E8 }, { 0x06EA, 0x06ED },
	{ 0x070F, 0x070F }, { 0x0711, 0x0711 }, { 0x0730, 0x074A }, { 0x07A6, 0x07B0 },
	{ 0x07EB, 0x07F3 }, { 0x07FD, 0x07FD }, { 0x0816, 0x0819 }, { 0x081B, 0x0823 },
	{ 0x0825, 0x0827 }, { 0x0829, 0x082D }, { 0x0859, 0x085B }, { 0x0890, 0x0891 },
	{ 0x0898, 0x089F }, { 0x08CA, 0x0902 }, { 0x093A, 0x093A }, { 0x093C, 0x093C },
	{ 0x0941, 0x0948 }, { 0x094D, 0x094D }, { 0x0951, 0x0957 }, { 0x0962, 0x0963 },
	{ 0x0981, 0x0981 }, { 0x09BC, 0x09BC }, { 0x09C1, 0x09C4 }, { 0x09CD, 0x09CD },
	{ 0x09E2, 0x09E3 }, { 0x09FE, 0x09FE }, { 0x0A01, 0x0A02 }, { 0x0A3C, 0x0A3C },
	{ 0x0A41, 0x0A42 }, { 0x0A47, 0x0A48 }, { 0x0A4B, 0x0A4D }, { 0x0A51, 0x0A51 },
	{ 0x0A70, 0x0A71 }, { 0x0A75, 0x0A75 }, { 0x0A81, 0x0A82 }, { 0x0ABC, 0x0ABC },
	{ 0x0AC1, 0x0AC5 }, { 0x0AC7, 0x0AC8 }, { 0x0ACD, 0x0ACD }, { 0x0AE2, 0x0AE3 },
	{ 0x0AFA, 0x0AFF }, { 0x0B01, 0x0B01 }, { 0x0B3C, 0x0B3C }, { 0x0B3F, 0x0B3F },
	{ 0x0B41, 0x0B44 }, { 0x0B4D, 0x0B4D }, { 0x0B55, 0x0B56 }, { 0x0B62, 0x0B63 },
	{ 0x0B82, 0x0B82 }, { 0x0BC0, 0x0BC0 }, { 0x0BCD, 0x0BCD }, { 0x0C00, 0x0C00 },
	{ 0x0C04, 0x0C04 }, { 0x0C3C, 0x0C3C }, { 0x0C3E, 0x0C40 }, { 0x0C46, 0x0C48 },
	{ 0x0C4A, 0x0C4D }, { 0x0C55, 0x0C56 }, { 0x0C62, 0x0C63 }, { 0x0C81, 0x0C81 },
	{ 0x0CBC, 0x0CBC }, { 0x0CBF, 0x0CBF }, { 0x0CC6, 0x0CC6 }, { 0x0CCC, 0x0CCD },
	{ 0x0CE2, 0x0CE3 }, { 0x0D00, 0x0D01 }, { 0x0D3B, 0x0D3C }, { 0x0D41, 0x0D44 },
	{ 0x0D4D, 0x0D4D }, { 0x0D62, 0x0D63 }, { 0x0D81, 0x0D81 }, { 0x0DCA, 0x0DCA },
	{ 0x0DD2, 0x0DD4 }, { 0x0DD6, 0x0DD6 }, { 0x0E31, 0x0E31 }, { 0x0E34, 0x0E3A },
	{ 0x0E47, 0x0E4E }, { 0x0EB1, 0x0EB1 }, { 0x0EB4, 0x0EBC }, { 0x0EC8, 0x0ECE },
	{ 0x0F18, 0x0F19 }, { 0x0F35, 0x0F35 }, { 0x0F37, 0x0F37 }, { 0x0F39, 0x0F39 },
	{ 0x0F71, 0x0F7E }, { 0x0F80, 0x0F84 }, { 0x0F86, 0x0F87 }, { 0x0F8D, 0x0F97 },
	{ 0x0F99, 0x0FBC }, { 0x0FC6, 0x0FC6 }, { 0x102D, 0x1030 }, { 0x1032, 0x1037 },
	{ 0x1039, 0x103A }, { 0x103D, 0x103E }, { 0x1058, 0x1059 }, { 0x105E, 0x1060 },
	{ 0x1071, 0x1074 }, { 0x1082, 0x1082 }, { 0x1085, 0x1086 }, { 0x108D, 0x108D },
	{ 0x109D, 0x109D }, { 0x1160, 0x11FF }, { 0x135D, 0x135F }, { 0x1712, 0x1714 },
	{ 0x1732, 0x1733 }, { 0x1752, 0x1753 }, { 0x1772, 0x1773 }, { 0x17B4, 0x17B5 },
	{ 0x17B7, 0x17BD }, { 0x17C6, 0x17C6 }, { 0x17C9, 0x17D3 }, { 0x17DD, 0x17DD },
	{ 0x180B, 0x180F }, { 0x1885, 0x1886 }, { 0x18A9, 0x18A9 }, { 0x1920, 0x1922 },
	{ 0x1927, 0x1928 }, { 0x1932, 0x1932 }, { 0x1939, 0x193B }, { 0x1A17, 0x1A18 },
	{ 0x1A1B, 0x1A1B }, { 0x1A56, 0x1A56 }, { 0x1A58, 0x1A5E }, { 0x1A60, 0x1A60 },
	{ 0x1A62, 0x1A62 }, { 0x1A65, 0x1A6C }, { 0x1A73, 0x1A7C }, { 0x1A7F, 0x1A7F },
	{ 0x1AB0, 0x1ACE }, { 0x1B00, 0x1B03 }, { 0x1B34, 0x1B34 }, { 0x1B36, 0x1B3A },
	{ 0x1B3C, 0x1B3C }, { 0x1B42, 0x1B42 }, { 0x1B6B, 0x1B73 }, { 0x1B80, 0x1B81 },
	{ 0x1BA2, 0x1BA5 }, { 0x1BA8, 0x1BA9 }, { 0x1BAB, 0x1BAD }, { 0x1BE6, 0x1BE6 },
	{ 0x1BE8, 0x1BE9 }, { 0x1BED, 0x1BED }, { 0x1BEF, 0x1BF1 }, { 0x1C2C, 0x1C33 },
	{ 0x1C36, 0x1C37 }, { 0x1CD0, 0x1CD2 }, { 0x1CD4, 0x1CE0 }, { 0x1CE2, 0x1CE8 },
	{ 0x1CED, 0x1CED }, { 0x1CF4, 0x1CF4 }, { 0x1CF8, 0x1CF9 }, { 0x1DC0, 0x1DFF },
	{ 0x200B, 0x200F }, { 0x202A, 0x202E }, { 0x2060, 0x2064 }, { 0x2066, 0x206F },
	{ 0x20D0, 0x20F0 }, { 0x2CEF, 0x2CF1 }, { 0x2D7F, 0x2D7F }, { 0x2DE0, 0x2DFF },
	{ 0x302A, 0x302D }, { 0x3099, 0x309A }, { 0xA66F, 0xA672 }, { 0xA674, 0xA67D },
	{ 0xA69E, 0xA69F }, { 0xA6F0, 0xA6F1 }, { 0xA802, 0xA802 }, { 0xA806, 0xA806 },
	{ 0xA80B, 0xA80B }, { 0xA825, 0xA826 }, { 0xA82C, 0xA82C }, { 0xA8C4, 0xA8C5 },
	{ 0xA8E0, 0xA8F1 }, { 0xA8FF, 0xA8FF }, { 0xA926, 0xA92D }, { 0xA947, 0xA951 },
	{ 0xA980, 0xA982 }, { 0xA9B3, 0xA9B3 }, { 0xA9B6, 0xA9B9 }, { 0xA9BC, 0xA9BD },
	{ 0xA9E5, 0xA9E5 }, { 0xAA29, 0xAA2E }, { 0xAA31, 0xAA32 }, { 0xAA35, 0xAA36 },
	{ 0xAA43, 0xAA43 }, { 0xAA4C, 0xAA4C }, { 0xAA7C, 0xAA7C }, { 0xAAB0, 0xAAB0 },
	{ 0xAAB2, 0xAAB4 }, { 0xAAB7, 0xAAB8 }, { 0xAABE, 0xAABF }, { 0xAAC1, 0xAAC1 },
	{ 0xAAEC, 0xAAED }, { 0xAAF6, 0xAAF6 }, { 0xABE5, 0xABE5 }, { 0xABE8, 0xABE8 },
	{ 0xABED, 0xABED }, { 0xFB1E, 0xFB1E }, { 0xFE00, 0xFE0F }, { 0xFE20, 0xFE2F },
	{ 0xFEFF, 0xFEFF }, { 0xFFF9, 0xFFFB }, { 0x101FD, 0x101FD }, { 0x102E0, 0x102E0 },
	{ 0x10376, 0x1037A }, { 0x10A01, 0x10A03 }, { 0x10A05, 0x10A06 }, { 0x10A0C, 0x10A0F },
	{ 0x10A38, 0x10A3A }, { 0x10A3F, 0x10A3F }, { 0x10AE5, 0x10AE6 }, { 0x10D24, 0x10D27 },
	{ 0x10EAB, 0x10EAC }, { 0x10EFD, 0x10EFF }, { 0x10F46, 0x10F50 }, { 0x10F82, 0x10F85 },
	{ 0x11001, 0x11001 }, { 0x11038, 0x11046 }, { 0x11070, 0x11070 }, { 0x11073, 0x11074 },
	{ 0x1107F, 0x11081 }, { 0x110B3, 0x110B6 }, { 0x110B9, 0x110BA }, { 0x110BD, 0x110BD },
	{ 0x110C2, 0x110C2 }, { 0x110CD, 0x110CD }, { 0x11100, 0x11102 }, { 0x11127, 0x1112B },
	{ 0x1112D, 0x11134 }, { 0x11173, 0x11173 }, { 0x11180, 0x11181 }, { 0x111B6, 0x111BE },
	{ 0x111C9, 0x111CC }, { 0x111CF, 0x111CF }, { 0x1122F, 0x11231 }, { 0x11234, 0x11234 },
	{ 0x11236, 0x11237 }, { 0x1123E, 0x1123E }, { 0x11241, 0x11241 }, { 0x112DF, 0x112DF },
	{ 0x112E3, 0x112EA }, { 0x11300, 0x11301 }, { 0x1133B, 0x1133C }, { 0x11340, 0x11340 },
	{ 0x11366, 0x1136C }, { 0x11370, 0x11374 }, { 0x11438, 0x1143F }, { 0x11442, 0x11444 },
	{ 0x11446, 0x11446 }, { 0x1145E, 0x1145E }, { 0x114B3, 0x114B8 }, { 0x114BA, 0x114BA },
	{ 0x114BF, 0x114C0 }, { 0x114C2, 0x114C3 }, { 0x115B2, 0x115B5 }, { 0x115BC, 0x115BD },
	{ 0x115BF, 0x115C0 }, { 0x115DC, 0x115DD }, { 0x11633, 0x1163A }, { 0x1163D, 0x1163D },
	{ 0x1163F, 0x11640 }, { 0x116AB, 0x116AB }, { 0x116AD, 0x116AD }, { 0x116B0, 0x116B5 },
	{ 0x116B7, 0x116B7 }, { 0x1171D, 0x1171F }, { 0x11722, 0x11725 }, { 0x11727, 0x1172B },
	{ 0x1182F, 0x11837 }, { 0x11839, 0x1183A }, { 0x1193B, 0x1193C }, { 0x1193E, 0x1193E },
	{ 0x11943, 0x11943 }, { 0x119D4, 0x119D7 }, { 0x119DA, 0x119DB }, { 0x119E0, 0x119E0 },
	{ 0x11A01, 0x11A0A }, { 0x11A33, 0x11A38 }, { 0x11A3B, 0x11A3E }, { 0x11A47, 0x11A47 },
	{ 0x11A51, 0x11A56 }, { 0x11A59, 0x11A5B }, { 0x11A8A, 0x11A96 }, { 0x11A98, 0x11A99 },
	{ 0x11C30, 0x11C36 }, { 0x11C38, 0x11C3D }, { 0x11C3F, 0x11C3F }, { 0x11C92, 0x11CA7 },
	{ 0x11CAA, 0x11CB0 }, { 0x11CB2, 0x11CB3 }, { 0x11CB5, 0x11CB6 }, { 0x11D31, 0x11D36 },
	{ 0x11D3A, 0x11D3A }, { 0x11D3C, 0x11D3D }, { 0x11D3F, 0x11D45 }, { 0x11D47, 0x11D47 },
	{ 0x11D90, 0x11D91 }, { 0x11D95, 0x11D95 }, { 0x11D97, 0x11D97 }, { 0x11EF3, 0x11EF4 },
	{ 0x11F00, 0x11F01 }, { 0x11F36, 0x11F3A }, { 0x11F40, 0x11F40 }, { 0x11F42, 0x11F42 },
	{ 0x13430, 0x13440 }, { 0x13447, 0x13455 }, { 0x16AF0, 0x16AF4 }, { 0x16B30, 0x16B36 },
	{ 0x16F4F, 0x16F4F }, { 0x16F8F, 0x16F92 }, { 0x16FE4, 0x16FE4 }, { 0x1BC9D, 0x1BC9E },
	{ 0x1BCA0, 0x1BCA3 }, { 0x1CF00, 0x1CF2D }, { 0x1CF30, 0x1CF46 }, { 0x1D167, 0x1D169 },
	{ 0x1D173, 0x1D182 }, { 0x1D185, 0x1D18B }, { 0x1D1AA, 0x1D1AD }, { 0x1D242, 0x1D244 },
	{ 0x1DA00, 0x1DA36 }, { 0x1DA3B, 0x1DA6C }, { 0x1DA75, 0x1DA75 }, { 0x1DA84, 0x1DA84 },
	{ 0x1DA9B, 0x1DA9F }, { 0x1DAA1, 0x1DAAF }, { 0x1E000, 0x1E006 }, { 0x1E008, 0x1E018 },
	{ 0x1E01B, 0x1E021 }, { 0x1E023, 0x1E024 }, { 0x1E026, 0x1E02A }, { 0x1E08F, 0x1E08F },
	{ 0x1E130, 0x1E136 }, { 0x1E2AE, 0x1E2AE }, { 0x1E2EC, 0x1E2EF }, { 0x1E4EC, 0x1E4EF },
	{ 0x1E8D0, 0x1E8D6 }, { 0x1E944, 0x1E94A }, { 0xE0001, 0xE0001 }, { 0xE0020, 0xE007F },
	{ 0xE0100, 0xE01EF },
};

static const struct cp_range wide[] = {
	{ 0x1100, 0x115F }, { 0x231A, 0x231B }, { 0x2329, 0x232A }, { 0x23E9, 0x23EC },
	{ 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 }, { 0x25FD, 0x25FE }, { 0x2614, 0x2615 },
	{ 0x2648, 0x2653 }, { 0x267F, 0x267F }, { 0x2693, 0x2693 }, { 0x26A1, 0x26A1 },
	{ 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 }, { 0x26CE, 0x26CE },
	{ 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA }, { 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 },
	{ 0x26FA, 0x26FA }, { 0x26FD, 0x26FD }, { 0x2705, 0x2705 }, { 0x270A, 0x270B },
	{ 0x2728, 0x2728 }, { 0x274C, 0x274C }, { 0x274E, 0x274E }, { 0x2753, 0x2755 },
	{ 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF },
	{ 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 }, { 0x2E80, 0x2E99 },
	{ 0x2E9B, 0x2EF3 }, { 0x2F00, 0x2FD5 }, { 0x2FF0, 0x2FFB }, { 0x3000, 0x303E },
	{ 0x3041, 0x3096 }, { 0x3099, 0x30FF }, { 0x3105, 0x312F }, { 0x3131, 0x318E },
	{ 0x3190, 0x31E3 }, { 0x31F0, 0x321E }, { 0x3220, 0x3247 }, { 0x3250, 0x4DBF },
	{ 0x4E00, 0xA48C }, { 0xA490, 0xA4C6 }, { 0xA960, 0xA97C }, { 0xAC00, 0xD7A3 },
	{ 0xF900, 0xFAFF }, { 0xFE10, 0xFE19 }, { 0xFE30, 0xFE52 }, { 0xFE54, 0xFE66 },
	{ 0xFE68, 0xFE6B }, { 0xFF01, 0xFF60 }, { 0xFFE0, 0xFFE6 }, { 0x16FE0, 0x16FE4 },
	{ 0x16FF0, 0x16FF1 }, { 0x17000, 0x187F7 }, { 0x18800, 0x18CD5 }, { 0x18D00, 0x18D08 },
	{ 0x1AFF0, 0x1AFF3 }, { 0x1AFF5, 0x1AFFB }, { 0x1AFFD, 0x1AFFE }, { 0x1B000, 0x1B122 },
	{ 0x1B132, 0x1B132 }, { 0x1B150, 0x1B152 }, { 0x1B155, 0x1B155 }, { 0x1B164, 0x1B167 },
	{ 0x1B170, 0x1B2FB }, { 0x1F004, 0x1F004 }, { 0x1F0CF, 0x1F0CF }, { 0x1F18E, 0x1F18E },
	{ 0x1F191, 0x1F19A }, { 0x1F200, 0x1F202 }, { 0x1F210, 0x1F23B }, { 0x1F240, 0x1F248 },
	{ 0x1F250, 0x1F251 }, { 0x1F260, 0x1F265 }, { 0x1F300, 0x1F320 }, { 0x1F32D, 0x1F335 },
	{ 0x1F337, 0x1F37C }, { 0x1F37E, 0x1F393 }, { 0x1F3A0, 0x1F3CA }, { 0x1F3CF, 0x1F3D3 },
	{ 0x1F3E0, 0x1F3F0 }, { 0x1F3F4, 0x1F3F4 }, { 0x1F3F8, 0x1F43E }, { 0x1F440, 0x1F440 },
	{ 0x1F442, 0x1F4FC }, { 0x1F4FF, 0x1F53D }, { 0x1F54B, 0x1F54E }, { 0x1F550, 0x1F567 },
	{ 0x1F57A, 0x1F57A }, { 0x1F595, 0x1F596 }, { 0x1F5A4, 0x1F5A4 }, { 0x1F5FB, 0x1F64F },
	{ 0x1F680, 0x1F6C5 }, { 0x1F6CC, 0x1F6CC }, { 0x1F6D0, 0x1F6D2 }, { 0x1F6D5, 0x1F6D7 },
	{ 0x1F6DC, 0x1F6DF }, { 0x1F6EB, 0x1F6EC }, { 0x1F6F4, 0x1F6FC }, { 0x1F7E0, 0x1F7EB },
	{ 0x1F7F0, 0x1F7F0 }, { 0x1F90C, 0x1F93A }, { 0x1F93C, 0x1F945 }, { 0x1F947, 0x1F9FF },
	{ 0x1FA70, 0x1FA7C }, { 0x1FA80, 0x1FA88 }, { 0x1FA90, 0x1FABD }, { 0x1FABF, 0x1FAC5 },
	{ 0x1FACE, 0x1FADB }, { 0x1FAE0, 0x1FAE8 }, { 0x1FAF0, 0x1FAF8 }, { 0x20000, 0x2FFFD },
	{ 0x30000, 0x3FFFD },
};

/**
 * @brief Seconds on the monotonic clock.
 *
 * @return A time that only differences of are meaningful.
 */

static double mono_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Length of the colour sequence a string starts with.
 *
 * @param s  Text.
 * @return The bytes of ESC [ digits-and-semicolons m, or 0.
 */

static size_t sgr_len(const char *s)
{
	size_t i = 2;

	if (s[0] != '\033' || s[1] != '[')
		return 0;

	while ((s[i] >= '0' && s[i] <= '9') || s[i] == ';')
		i++;

	return s[i] == 'm' ? i + 1 : 0;
}

/**
 * @brief Length of the CSI sequence a string starts with.
 *
 * @param s  Text.
 * @return The bytes of ESC [ parameters intermediates final, or 0.
 */

static size_t csi_len(const char *s)
{
	size_t i = 2;

	if (s[0] != '\033' || s[1] != '[')
		return 0;

	while (s[i] >= 0x30 && s[i] <= 0x3f)
		i++;

	while (s[i] >= 0x20 && s[i] <= 0x2f)
		i++;

	return (s[i] >= 0x40 && s[i] <= 0x7e) ? i + 1 : 0;
}

/**
 * @brief Length of the OSC sequence a string starts with.
 *
 * @param s  Text.
 * @return The bytes of ESC ] ... ended by BEL or ESC \, or 0 when unterminated.
 */

static size_t osc_len(const char *s)
{
	size_t i = 2;

	if (s[0] != '\033' || s[1] != ']')
		return 0;

	while (s[i] && s[i] != '\007' && s[i] != '\033')
		i++;

	if (s[i] == '\007')
		return i + 1;

	return (s[i] == '\033' && s[i + 1] == '\\') ? i + 2 : 0;
}

char *sp_term_strip_sgr(const char *s)
{
	struct sp_buf *out = sp_buf_new();
	size_t n;

	for (s = sp_or(s, ""); *s; s += n) {
		n = sgr_len(s);

		if (n)
			continue;

		sp_buf_addc(out, *s);
		n = 1;
	}

	return sp_strdup(sp_buf_str(out));
}

size_t sp_term_vlen(const char *s)
{
	return sp_cplen(sp_term_strip_sgr(s));
}

char *sp_term_strip_ansi(const char *s)
{
	struct sp_buf *out = sp_buf_new();
	size_t n;

	for (s = sp_or(s, ""); *s; s += n) {
		n = csi_len(s);

		if (!n)
			n = osc_len(s);

		if (n)
			continue;

		n = 1;

		if (*s != '\001' && *s != '\002')
			sp_buf_addc(out, *s);
	}

	return sp_strdup(sp_buf_str(out));
}

/**
 * @brief Looks a code point up in a sorted table of ranges.
 *
 * @param table  Ranges in increasing order.
 * @param count  Number of ranges.
 * @param cp     Code point.
 * @return True when a range holds it.
 */

static bool in_ranges(const struct cp_range *table, size_t count, uint32_t cp)
{
	size_t lo = 0, hi = count;

	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;

		if (cp < table[mid].first)
			hi = mid;
		else if (cp > table[mid].last)
			lo = mid + 1;
		else
			return true;
	}

	return false;
}

int sp_term_cp_width(uint32_t cp)
{
	if (cp < 0x20 || (cp >= 0x7f && cp < 0xa0))
		return 0;

	if (cp < 0x300)
		return 1;

	if (in_ranges(zero_width, SP_ARRAY_LEN(zero_width), cp))
		return 0;

	return in_ranges(wide, SP_ARRAY_LEN(wide), cp) ? 2 : 1;
}

size_t sp_term_width(const char *s)
{
	const char *p = sp_term_strip_ansi(s);
	size_t width = 0;

	while (*p)
		width += (size_t)sp_term_cp_width(sp_utf8_next(&p));

	return width;
}

char *sp_term_prompt_escape(const char *prompt)
{
	struct sp_buf *out = sp_buf_new();
	bool ignored = false;
	const char *s;
	size_t n;

	for (s = sp_or(prompt, ""); *s; s += n) {
		n = ignored ? 0 : csi_len(s);

		if (!n && !ignored)
			n = osc_len(s);

		if (n) {
			sp_buf_addc(out, '\001');
			sp_buf_addn(out, s, n);
			sp_buf_addc(out, '\002');
			continue;
		}

		if (*s == '\001')
			ignored = true;
		else if (*s == '\002')
			ignored = false;

		sp_buf_addc(out, *s);
		n = 1;
	}

	return sp_strdup(sp_buf_str(out));
}

bool sp_term_isatty(int fd)
{
	return isatty(fd) == 1;
}

/**
 * @brief Reads a terminal dimension from the environment.
 *
 * @param name  COLUMNS or LINES.
 * @return Its integer value, 0 when unset or not an integer.
 */

static int64_t env_dimension(const char *name)
{
	const char *text = getenv(name);
	int64_t value;

	if (!text || !sp_parse_int(text, &value))
		return 0;

	return value;
}

void sp_term_size_fallback(int *cols, int *lines, int fb_cols, int fb_lines)
{
	int64_t columns = env_dimension("COLUMNS"), rows = env_dimension("LINES");

	if (columns <= 0 || rows <= 0) {
		int asked_cols = fb_cols, asked_lines = fb_lines;
		struct winsize ws;

		if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) {
			asked_cols = ws.ws_col;
			asked_lines = ws.ws_row;
		}

		if (columns <= 0)
			columns = asked_cols ? asked_cols : fb_cols;

		if (rows <= 0)
			rows = asked_lines ? asked_lines : fb_lines;
	}

	if (cols)
		*cols = (int)columns;

	if (lines)
		*lines = (int)rows;
}

void sp_term_size(int *cols, int *lines)
{
	sp_term_size_fallback(cols, lines, 80, 24);
}

int sp_term_fd_size(int fd, int *cols, int *lines)
{
	struct winsize ws;

	if (ioctl(fd, TIOCGWINSZ, &ws) != 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	if (cols)
		*cols = ws.ws_col;

	if (lines)
		*lines = ws.ws_row;

	return 0;
}

enum sp_term_color_depth sp_term_color_depth(void)
{
	const char *term = sp_or(getenv("TERM"), "");
	const char *colorterm = sp_lower(sp_or(getenv("COLORTERM"), ""));

	if (getenv("NO_COLOR") || !*term || sp_streq(term, "dumb"))
		return SP_TERM_COLOR_NONE;

	if (sp_streq(colorterm, "truecolor") || sp_streq(colorterm, "24bit") ||
	    sp_contains(term, "direct") || sp_contains(term, "truecolor"))
		return SP_TERM_COLOR_TRUE;

	if (sp_contains(term, "256color"))
		return SP_TERM_COLOR_256;

	return SP_TERM_COLOR_16;
}

bool sp_term_color_enabled(int fd)
{
	return sp_term_isatty(fd) && sp_term_color_depth() != SP_TERM_COLOR_NONE;
}

/**
 * @brief Records a failed tty attribute call as the pending error.
 *
 * @param err  errno of the call.
 * @return -1.
 */

static int raise_termios(int err)
{
	sp_raise(&TermiosError, "(%d, %s)", err, sp_repr(strerror(err)));

	return -1;
}

int sp_term_getattr(int fd, struct termios *attrs)
{
	if (tcgetattr(fd, attrs) != 0)
		return raise_termios(errno);

	return 0;
}

int sp_term_setattr(int fd, int when, const struct termios *attrs)
{
	while (tcsetattr(fd, when, attrs) != 0) {
		if (errno != EINTR)
			return raise_termios(errno);
	}

	return 0;
}

void sp_term_cfmakeraw(struct termios *attrs)
{
	attrs->c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | IGNPAR | PARMRK | INPCK | ISTRIP | INLCR |
				      IGNCR | ICRNL | IXON | IXANY | IXOFF);
	attrs->c_oflag &= ~(tcflag_t)OPOST;
	attrs->c_cflag &= ~(tcflag_t)(PARENB | CSIZE);
	attrs->c_cflag |= CS8;
	attrs->c_lflag &= ~(tcflag_t)(ECHO | ECHOE | ECHOK | ECHONL | ICANON | IEXTEN | ISIG |
				      NOFLSH | TOSTOP);
	attrs->c_cc[VMIN] = 1;
	attrs->c_cc[VTIME] = 0;
}

void sp_term_cfmakecbreak(struct termios *attrs)
{
	attrs->c_lflag &= ~(tcflag_t)(ECHO | ICANON);
	attrs->c_cc[VMIN] = 1;
	attrs->c_cc[VTIME] = 0;
}

int sp_term_setraw(int fd, struct termios *saved)
{
	struct termios mode;

	if (sp_term_getattr(fd, &mode) < 0)
		return -1;

	if (saved)
		*saved = mode;

	sp_term_cfmakeraw(&mode);

	return sp_term_setattr(fd, TCSAFLUSH, &mode);
}

int sp_term_setcbreak(int fd, struct termios *saved)
{
	struct termios mode;

	if (sp_term_getattr(fd, &mode) < 0)
		return -1;

	if (saved)
		*saved = mode;

	sp_term_cfmakecbreak(&mode);

	return sp_term_setattr(fd, TCSAFLUSH, &mode);
}

/** The attributes to give back to a tty when the process exits. */

struct exit_restore {
	int fd;
	struct termios attrs;
};

static struct exit_restore exit_restores[8];
static size_t exit_restore_count;

/**
 * @brief Gives every registered tty its attributes back.
 */

static void restore_ttys(void)
{
	size_t i;

	for (i = 0; i < exit_restore_count; i++)
		tcsetattr(exit_restores[i].fd, TCSANOW, &exit_restores[i].attrs);
}

void sp_term_restore_at_exit(int fd)
{
	struct exit_restore *slot;

	if (exit_restore_count == SP_ARRAY_LEN(exit_restores))
		return;

	slot = &exit_restores[exit_restore_count];

	if (tcgetattr(fd, &slot->attrs) != 0)
		return;

	slot->fd = fd;

	if (exit_restore_count++ == 0)
		atexit(restore_ttys);
}

int sp_term_select(int fd, double timeout)
{
	struct pollfd pfd = { .fd = fd, .events = POLLIN };
	double deadline = timeout >= 0 ? mono_now() + timeout : 0;

	for (;;) {
		int ms = -1, rc;

		if (sp_check_interrupt() < 0)
			return -1;

		if (timeout >= 0) {
			double left = deadline - mono_now();

			ms = left > 0 ? (int)(left * 1000 + 0.999) : 0;
		}

		rc = poll(&pfd, 1, ms);

		if (rc == 0)
			return 0;

		if (rc > 0) {
			if (pfd.revents & POLLNVAL) {
				sp_raise_errno(EBADF, NULL);

				return -1;
			}

			return 1;
		}

		if (errno != EINTR) {
			sp_raise_errno(errno, NULL);

			return -1;
		}
	}
}

int sp_term_set_nonblocking(int fd, bool on)
{
	int flags = fcntl(fd, F_GETFL);

	if (flags < 0 || fcntl(fd, F_SETFL, on ? flags | O_NONBLOCK : flags & ~O_NONBLOCK) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return (flags & O_NONBLOCK) ? 1 : 0;
}

ssize_t sp_term_read(int fd, void *buf, size_t size)
{
	for (;;) {
		ssize_t n = read(fd, buf, size);

		if (n >= 0)
			return n;

		if (errno != EINTR) {
			sp_raise_errno(errno, NULL);

			return -1;
		}

		if (sp_check_interrupt() < 0)
			return -1;
	}
}

char *sp_term_slurp(int fd, double gap, double paste_gap)
{
	struct sp_buf *rest = sp_buf_new();
	char *block = sp_alloc_atomic(65536);
	int was = sp_term_set_nonblocking(fd, true);
	int ready;

	if (was < 0)
		return NULL;

	while ((ready = sp_term_select(fd, gap)) > 0) {
		ssize_t n = sp_term_read(fd, block, 65536);

		if (n < 0 && sp_err_is(&BlockingIOError)) {
			sp_err_clear();
			break;
		}

		if (n <= 0)
			break;

		sp_buf_addn(rest, block, (size_t)n);

		/* Something followed the line: a paste, whose blocks may lag. */

		gap = paste_gap;
	}

	if (!was)
		fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);

	if (sp_err())
		return NULL;

	return sp_utf8_replace(rest->data ? rest->data : "", rest->len);
}

/**
 * @brief Decodes the UTF-8 character at the start of a buffer.
 *
 * @param buf  Bytes.
 * @param len  How many there are.
 * @param cp   Receives the code point, U+FFFD for an invalid sequence.
 * @return The bytes taken; 0 when the sequence is cut short by len.
 */

static size_t utf8_decode(const unsigned char *buf, size_t len, uint32_t *cp)
{
	size_t need, i;
	uint32_t value;

	if (buf[0] < 0x80) {
		*cp = buf[0];

		return 1;
	}

	if (buf[0] >= 0xc2 && buf[0] <= 0xdf) {
		need = 2;
		value = buf[0] & 0x1f;
	} else if (buf[0] >= 0xe0 && buf[0] <= 0xef) {
		need = 3;
		value = buf[0] & 0x0f;
	} else if (buf[0] >= 0xf0 && buf[0] <= 0xf4) {
		need = 4;
		value = buf[0] & 0x07;
	} else {
		*cp = 0xfffd;

		return 1;
	}

	for (i = 1; i < need; i++) {
		if (i >= len)
			return 0;

		if ((buf[i] & 0xc0) != 0x80) {
			*cp = 0xfffd;

			return i;
		}

		value = (value << 6) | (buf[i] & 0x3f);
	}

	*cp = value;

	return need;
}

/**
 * @brief Applies the modifier parameter of a CSI sequence to a key.
 *
 * @param key    Key being decoded.
 * @param param  The parameter: 1 plus shift (1), alt (2) and ctrl (4).
 */

static void key_modifiers(struct sp_term_key *key, int param)
{
	if (param < 2)
		return;

	param--;
	key->shift = (param & 1) != 0;
	key->alt = (param & 2) != 0;
	key->ctrl = (param & 4) != 0;
}

/**
 * @brief Maps the number of a CSI "~" sequence to its key.
 *
 * @param number  First parameter of the sequence.
 * @return The key, SP_TERM_KEY_UNKNOWN for a number with no meaning.
 */

static enum sp_term_key_code tilde_key(int number)
{
	switch (number) {
	case 1:
	case 7:
		return SP_TERM_KEY_HOME;
	case 2:
		return SP_TERM_KEY_INSERT;
	case 3:
		return SP_TERM_KEY_DELETE;
	case 4:
	case 8:
		return SP_TERM_KEY_END;
	case 5:
		return SP_TERM_KEY_PAGE_UP;
	case 6:
		return SP_TERM_KEY_PAGE_DOWN;
	case 11:
	case 12:
	case 13:
	case 14:
	case 15:
		return SP_TERM_KEY_F1 + (number - 11);
	case 17:
	case 18:
	case 19:
	case 20:
	case 21:
		return SP_TERM_KEY_F6 + (number - 17);
	case 23:
	case 24:
		return SP_TERM_KEY_F11 + (number - 23);
	case 200:
		return SP_TERM_KEY_PASTE_START;
	case 201:
		return SP_TERM_KEY_PASTE_END;
	default:
		return SP_TERM_KEY_UNKNOWN;
	}
}

/**
 * @brief Maps the final byte of a cursor or function key sequence to its key.
 *
 * @param final  Final byte of a CSI or SS3 sequence.
 * @return The key, SP_TERM_KEY_UNKNOWN for a byte with no meaning.
 */

static enum sp_term_key_code letter_key(char final)
{
	switch (final) {
	case 'A':
		return SP_TERM_KEY_UP;
	case 'B':
		return SP_TERM_KEY_DOWN;
	case 'C':
		return SP_TERM_KEY_RIGHT;
	case 'D':
		return SP_TERM_KEY_LEFT;
	case 'H':
		return SP_TERM_KEY_HOME;
	case 'F':
		return SP_TERM_KEY_END;
	case 'P':
		return SP_TERM_KEY_F1;
	case 'Q':
		return SP_TERM_KEY_F2;
	case 'R':
		return SP_TERM_KEY_F3;
	case 'S':
		return SP_TERM_KEY_F4;
	default:
		return SP_TERM_KEY_UNKNOWN;
	}
}

/**
 * @brief Decodes a key that starts with ESC [.
 *
 * @param buf    Bytes, the first two being ESC and '['.
 * @param len    How many there are.
 * @param final  True when no more bytes are coming.
 * @param key    Receives the key.
 * @return The bytes taken; 0 when the sequence is not complete yet.
 */

static size_t decode_csi(const char *buf, size_t len, bool final, struct sp_term_key *key)
{
	int params[2] = { 0, 0 };
	size_t i = 2, n = 0;

	while (i < len && buf[i] >= 0x30 && buf[i] <= 0x3f) {
		if (buf[i] == ';')
			n++;
		else if (buf[i] >= '0' && buf[i] <= '9' && n < 2 && params[n] < 100000)
			params[n] = params[n] * 10 + (buf[i] - '0');

		i++;
	}

	while (i < len && buf[i] >= 0x20 && buf[i] <= 0x2f)
		i++;

	if (i >= len || buf[i] < 0x40 || buf[i] > 0x7e) {
		if (!final && i >= len)
			return 0;

		key->code = SP_TERM_KEY_UNKNOWN;

		return i < len ? i + 1 : len;
	}

	if (buf[i] == '~') {
		key->code = tilde_key(params[0]);
	} else if (buf[i] == 'Z') {
		key->code = SP_TERM_KEY_TAB;
		key->shift = true;
	} else {
		key->code = letter_key(buf[i]);
	}

	key_modifiers(key, params[1]);

	return i + 1;
}

/**
 * @brief Decodes a key into a zeroed struct, without recording its bytes.
 *
 * @param buf    Bytes read from the terminal.
 * @param len    How many there are, at least one.
 * @param final  True when no more bytes are coming.
 * @param key    Receives the key.
 * @return The bytes taken; 0 when more are needed.
 */

static size_t decode_key(const char *buf, size_t len, bool final, struct sp_term_key *key)
{
	unsigned char b = (unsigned char)buf[0];
	size_t n;

	if (b == 0x1b) {
		if (len == 1 || buf[1] == 0x1b) {
			if (len == 1 && !final)
				return 0;

			key->code = SP_TERM_KEY_ESCAPE;

			return 1;
		}

		if (buf[1] == '[')
			return decode_csi(buf, len, final, key);

		if (buf[1] == 'O') {
			if (len < 3) {
				if (!final)
					return 0;

				key->code = SP_TERM_KEY_CHAR;
				key->cp = 'O';
				key->alt = true;

				return 2;
			}

			key->code = letter_key(buf[2]);

			return 3;
		}

		n = decode_key(buf + 1, len - 1, final, key);

		if (!n)
			return 0;

		key->alt = true;

		return n + 1;
	}

	if (b == '\r' || b == '\n') {
		key->code = SP_TERM_KEY_ENTER;
	} else if (b == '\t') {
		key->code = SP_TERM_KEY_TAB;
	} else if (b == 0x7f || b == 0x08) {
		key->code = SP_TERM_KEY_BACKSPACE;
	} else if (b < 0x20) {
		key->code = SP_TERM_KEY_CHAR;
		key->ctrl = true;
		key->cp = b == 0 ? ' ' : (b <= 26 ? (uint32_t)('a' + b - 1) : (uint32_t)(b + 0x40));
	} else {
		n = utf8_decode((const unsigned char *)buf, len, &key->cp);

		if (!n) {
			if (!final)
				return 0;

			key->cp = 0xfffd;
			n = len;
		}

		key->code = SP_TERM_KEY_CHAR;

		return n;
	}

	return 1;
}

size_t sp_term_key_decode(const char *buf, size_t len, bool final, struct sp_term_key *key)
{
	size_t n, kept;

	memset(key, 0, sizeof(*key));

	if (!len)
		return 0;

	n = decode_key(buf, len, final, key);
	kept = n < sizeof(key->seq) ? n : sizeof(key->seq) - 1;
	memcpy(key->seq, buf, kept);
	key->len = kept;

	return n;
}

int sp_term_read_key(int fd, double timeout, struct sp_term_key *key)
{
	char buf[sizeof(key->seq) - 1];
	size_t len = 0;
	int ready = sp_term_select(fd, timeout);

	if (ready <= 0)
		return ready;

	for (;;) {
		ssize_t n = sp_term_read(fd, buf + len, 1);

		if (n < 0)
			return -1;

		if (n == 0) {
			if (!len) {
				sp_raise(&EOFError, "%s", "");

				return -1;
			}

			break;
		}

		len++;

		if (sp_term_key_decode(buf, len, false, key))
			return 1;

		if (len == sizeof(buf))
			break;

		ready = sp_term_select(fd, ESC_TIMEOUT);

		if (ready < 0)
			return -1;

		if (!ready)
			break;
	}

	sp_term_key_decode(buf, len, true, key);

	return 1;
}

char *sp_term_key_name(const struct sp_term_key *key)
{
	static const char *const names[] = {
		[SP_TERM_KEY_NONE] = "none", [SP_TERM_KEY_ENTER] = "enter",
		[SP_TERM_KEY_TAB] = "tab", [SP_TERM_KEY_BACKSPACE] = "backspace",
		[SP_TERM_KEY_ESCAPE] = "escape", [SP_TERM_KEY_UP] = "up",
		[SP_TERM_KEY_DOWN] = "down", [SP_TERM_KEY_RIGHT] = "right",
		[SP_TERM_KEY_LEFT] = "left", [SP_TERM_KEY_HOME] = "home",
		[SP_TERM_KEY_END] = "end", [SP_TERM_KEY_INSERT] = "insert",
		[SP_TERM_KEY_DELETE] = "delete", [SP_TERM_KEY_PAGE_UP] = "pageup",
		[SP_TERM_KEY_PAGE_DOWN] = "pagedown", [SP_TERM_KEY_PASTE_START] = "paste-start",
		[SP_TERM_KEY_PASTE_END] = "paste-end", [SP_TERM_KEY_UNKNOWN] = "unknown",
	};
	struct sp_buf *out = sp_buf_new();

	if (key->ctrl)
		sp_buf_add(out, "ctrl+");

	if (key->alt)
		sp_buf_add(out, "alt+");

	if (key->shift)
		sp_buf_add(out, "shift+");

	if (key->code == SP_TERM_KEY_CHAR)
		sp_buf_addcp(out, key->cp);
	else if (key->code >= SP_TERM_KEY_F1 && key->code <= SP_TERM_KEY_F12)
		sp_buf_addf(out, "f%d", (int)(key->code - SP_TERM_KEY_F1) + 1);
	else
		sp_buf_add(out, names[key->code]);

	return sp_strdup(sp_buf_str(out));
}

static pthread_mutex_t term_mutex;
static pthread_once_t term_mutex_once = PTHREAD_ONCE_INIT;
static bool status_pending;

/**
 * @brief Creates the terminal lock, reentrant so a holder may print.
 */

static void term_mutex_init(void)
{
	pthread_mutexattr_t attr;

	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&term_mutex, &attr);
	pthread_mutexattr_destroy(&attr);
}

void sp_term_lock(void)
{
	pthread_once(&term_mutex_once, term_mutex_init);
	pthread_mutex_lock(&term_mutex);
}

void sp_term_unlock(void)
{
	pthread_mutex_unlock(&term_mutex);
}

void sp_term_status_show(const char *text)
{
	sp_term_lock();
	fputs(SP_TERM_ERASE_LINE, stdout);
	fputs(sp_or(text, ""), stdout);
	fflush(stdout);
	status_pending = true;
	sp_term_unlock();
}

void sp_term_status_clear(void)
{
	sp_term_lock();

	if (status_pending) {
		fputs(SP_TERM_ERASE_LINE, stdout);
		fflush(stdout);
		status_pending = false;
	}

	sp_term_unlock();
}

bool sp_term_status_pending(void)
{
	bool pending;

	sp_term_lock();
	pending = status_pending;
	sp_term_unlock();

	return pending;
}

void sp_term_write(const char *text)
{
	if (sp_empty(text))
		return;

	sp_term_lock();
	sp_term_status_clear();
	fputs(text, stdout);
	sp_term_unlock();
}

void sp_term_printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_term_write(sp_vfmt(fmt, ap));
	va_end(ap);
}

void sp_term_puts(const char *line)
{
	sp_term_lock();
	sp_term_write(sp_or(line, ""));
	sp_term_write("\n");
	sp_term_unlock();
}

void sp_term_flush(void)
{
	fflush(stdout);
}

/**
 * @brief Writes a control sequence on standard output, at once.
 *
 * The status line is left alone: these sequences are what paints it.
 *
 * @param seq  Sequence to write.
 */

static void emit(const char *seq)
{
	sp_term_lock();
	fputs(seq, stdout);
	fflush(stdout);
	sp_term_unlock();
}

void sp_term_cursor_up(int n)
{
	if (n > 0)
		emit(sp_fmt("\033[%dA", n));
}

void sp_term_cursor_down(int n)
{
	if (n > 0)
		emit(sp_fmt("\033[%dB", n));
}

void sp_term_cursor_column(int col)
{
	emit(sp_fmt("\033[%dG", col > 0 ? col : 1));
}

void sp_term_cursor_save(void)
{
	emit(SP_TERM_CURSOR_SAVE);
}

void sp_term_cursor_restore(void)
{
	emit(SP_TERM_CURSOR_RESTORE);
}

void sp_term_cursor_visible(bool visible)
{
	emit(visible ? SP_TERM_CURSOR_SHOW : SP_TERM_CURSOR_HIDE);
}

void sp_term_clear_line(void)
{
	emit(SP_TERM_ERASE_LINE);
}

void sp_term_clear_eol(void)
{
	emit(SP_TERM_ERASE_EOL);
}

void sp_term_clear_eos(void)
{
	emit(SP_TERM_ERASE_EOS);
}

/**
 * @brief Writes a whole string on a descriptor, whatever it takes.
 *
 * @param fd    File descriptor.
 * @param text  Text to write.
 */

static void fd_write(int fd, const char *text)
{
	size_t left = strlen(text);

	while (left) {
		ssize_t n = write(fd, text, left);

		if (n < 0) {
			if (errno == EINTR)
				continue;

			return;
		}

		text += n;
		left -= (size_t)n;
	}
}

void sp_term_bracketed_paste(int fd, bool on)
{
	fd_write(fd, on ? SP_TERM_PASTE_ON : SP_TERM_PASTE_OFF);
}

/** A thread that repaints the status line at a fixed pace. */

struct sp_term_ticker {
	pthread_mutex_t lock;
	pthread_cond_t cond;
	bool stop;
	bool done;
	double interval;
	sp_term_frame_fn frame;
	void *ctx;
	unsigned long thread;
};

/**
 * @brief Converts a delay into the absolute time a condition wait takes.
 *
 * @param seconds  Delay from now.
 * @param out      Receives the deadline on the monotonic clock.
 */

static void deadline_in(double seconds, struct timespec *out)
{
	clock_gettime(CLOCK_MONOTONIC, out);
	out->tv_sec += (time_t)seconds;
	out->tv_nsec += (long)((seconds - (double)(time_t)seconds) * 1e9);

	if (out->tv_nsec >= 1000000000L) {
		out->tv_sec++;
		out->tv_nsec -= 1000000000L;
	}
}

/**
 * @brief Body of a ticker's thread: paints a frame, sleeps, until stopped.
 *
 * @param arg  The ticker.
 * @return NULL.
 */

static void *ticker_run(void *arg)
{
	struct sp_term_ticker *ticker = arg;
	struct timespec until;
	int64_t tick = 0;

	pthread_mutex_lock(&ticker->lock);

	while (!ticker->stop) {
		char *text;

		pthread_mutex_unlock(&ticker->lock);
		text = ticker->frame(ticker->ctx, tick++);

		if (text)
			sp_term_status_show(text);

		pthread_mutex_lock(&ticker->lock);

		if (!ticker->stop) {
			deadline_in(ticker->interval, &until);
			pthread_cond_timedwait(&ticker->cond, &ticker->lock, &until);
		}
	}

	ticker->done = true;
	pthread_cond_broadcast(&ticker->cond);
	pthread_mutex_unlock(&ticker->lock);

	return NULL;
}

struct sp_term_ticker *sp_term_ticker_start(double interval, sp_term_frame_fn frame, void *ctx)
{
	struct sp_term_ticker *ticker = SP_NEW(struct sp_term_ticker);
	pthread_condattr_t attr;

	pthread_mutex_init(&ticker->lock, NULL);
	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	pthread_cond_init(&ticker->cond, &attr);
	pthread_condattr_destroy(&attr);
	ticker->interval = interval;
	ticker->frame = frame;
	ticker->ctx = ctx;

	if (sp_thread_create(&ticker->thread, ticker_run, ticker) != 0)
		return sp_raise(&RuntimeError, "can't start new thread");

	return ticker;
}

void sp_term_ticker_stop(struct sp_term_ticker *ticker, double timeout)
{
	struct timespec until;
	bool done;

	if (!ticker)
		return;

	pthread_mutex_lock(&ticker->lock);
	ticker->stop = true;
	pthread_cond_broadcast(&ticker->cond);

	if (timeout >= 0)
		deadline_in(timeout, &until);

	while (!ticker->done) {
		if (timeout < 0)
			pthread_cond_wait(&ticker->cond, &ticker->lock);
		else if (pthread_cond_timedwait(&ticker->cond, &ticker->lock, &until) == ETIMEDOUT)
			break;
	}

	done = ticker->done;
	pthread_mutex_unlock(&ticker->lock);

	if (done)
		sp_thread_join(ticker->thread, NULL);
	else
		sp_thread_detach(ticker->thread);
}

/** An animated glyph and a label on the status line. */

struct sp_term_spinner {
	struct sp_term_ticker *ticker; /**< NULL when standard output is not a terminal. */
	pthread_mutex_t lock;
	const char *label;
	double started;
};

/**
 * @brief Text of one spinner frame: the glyph in the accent colour, the label.
 *
 * @param ctx   The spinner.
 * @param tick  Frame number.
 * @return The status line.
 */

static char *spinner_frame(void *ctx, int64_t tick)
{
	struct sp_term_spinner *spinner = ctx;
	int64_t count = (int64_t)sp_cplen(SP_TERM_SPINNER_FRAMES), at = tick % count;
	const char *label;

	pthread_mutex_lock(&spinner->lock);
	label = spinner->label;
	pthread_mutex_unlock(&spinner->lock);

	return sp_fmt(SP_TERM_FG256(77) "%s" SP_TERM_RESET " %s",
		      sp_cpslice(SP_TERM_SPINNER_FRAMES, at, at + 1), label);
}

struct sp_term_spinner *sp_term_spinner_start(const char *label)
{
	struct sp_term_spinner *spinner = SP_NEW(struct sp_term_spinner);

	pthread_mutex_init(&spinner->lock, NULL);
	spinner->label = sp_strdup(sp_or(label, ""));
	spinner->started = mono_now();

	if (sp_term_isatty(STDOUT_FILENO)) {
		spinner->ticker = sp_term_ticker_start(SP_TERM_SPINNER_INTERVAL, spinner_frame,
						       spinner);

		if (!spinner->ticker)
			sp_err_clear();
	}

	return spinner;
}

void sp_term_spinner_update(struct sp_term_spinner *spinner, const char *label)
{
	if (!spinner)
		return;

	pthread_mutex_lock(&spinner->lock);
	spinner->label = sp_strdup(sp_or(label, ""));
	pthread_mutex_unlock(&spinner->lock);
}

double sp_term_spinner_elapsed(const struct sp_term_spinner *spinner)
{
	return spinner ? mono_now() - spinner->started : 0.0;
}

void sp_term_spinner_stop(struct sp_term_spinner *spinner, const char *final_text)
{
	if (!spinner || !spinner->ticker)
		return;

	sp_term_ticker_stop(spinner->ticker, 1.0);
	spinner->ticker = NULL;

	if (final_text)
		sp_term_status_show(final_text);
	else
		sp_term_status_clear();
}

/**
 * @brief Reads one byte from the stdin stream, across interrupted reads.
 *
 * @return The byte; EOF at end of input or on a read error (errno says
 *         which); -2 with a pending KeyboardInterrupt.
 */

static int stdin_getc(void)
{
	for (;;) {
		int c;

		errno = 0;
		c = getc(stdin);

		if (c != EOF || !ferror(stdin) || errno != EINTR)
			return c;

		clearerr(stdin);

		if (sp_check_interrupt() < 0)
			return -2;
	}
}

/**
 * @brief Reads one line from the stdin stream, newline kept.
 *
 * @return The line, "" at end of input; NULL with a pending error.
 */

static char *stdin_line(void)
{
	struct sp_buf *line = sp_buf_new();

	for (;;) {
		int c = stdin_getc();

		if (c == -2)
			return NULL;

		if (c == EOF) {
			int err = ferror(stdin) ? errno : 0;

			/* The next read tries again: a terminal goes on after ctrl+d. */

			clearerr(stdin);

			if (err)
				return sp_raise_errno(err, NULL);

			break;
		}

		if (c)
			sp_buf_addc(line, (char)c);

		if (c == '\n')
			break;
	}

	return sp_strdup(sp_buf_str(line));
}

char *sp_term_stdin_readline(void)
{
	return stdin_line();
}

/** The line editor's state. */

static struct {
	bool enabled;           /**< sp_term_readline_init() was called. */
	bool ready;             /**< libedit is initialised. */
	bool paste;             /**< Bracketed paste is handled. */
	bool in_paste;          /**< Between the paste markers. */
	bool no_auto_history;
	bool interrupted;       /**< The read ended on SIGINT. */
	bool tail_written;
	const char *tail;       /**< Ignored sequences that end the prompt. */
	int quoted;             /**< Character to deliver after QUOTE_NEXT, or -1. */
	unsigned char pushback[16];
	size_t pushback_len;
	size_t pushback_pos;
	sp_term_completer_fn completer;
	void *completer_ctx;
	const char *delims;
	int64_t begidx;
	int64_t endidx;
	int64_t history_length; /**< Lines kept in the file, negative for all. */
	bool history_length_set;
	struct sp_strv *history;
	struct sp_strv *binds;  /**< Configuration lines waiting for libedit. */
	const char *exit_path;
} editor = { .paste = true, .quoted = -1 };

static volatile sig_atomic_t winch_flag;

/**
 * @brief SIGWINCH handler: the editor resizes before its next read.
 *
 * @param signo  Signal number.
 */

static void on_winch(int signo)
{
	(void)signo;
	winch_flag = 1;
}

/**
 * @brief The history list, created on first use.
 *
 * @return The entries, oldest first.
 */

static struct sp_strv *history_entries(void)
{
	if (!editor.history)
		editor.history = sp_strv_new();

	return editor.history;
}

/**
 * @brief Gives libedit the history again, after a change in the middle of it.
 */

static void history_sync(void)
{
	struct sp_strv *list = history_entries();
	size_t i;

	if (!editor.ready)
		return;

	clear_history();

	for (i = 0; i < list->len; i++)
		add_history(list->items[i]);
}

void sp_term_history_add(const char *line)
{
	sp_strv_push(history_entries(), sp_strdup(sp_or(line, "")));

	if (editor.ready)
		add_history(sp_or(line, ""));
}

void sp_term_history_clear(void)
{
	sp_strv_clear(history_entries());
	history_sync();
}

int64_t sp_term_history_length(void)
{
	return (int64_t)history_entries()->len;
}

const char *sp_term_history_item(int64_t index)
{
	struct sp_strv *list = history_entries();

	if (index < 1 || index > (int64_t)list->len)
		return NULL;

	return list->items[index - 1];
}

/**
 * @brief Checks a history position given by a caller.
 *
 * @param pos  0 for the oldest entry.
 * @return 0, or -1 with a pending ValueError.
 */

static int history_check(int64_t pos)
{
	if (pos < 0)
		return SP_RAISE_INT(&ValueError, "History index cannot be negative");

	if (pos >= (int64_t)history_entries()->len)
		return SP_RAISE_INT(&ValueError, "No history item at position %lld", (long long)pos);

	return 0;
}

int sp_term_history_remove(int64_t pos)
{
	if (history_check(pos) < 0)
		return -1;

	sp_strv_pop(history_entries(), pos);
	history_sync();

	return 0;
}

int sp_term_history_replace(int64_t pos, const char *line)
{
	if (history_check(pos) < 0)
		return -1;

	history_entries()->items[pos] = sp_strdup(sp_or(line, ""));
	history_sync();

	return 0;
}

void sp_term_history_set_length(int64_t length)
{
	editor.history_length = length;
	editor.history_length_set = true;
}

int64_t sp_term_history_get_length(void)
{
	return editor.history_length_set ? editor.history_length : -1;
}

/**
 * @brief Resolves the history file a caller named.
 *
 * @param path  File, or NULL for the default one in the home directory.
 * @return The path to open.
 */

static const char *history_path(const char *path)
{
	return path ? path : sp_cat(sp_or(getenv("HOME"), ""), "/.history", NULL);
}

int sp_term_history_read(const char *path)
{
	FILE *file = fopen(history_path(path), "re");
	char *line = NULL;
	size_t cap = 0;
	ssize_t n;

	if (!file) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	while ((n = getline(&line, &cap, file)) >= 0) {
		/* An entry is a line with its newline: a cut last line is not one. */

		if (!n || line[n - 1] != '\n')
			break;

		line[--n] = '\0';

		if (n && line[n - 1] == '\r')
			line[--n] = '\0';

		if (n)
			sp_term_history_add(line);
	}

	free(line);
	fclose(file);

	return 0;
}

int sp_term_history_write(const char *path)
{
	struct sp_strv *lines = sp_split(sp_join("\n", history_entries()), "\n");
	const char *target = history_path(path);
	char *tmp = sp_fmt("%s-%ld.tmp", target, (long)getpid());
	int64_t keep = sp_term_history_get_length();
	size_t i, first = 0;
	FILE *file;
	int fd, err = 0;

	if (!history_entries()->len)
		lines = sp_strv_new();

	if (keep >= 0 && (int64_t)lines->len > keep)
		first = lines->len - (size_t)keep;

	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);

	if (fd < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	file = fdopen(fd, "w");

	for (i = first; i < lines->len; i++) {
		fputs(lines->items[i], file);
		fputc('\n', file);
	}

	if (ferror(file))
		err = errno ? errno : EIO;

	if (fclose(file) != 0 && !err)
		err = errno;

	if (!err && rename(tmp, target) != 0)
		err = errno;

	if (err) {
		unlink(tmp);
		sp_raise_errno(err, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Exit handler: saves the history where the program asked.
 */

static void history_exit(void)
{
	struct sp_err_state *saved = sp_err_fetch();

	if (sp_term_history_write(editor.exit_path) < 0)
		sp_err_clear();

	sp_err_restore(saved);
}

void sp_term_history_write_at_exit(const char *path)
{
	bool first = editor.exit_path == NULL;

	editor.exit_path = sp_strdup(path);

	if (first)
		atexit(history_exit);
}

/**
 * @brief Puts bytes back in front of the editor's input.
 *
 * @param bytes  Bytes read ahead, in the order they came.
 * @param n      How many there are.
 */

static void editor_unread(const unsigned char *bytes, size_t n)
{
	unsigned char rest[sizeof(editor.pushback)];
	size_t rest_len = editor.pushback_len - editor.pushback_pos;

	if (n + rest_len > sizeof(editor.pushback))
		return;

	memcpy(rest, editor.pushback + editor.pushback_pos, rest_len);
	memcpy(editor.pushback, bytes, n);
	memcpy(editor.pushback + n, rest, rest_len);
	editor.pushback_pos = 0;
	editor.pushback_len = n + rest_len;
}

/**
 * @brief Reads the editor's next input byte from the terminal.
 *
 * SIGINT ends the read, which is how a line being edited is interrupted;
 * a window resize is passed on to libedit and the read goes on.
 *
 * @param timeout  Seconds to wait; negative waits without limit.
 * @return The byte; -1 at end of input, on error or on SIGINT; -2 on timeout.
 */

static int editor_byte(double timeout)
{
	struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
	unsigned char byte;

	if (editor.pushback_pos < editor.pushback_len)
		return editor.pushback[editor.pushback_pos++];

	for (;;) {
		ssize_t n;

		if (sp_sigint_pending()) {
			editor.interrupted = true;

			return -1;
		}

		if (winch_flag) {
			winch_flag = 0;
			rl_resize_terminal();
		}

		if (timeout >= 0) {
			int rc = poll(&pfd, 1, (int)(timeout * 1000));

			if (rc == 0)
				return -2;

			if (rc < 0) {
				if (errno == EINTR)
					continue;

				return -1;
			}
		}

		n = read(STDIN_FILENO, &byte, 1);

		if (n == 1)
			return byte;

		if (n == 0)
			return -1;

		if (errno == EAGAIN) {
			poll(&pfd, 1, -1);
			continue;
		}

		if (errno != EINTR)
			return -1;
	}
}

/**
 * @brief Tells whether the input goes on with the rest of a paste marker.
 *
 * Called after an ESC. Bytes read that turn out not to be the marker are
 * put back, so a cursor key still reaches the editor whole.
 *
 * @param rest  The marker without its ESC.
 * @return True when the marker was read, and consumed.
 */

static bool editor_marker(const char *rest)
{
	unsigned char seen[8];
	size_t n = 0;

	for (; *rest; rest++) {
		int byte = editor_byte(ESC_TIMEOUT);

		if (byte >= 0)
			seen[n++] = (unsigned char)byte;

		if (byte != (unsigned char)*rest) {
			editor_unread(seen, n);

			return false;
		}
	}

	return true;
}

/**
 * @brief Reads the rest of a UTF-8 character whose first byte is known.
 *
 * @param lead  First byte, 0x80 or above.
 * @return The code point, U+FFFD for an invalid sequence.
 */

static int editor_utf8(int lead)
{
	unsigned char seq[4] = { (unsigned char)lead };
	size_t len = 1, used;
	uint32_t cp;

	while (!(used = utf8_decode(seq, len, &cp))) {
		int byte = editor_byte(-1);

		if (byte < 0)
			return 0xfffd;

		seq[len++] = (unsigned char)byte;
	}

	if (used < len)
		editor_unread(seq + used, len - used);

	return (int)cp;
}

/**
 * @brief Input function of libedit: one character per call, as a code point.
 *
 * Pasted text arrives between the paste markers, which are swallowed
 * here. Inside them a control character is preceded by the editor's
 * quote-next key, so a pasted newline is inserted in the line and does
 * not end it.
 *
 * @param stream  The editor's input stream, unused: the terminal is read
 *                directly, byte by byte, so nothing is taken ahead.
 * @return The character, or EOF at end of input and on SIGINT.
 */

static int editor_getc(FILE *stream)
{
	(void)stream;

	if (editor.tail && !editor.tail_written) {
		editor.tail_written = true;
		fputs(editor.tail, stdout);
		fflush(stdout);
	}

	for (;;) {
		int c;

		if (editor.quoted >= 0) {
			c = editor.quoted;
			editor.quoted = -1;

			return c;
		}

		c = editor_byte(-1);

		if (c < 0)
			return EOF;

		if (c == 0x1b && editor.paste &&
		    editor_marker((editor.in_paste ? SP_TERM_PASTE_END : SP_TERM_PASTE_START) + 1)) {
			editor.in_paste = !editor.in_paste;
			continue;
		}

		if (c >= 0x80)
			c = editor_utf8(c);

		if (!editor.in_paste)
			return c;

		if (c == '\r')
			c = '\n';

		if (c == 0)
			continue;

		if (c < 0x20 || c == 0x7f) {
			editor.quoted = c;

			return QUOTE_NEXT;
		}

		return c;
	}
}

/**
 * @brief Asks the program's completer for one candidate, for libedit.
 *
 * A completer that fails offers nothing.
 *
 * @param text   The word being completed.
 * @param state  Candidate number.
 * @return The candidate in malloc memory, which libedit frees, or NULL.
 */

static char *editor_candidate(const char *text, int state)
{
	const char *candidate;

	if (!editor.completer)
		return NULL;

	candidate = editor.completer(editor.completer_ctx, text, state);

	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	return candidate ? strdup(candidate) : NULL;
}

/**
 * @brief Completion hook of libedit: records where the word is, then
 *        collects the candidates.
 *
 * libedit counts the positions it passes in characters, not in bytes.
 *
 * @param text   The word being completed.
 * @param start  Where it starts in the line.
 * @param end    Where it ends, which is where the cursor is.
 * @return The matches for libedit, NULL when there are none.
 */

static char **editor_complete(const char *text, int start, int end)
{
	rl_completion_append_character = '\0';
	editor.begidx = start > 0 ? start : 0;
	editor.endidx = end > 0 ? end : 0;

	return rl_completion_matches(text, editor_candidate);
}

/**
 * @brief Hands the word delimiters to libedit.
 */

static void editor_apply_delims(void)
{
	char *copy;

	if (!editor.ready || !editor.delims)
		return;

	copy = strdup(editor.delims);
	rl_basic_word_break_characters = copy;
	rl_completer_word_break_characters = copy;
}

/**
 * @brief Applies one configuration line, libedit being initialised.
 *
 * @param line  Configuration line, in libedit's syntax or one of the few
 *              other forms sp_term_parse_and_bind() documents.
 */

static void editor_bind(const char *line)
{
	struct sp_strv *words = sp_split(sp_replace(line, ":", " "), NULL);
	const char *first = sp_or(sp_strv_at(words, 0), "");

	if (sp_streq(first, "set")) {
		if (sp_streq(sp_strv_at(words, 1), "editing-mode"))
			rl_parse_and_bind(sp_streq(sp_strv_at(words, 2), "vi") ? "bind -v" : "bind -e");

		return;
	}

	if (words->len == 2 && sp_streq(sp_lower(first), "tab") &&
	    sp_streq(sp_strv_at(words, 1), "complete")) {
		rl_parse_and_bind("bind ^I rl_complete");

		return;
	}

	rl_parse_and_bind(line);
}

/**
 * @brief Initialises libedit, once, before the first edited line.
 */

static void editor_setup(void)
{
	struct sigaction current, sa;
	size_t i;

	if (editor.ready)
		return;

	/* libedit edits multi-byte text only under a UTF-8 character type. */

	if (!sp_streq(nl_langinfo(CODESET), "UTF-8") && !setlocale(LC_CTYPE, "C.UTF-8"))
		setlocale(LC_CTYPE, "en_US.UTF-8");

	rl_readline_name = "spear";
	rl_catch_signals = 0;
	rl_getc_function = editor_getc;
	rl_initialize();

	/* Tab is a character until the program binds completion to it. */

	rl_bind_key('\t', rl_insert);
	rl_attempted_completion_function = editor_complete;
	editor.ready = true;
	editor_apply_delims();
	history_sync();

	for (i = 0; editor.binds && i < editor.binds->len; i++)
		editor_bind(editor.binds->items[i]);

	if (sigaction(SIGWINCH, NULL, &current) == 0 && current.sa_handler == SIG_DFL) {
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = on_winch;
		sigemptyset(&sa.sa_mask);
		sigaction(SIGWINCH, &sa, NULL);
	}
}

/**
 * @brief Separates the ignored sequences that end a prompt from the rest.
 *
 * libedit attaches an ignored sequence to the character after it and
 * drops one that nothing follows, so the editor writes those itself.
 *
 * @param prompt  Prompt with ignore markers.
 * @param tail    Receives the trailing sequences, markers removed; NULL
 *                when the prompt ends with a visible character.
 * @return The prompt without them.
 */

static char *prompt_split_tail(const char *prompt, const char **tail)
{
	char *head = sp_strdup(prompt);
	const char *sequences = NULL;

	while (sp_endswith(head, SP_TERM_IGNORE_END)) {
		ssize_t start = sp_rfind(head, SP_TERM_IGNORE_START);

		if (start < 0)
			break;

		sequences = sp_cat(sp_slice(head, start + 1, -1), sp_or(sequences, ""), NULL);
		head = sp_slice(head, 0, start);
	}

	*tail = sequences;

	return head;
}

/**
 * @brief Reads one line with libedit.
 *
 * @param prompt  Prompt with ignore markers.
 * @return The line; NULL with a pending EOFError or KeyboardInterrupt.
 */

static char *editor_readline(const char *prompt)
{
	struct sp_strv *list = history_entries();
	char *raw, *line;

	editor_setup();
	prompt = prompt_split_tail(prompt, &editor.tail);
	editor.tail_written = false;
	editor.interrupted = false;
	editor.in_paste = false;
	editor.quoted = -1;
	editor.pushback_len = editor.pushback_pos = 0;

	if (editor.paste)
		fputs(SP_TERM_PASTE_ON, stdout);

	fflush(stdout);
	raw = readline(prompt);

	if (editor.paste)
		fputs(SP_TERM_PASTE_OFF, stdout);

	/* A full repaint of the line loses the prompt's last sequences. */

	if (editor.tail)
		fputs(editor.tail, stdout);

	fflush(stdout);

	if (editor.interrupted) {
		free(raw);
		sp_check_interrupt();

		return NULL;
	}

	if (!raw)
		return sp_raise(&EOFError, "%s", "");

	line = sp_strdup(raw);
	free(raw);

	if (*line && !editor.no_auto_history &&
	    !(list->len && sp_streq(list->items[list->len - 1], line)))
		sp_term_history_add(line);

	return line;
}

void sp_term_readline_init(void)
{
	editor.enabled = true;
}

const char *sp_term_readline_backend(void)
{
	return "libedit";
}

char *sp_term_input(const char *prompt)
{
	char *line;
	size_t len;

	prompt = sp_or(prompt, "");
	fflush(stderr);

	if (sp_term_isatty(STDIN_FILENO) && sp_term_isatty(STDOUT_FILENO)) {
		fflush(stdout);

		if (editor.enabled)
			return editor_readline(prompt);

		fputs(prompt, stderr);
		fflush(stderr);
		line = stdin_line();

		if (!line)
			return NULL;

		if (!*line)
			return sp_raise(&EOFError, "%s", "");
	} else {
		sp_term_write(prompt);
		fflush(stdout);
		line = stdin_line();

		if (!line)
			return NULL;

		if (!*line)
			return sp_raise(&EOFError, "EOF when reading a line");
	}

	len = strlen(line);

	if (line[len - 1] == '\n')
		line[len - 1] = '\0';

	return line;
}

void sp_term_set_bracketed_paste(bool on)
{
	editor.paste = on;
}

void sp_term_set_auto_history(bool on)
{
	editor.no_auto_history = !on;
}

void sp_term_set_completer(sp_term_completer_fn fn, void *ctx)
{
	editor.completer = fn;
	editor.completer_ctx = ctx;
}

void sp_term_set_completer_delims(const char *delims)
{
	editor.delims = sp_strdup(sp_or(delims, ""));
	editor_apply_delims();
}

const char *sp_term_get_completer_delims(void)
{
	return editor.delims ? editor.delims : " \t\n\"\\'`@$><=;|&{(";
}

const char *sp_term_get_line_buffer(void)
{
	return editor.ready && rl_line_buffer ? sp_strdup(rl_line_buffer) : "";
}

int64_t sp_term_get_begidx(void)
{
	return editor.begidx;
}

int64_t sp_term_get_endidx(void)
{
	return editor.endidx;
}

void sp_term_insert_text(const char *text)
{
	if (editor.ready && !sp_empty(text))
		rl_insert_text(text);
}

void sp_term_redisplay(void)
{
	if (editor.ready)
		rl_forced_update_display();
}

void sp_term_parse_and_bind(const char *line)
{
	struct sp_strv *words = sp_split(line, NULL);

	if (words->len == 3 && sp_streq(words->items[0], "set") &&
	    sp_streq(words->items[1], "enable-bracketed-paste")) {
		editor.paste = sp_streq(sp_lower(words->items[2]), "on");

		return;
	}

	if (editor.ready) {
		editor_bind(line);

		return;
	}

	if (!editor.binds)
		editor.binds = sp_strv_new();

	sp_strv_push(editor.binds, sp_strdup(line));
}

/**
 * @brief Reads one line from a descriptor, byte by byte, newline kept.
 *
 * @param fd  File descriptor of a terminal.
 * @return The line, "" at end of input; NULL with a pending error.
 */

static char *fd_line(int fd)
{
	struct sp_buf *line = sp_buf_new();

	for (;;) {
		char byte;
		ssize_t n = sp_term_read(fd, &byte, 1);

		if (n < 0)
			return NULL;

		if (n == 0)
			break;

		if (byte)
			sp_buf_addc(line, byte);

		if (byte == '\n')
			break;
	}

	return sp_strdup(sp_buf_str(line));
}

/**
 * @brief Prompts on a descriptor and reads the answer.
 *
 * @param prompt  Prompt to write.
 * @param out_fd  Where the prompt goes.
 * @param in_fd   Where the answer comes from; the stdin stream when it is 0.
 * @return The answer without its newline; NULL with a pending error.
 */

static char *password_line(const char *prompt, int out_fd, int in_fd)
{
	char *line;
	size_t len;

	fd_write(out_fd, prompt);
	line = in_fd == STDIN_FILENO ? stdin_line() : fd_line(in_fd);

	if (!line)
		return NULL;

	if (!*line)
		return sp_raise(&EOFError, "%s", "");

	len = strlen(line);

	if (line[len - 1] == '\n')
		line[len - 1] = '\0';

	return line;
}

char *sp_term_getpass(const char *prompt)
{
	int tty = open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC);
	int in_fd = tty >= 0 ? tty : STDIN_FILENO, out_fd = tty >= 0 ? tty : STDERR_FILENO;
	struct termios old, quiet;
	bool controlled = false;
	char *password;

	prompt = prompt ? prompt : "Password: ";
	fflush(stdout);
	fflush(stderr);

	if (tcgetattr(in_fd, &old) == 0) {
		quiet = old;
		quiet.c_lflag &= ~(tcflag_t)ECHO;
		controlled = tcsetattr(in_fd, TCSAFLUSH, &quiet) == 0;
	}

	if (controlled) {
		password = password_line(prompt, out_fd, in_fd);
		tcsetattr(in_fd, TCSAFLUSH, &old);
	} else {
		if (tty >= 0)
			close(tty);

		tty = -1;
		in_fd = STDIN_FILENO;
		out_fd = STDERR_FILENO;
		fd_write(out_fd, "GetPassWarning: Can not control echo on the terminal.\n"
				 "Warning: Password input may be echoed.\n");
		password = password_line(prompt, out_fd, in_fd);
	}

	if (password)
		fd_write(out_fd, "\n");

	if (tty >= 0)
		close(tty);

	return password;
}

char *sp_term_getuser(void)
{
	static const char *const names[] = { "LOGNAME", "USER", "LNAME", "USERNAME" };
	struct passwd pwd, *found = NULL;
	char buf[4096];
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		const char *user = getenv(names[i]);

		if (!sp_empty(user))
			return sp_strdup(user);
	}

	if (getpwuid_r(getuid(), &pwd, buf, sizeof(buf), &found) != 0 || !found)
		return sp_raise(&KeyError, "%s",
				sp_repr(sp_fmt("getpwuid(): uid not found: %ld", (long)getuid())));

	return sp_strdup(found->pw_name);
}
