/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The terminal: ANSI sequences and visible widths, tty modes, key reading,
 * the status line and its spinner, line input with editing, history and
 * completion, and password input.
 */

#include <common/sp_term.h>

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

#include <common/sp_coll.h>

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

/**
 * @brief Removes the colour sequences, and only those: ESC [ digits and ';' m.
 *
 * @param s  Text, NULL reads as "".
 * @return The text without its SGR sequences.
 */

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

/**
 * @brief Counts the code points left once the colour sequences are removed.
 *
 * @param s  Text, NULL reads as "".
 * @return Its visible length in code points (wide characters count for one).
 */

size_t sp_term_vlen(const char *s)
{
	return sp_cplen(sp_term_strip_sgr(s));
}

/**
 * @brief Removes every CSI sequence, every terminated OSC sequence and the
 *        prompt ignore markers.
 *
 * An unterminated sequence is left as it is.
 *
 * @param s  Text, NULL reads as "".
 * @return The text as a terminal would show it.
 */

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

/**
 * @brief Columns one code point takes on a terminal.
 *
 * @param cp  Code point.
 * @return 2 for East Asian wide and fullwidth characters, 0 for controls,
 *         combining marks and format characters, else 1.
 */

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

/**
 * @brief Columns a string takes on a terminal, escape sequences left out.
 *
 * @param s  Text, NULL reads as "".
 * @return The sum of sp_term_cp_width() over sp_term_strip_ansi(s).
 */

size_t sp_term_width(const char *s)
{
	const char *p = sp_term_strip_ansi(s);
	size_t width = 0;

	while (*p)
		width += (size_t)sp_term_cp_width(sp_utf8_next(&p));

	return width;
}

/**
 * @brief Wraps the escape sequences of a prompt in the ignore markers, so the
 *        line editor does not count them as columns.
 *
 * Sequences already between markers are left alone.
 *
 * @param prompt  Prompt with CSI or OSC sequences.
 * @return The prompt to give to sp_term_input().
 */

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

/**
 * @brief Tells whether a file descriptor is a terminal.
 *
 * @param fd  File descriptor.
 * @return True for a tty; false for anything else, a closed descriptor included.
 */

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

/**
 * @brief Size of the terminal, with 80 columns and 24 lines as the fallback.
 *
 * @param cols   Receives the columns, may be NULL.
 * @param lines  Receives the lines, may be NULL.
 */

void sp_term_size(int *cols, int *lines)
{
	sp_term_size_fallback(cols, lines, 80, 24);
}

/**
 * @brief Window size of the terminal behind a file descriptor.
 *
 * @param fd     File descriptor of a tty.
 * @param cols   Receives the columns, may be NULL.
 * @param lines  Receives the lines, may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception OSError when fd is not a terminal.
 */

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

/**
 * @brief Reads the colour rule from NO_COLOR, TERM and COLORTERM.
 *
 * NO_COLOR counts as soon as it is defined, even empty. Whether the output
 * is a terminal is not part of this rule: see sp_term_color_enabled().
 *
 * @return The depth to style for.
 */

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

/**
 * @brief Tells whether colours should be written to a descriptor.
 *
 * @param fd  Output descriptor.
 * @return True when fd is a terminal and the environment allows colours.
 */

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

/**
 * @brief Reads the attributes of a tty.
 *
 * @param fd     File descriptor of a tty.
 * @param attrs  Receives the attributes.
 * @return 0, or -1 with a pending error.
 * @exception TermiosError when fd is not a terminal.
 */

int sp_term_getattr(int fd, struct termios *attrs)
{
	if (tcgetattr(fd, attrs) != 0)
		return raise_termios(errno);

	return 0;
}

/**
 * @brief Sets the attributes of a tty.
 *
 * @param fd     File descriptor of a tty.
 * @param when   TCSANOW, TCSADRAIN or TCSAFLUSH.
 * @param attrs  Attributes to install.
 * @return 0, or -1 with a pending error.
 * @exception TermiosError when the terminal refuses.
 */

int sp_term_setattr(int fd, int when, const struct termios *attrs)
{
	while (tcsetattr(fd, when, attrs) != 0) {
		if (errno != EINTR)
			return raise_termios(errno);
	}

	return 0;
}

/**
 * @brief Turns attributes into raw mode: no input or output processing, no
 *        echo, no signals, bytes delivered one by one.
 *
 * @param attrs  Attributes to change in place.
 */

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

/**
 * @brief Turns attributes into cbreak mode: no echo and no line assembly,
 *        signals and output processing kept.
 *
 * @param attrs  Attributes to change in place.
 */

void sp_term_cfmakecbreak(struct termios *attrs)
{
	attrs->c_lflag &= ~(tcflag_t)(ECHO | ICANON);
	attrs->c_cc[VMIN] = 1;
	attrs->c_cc[VTIME] = 0;
}

/**
 * @brief Puts a tty in raw mode, after pending output is written and pending
 *        input discarded.
 *
 * @param fd     File descriptor of a tty.
 * @param saved  Receives the attributes to restore later, may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception TermiosError when fd is not a terminal.
 */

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

/**
 * @brief Puts a tty in cbreak mode, after pending output is written and
 *        pending input discarded.
 *
 * @param fd     File descriptor of a tty.
 * @param saved  Receives the attributes to restore later, may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception TermiosError when fd is not a terminal.
 */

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

/**
 * @brief Restores, when the process exits, the attributes a tty has now.
 *
 * A program that changes modes calls this first, so an exit path that
 * skips its own restore does not leave the shell with a raw terminal.
 * Does nothing when fd is not a terminal.
 *
 * @param fd  File descriptor of a tty.
 */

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

/**
 * @brief Switches a descriptor between blocking and non-blocking reads.
 *
 * @param fd  File descriptor.
 * @param on  True for non-blocking.
 * @return 1 when it was non-blocking before, 0 when it was blocking, -1 with
 *         a pending error.
 * @exception OSError when the descriptor is not valid.
 */

int sp_term_set_nonblocking(int fd, bool on)
{
	int flags = fcntl(fd, F_GETFL);

	if (flags < 0 || fcntl(fd, F_SETFL, on ? flags | O_NONBLOCK : flags & ~O_NONBLOCK) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return (flags & O_NONBLOCK) ? 1 : 0;
}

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
		return static_cast<sp_term_key_code>(SP_TERM_KEY_F1 + (number - 11));
	case 17:
	case 18:
	case 19:
	case 20:
	case 21:
		return static_cast<sp_term_key_code>(SP_TERM_KEY_F6 + (number - 17));
	case 23:
	case 24:
		return static_cast<sp_term_key_code>(SP_TERM_KEY_F11 + (number - 23));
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

/**
 * @brief Names a key: "up", "f5", "ctrl+c", "alt+x", "shift+tab", "é".
 *
 * @param key  Decoded key.
 * @return Modifiers in the order ctrl, alt, shift, then the key.
 */

char *sp_term_key_name(const struct sp_term_key *key)
{
	static const char *const names[] = {
		"none", /* SP_TERM_KEY_NONE */
		NULL, /* SP_TERM_KEY_CHAR */
		"enter", /* SP_TERM_KEY_ENTER */
		"tab", /* SP_TERM_KEY_TAB */
		"backspace", /* SP_TERM_KEY_BACKSPACE */
		"escape", /* SP_TERM_KEY_ESCAPE */
		"up", /* SP_TERM_KEY_UP */
		"down", /* SP_TERM_KEY_DOWN */
		"right", /* SP_TERM_KEY_RIGHT */
		"left", /* SP_TERM_KEY_LEFT */
		"home", /* SP_TERM_KEY_HOME */
		"end", /* SP_TERM_KEY_END */
		"insert", /* SP_TERM_KEY_INSERT */
		"delete", /* SP_TERM_KEY_DELETE */
		"pageup", /* SP_TERM_KEY_PAGE_UP */
		"pagedown", /* SP_TERM_KEY_PAGE_DOWN */
		NULL, NULL, NULL, NULL, NULL, NULL, /* SP_TERM_KEY_F1 to F6 */
		NULL, NULL, NULL, NULL, NULL, NULL, /* SP_TERM_KEY_F7 to F12 */
		"paste-start", /* SP_TERM_KEY_PASTE_START */
		"paste-end", /* SP_TERM_KEY_PASTE_END */
		"unknown", /* SP_TERM_KEY_UNKNOWN */
	};
static_assert(SP_TERM_KEY_ENTER == 2 && SP_TERM_KEY_PASTE_START == 28 &&
	      SP_TERM_KEY_UNKNOWN == 30,
	      "the table follows the order of its enum");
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

/**
 * @brief Takes the lock that serialises terminal output between threads.
 *
 * Reentrant. Held around a group of lines that the status line must not
 * be repainted through.
 */

void sp_term_lock(void)
{
	pthread_once(&term_mutex_once, term_mutex_init);
	pthread_mutex_lock(&term_mutex);
}

/**
 * @brief Releases the lock taken by sp_term_lock().
 */

void sp_term_unlock(void)
{
	pthread_mutex_unlock(&term_mutex);
}

/**
 * @brief Paints the status line: carriage return, erase to end of line, text.
 *
 * The text stays until another status replaces it or something is
 * printed through sp_term_write(). No newline is written.
 *
 * @param text  What the program is doing right now.
 */

void sp_term_status_show(const char *text)
{
	sp_term_lock();
	fputs(SP_TERM_ERASE_LINE, stdout);
	fputs(sp_or(text, ""), stdout);
	fflush(stdout);
	status_pending = true;
	sp_term_unlock();
}

/**
 * @brief Erases the status line, if one is shown.
 */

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

/**
 * @brief Tells whether a status line is shown.
 *
 * @return True between sp_term_status_show() and the next clear or print.
 */

bool sp_term_status_pending(void)
{
	bool pending;

	sp_term_lock();
	pending = status_pending;
	sp_term_unlock();

	return pending;
}

/**
 * @brief Writes text on standard output, taking the status line back first.
 *
 * Nothing is flushed: standard output keeps its own buffering.
 *
 * @param text  Text to write; NULL and "" write nothing and keep the status.
 */

void sp_term_write(const char *text)
{
	if (sp_empty(text))
		return;

	sp_term_lock();
	sp_term_status_clear();
	fputs(text, stdout);
	sp_term_unlock();
}

/**
 * @brief Formats and writes on standard output, as sp_term_write().
 *
 * @param fmt  printf format.
 */

void sp_term_printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_term_write(sp_vfmt(fmt, ap));
	va_end(ap);
}

/**
 * @brief Writes a line on standard output, as sp_term_write(), and its newline.
 *
 * @param line  Text of the line, NULL reads as "".
 */

void sp_term_puts(const char *line)
{
	sp_term_lock();
	sp_term_write(sp_or(line, ""));
	sp_term_write("\n");
	sp_term_unlock();
}

/**
 * @brief Flushes standard output.
 */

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

/**
 * @brief Moves the cursor up.
 *
 * @param n  Lines; nothing is written for n <= 0.
 */

void sp_term_cursor_up(int n)
{
	if (n > 0)
		emit(sp_fmt("\033[%dA", n));
}

/**
 * @brief Moves the cursor down.
 *
 * @param n  Lines; nothing is written for n <= 0.
 */

void sp_term_cursor_down(int n)
{
	if (n > 0)
		emit(sp_fmt("\033[%dB", n));
}

/**
 * @brief Moves the cursor to a column of its line.
 *
 * @param col  Column, 1 being the first.
 */

void sp_term_cursor_column(int col)
{
	emit(sp_fmt("\033[%dG", col > 0 ? col : 1));
}

/**
 * @brief Remembers the cursor position.
 */

void sp_term_cursor_save(void)
{
	emit(SP_TERM_CURSOR_SAVE);
}

/**
 * @brief Moves the cursor back to the remembered position.
 */

void sp_term_cursor_restore(void)
{
	emit(SP_TERM_CURSOR_RESTORE);
}

/**
 * @brief Shows or hides the cursor.
 *
 * @param visible  True to show it.
 */

void sp_term_cursor_visible(bool visible)
{
	emit(visible ? SP_TERM_CURSOR_SHOW : SP_TERM_CURSOR_HIDE);
}

/**
 * @brief Erases the cursor's line and leaves the cursor at its start.
 */

void sp_term_clear_line(void)
{
	emit(SP_TERM_ERASE_LINE);
}

/**
 * @brief Erases from the cursor to the end of its line.
 */

void sp_term_clear_eol(void)
{
	emit(SP_TERM_ERASE_EOL);
}

/**
 * @brief Erases from the cursor to the end of the screen.
 */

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
	struct sp_term_ticker *ticker = static_cast<sp_term_ticker*>(arg);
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
		return static_cast<sp_term_ticker*>(sp_raise(&RuntimeError, "can't start new thread"));

	return ticker;
}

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
	struct sp_term_spinner *spinner = static_cast<sp_term_spinner*>(ctx);
	int64_t count = (int64_t)sp_cplen(SP_TERM_SPINNER_FRAMES), at = tick % count;
	const char *label;

	pthread_mutex_lock(&spinner->lock);
	label = spinner->label;
	pthread_mutex_unlock(&spinner->lock);

	return sp_fmt(SP_TERM_FG256(77) "%s" SP_TERM_RESET " %s",
		      sp_cpslice(SP_TERM_SPINNER_FRAMES, at, at + 1), label);
}

/**
 * @brief Starts a spinner on the status line: an animated glyph and a label.
 *
 * Does nothing, and returns a spinner whose other calls do nothing, when
 * standard output is not a terminal.
 *
 * @param label  Text beside the glyph.
 * @return The spinner, never NULL.
 */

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

/**
 * @brief Changes the label of a running spinner.
 *
 * @param spinner  Spinner.
 * @param label    New text, shown from the next frame.
 */

void sp_term_spinner_update(struct sp_term_spinner *spinner, const char *label)
{
	if (!spinner)
		return;

	pthread_mutex_lock(&spinner->lock);
	spinner->label = sp_strdup(sp_or(label, ""));
	pthread_mutex_unlock(&spinner->lock);
}

/**
 * @brief Seconds since a spinner was started.
 *
 * @param spinner  Spinner.
 * @return Elapsed wall time.
 */

double sp_term_spinner_elapsed(const struct sp_term_spinner *spinner)
{
	return spinner ? mono_now() - spinner->started : 0.0;
}

/**
 * @brief Stops a spinner.
 *
 * @param spinner     Spinner; NULL does nothing.
 * @param final_text  Left on the status line; NULL erases the line.
 */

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
				return static_cast<char*>(sp_raise_errno(err, NULL));

			break;
		}

		if (c)
			sp_buf_addc(line, (char)c);

		if (c == '\n')
			break;
	}

	return sp_strdup(sp_buf_str(line));
}

/** History, completion and the line being edited, kept between lines. */

static struct {
	struct sp_strv *history;        /**< Entries, oldest first. */
	int64_t history_length;         /**< Entries kept in the file, negative for all. */
	bool history_length_set;
	const char *exit_path;          /**< History file written at exit, or NULL. */
	sp_term_completer_fn completer;
	void *completer_ctx;
	const char *delims;             /**< Characters that separate words to complete. */
	const char *line;               /**< The line being edited, for a completer. */
	int64_t endidx;                 /**< The cursor in code points, for a completer. */
} editor = { .delims = " \t\n" };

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
 * @brief Appends a line to the history.
 *
 * @param line  Entry to add.
 */

void sp_term_history_add(const char *line)
{
	sp_strv_push(history_entries(), sp_strdup(sp_or(line, "")));

}

/**
 * @brief Empties the history.
 */

void sp_term_history_clear(void)
{
	sp_strv_clear(history_entries());
}

/**
 * @brief Number of entries in the history.
 *
 * @return The count, which is also the index of the last entry.
 */

int64_t sp_term_history_length(void)
{
	return (int64_t)history_entries()->len;
}

/**
 * @brief Reads an entry of the history.
 *
 * @param index  1 for the oldest entry.
 * @return The entry, or NULL when there is none at that index.
 */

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

/**
 * @brief Removes an entry of the history.
 *
 * @param pos  0 for the oldest entry.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when pos is negative or past the last entry.
 */

int sp_term_history_remove(int64_t pos)
{
	if (history_check(pos) < 0)
		return -1;

	sp_strv_pop(history_entries(), pos);

	return 0;
}

/**
 * @brief Replaces an entry of the history.
 *
 * @param pos   0 for the oldest entry.
 * @param line  New text.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when pos is negative or past the last entry.
 */

int sp_term_history_replace(int64_t pos, const char *line)
{
	if (history_check(pos) < 0)
		return -1;

	history_entries()->items[pos] = sp_strdup(sp_or(line, ""));

	return 0;
}

/**
 * @brief Sets how many lines sp_term_history_write() keeps in the file.
 *
 * The history in memory is not shortened.
 *
 * @param length  Lines to keep; negative for no limit, the default.
 */

void sp_term_history_set_length(int64_t length)
{
	editor.history_length = length;
	editor.history_length_set = true;
}

/**
 * @brief Reads the limit set by sp_term_history_set_length().
 *
 * @return The limit, negative when there is none.
 */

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

/**
 * @brief Writes the history to a file when the process exits.
 *
 * A failure at that point is ignored.
 *
 * @param path  File to write.
 */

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

/** One line being edited on the terminal. */

struct line_edit {
	uint32_t *cps;        /**< The text, as code points. */
	size_t len;
	size_t cap;
	size_t pos;           /**< The cursor, an index in cps. */
	const char *prompt;   /**< Written as it is before the text. */
	int prompt_width;     /**< Columns the prompt takes. */
	int cursor_row;       /**< Row of the cursor below the prompt's, at the last render. */
	int end_row;          /**< Row of the end of the text, at the last render. */
	size_t browsing;      /**< History entry shown; the history length for the typed line. */
	char *draft;          /**< The typed line, kept while the history is shown. */
	bool in_paste;        /**< Between the bracketed-paste markers. */
};

/**
 * @brief Writes bytes to the terminal, bypassing the stdio stream.
 *
 * @param s    Bytes.
 * @param len  How many there are.
 */

static void tty_write(const char *s, size_t len)
{
	while (len) {
		ssize_t n = write(STDOUT_FILENO, s, len);

		if (n < 0 && errno == EINTR)
			continue;

		if (n <= 0)
			return;

		s += n;
		len -= (size_t)n;
	}
}

/**
 * @brief The text between two positions of the line, as UTF-8.
 *
 * @param le     The line.
 * @param start  First code point.
 * @param end    One past the last.
 * @return The text.
 */

static char *edit_text(const struct line_edit *le, size_t start, size_t end)
{
	struct sp_buf *out = sp_buf_new();
	char bytes[4];
	size_t i;

	for (i = start; i < end; i++)
		sp_buf_addn(out, bytes, sp_utf8_encode(le->cps[i], bytes));

	return sp_strdup(sp_buf_str(out));
}

/**
 * @brief Replaces part of the line and puts the cursor after the new text.
 *
 * @param le     The line.
 * @param start  First code point replaced.
 * @param end    One past the last.
 * @param text   UTF-8 text put in their place.
 */

static void edit_splice(struct line_edit *le, size_t start, size_t end, const char *text)
{
	size_t n = sp_cplen(text), grown = le->len - (end - start) + n, i;
	const char *p = text;

	if (grown > le->cap) {
		le->cap = grown * 2 + 64;
		le->cps = static_cast<uint32_t*>(sp_realloc(le->cps, le->cap * sizeof(*le->cps)));
	}

	memmove(le->cps + start + n, le->cps + end, (le->len - end) * sizeof(*le->cps));

	for (i = 0; i < n; i++)
		le->cps[start + i] = sp_utf8_next(&p);

	le->len = grown;
	le->pos = start + n;
}

/**
 * @brief Inserts one character at the cursor.
 *
 * @param le  The line.
 * @param cp  The character.
 */

static void edit_insert(struct line_edit *le, uint32_t cp)
{
	char bytes[5] = { 0 };

	sp_utf8_encode(cp, bytes);
	edit_splice(le, le->pos, le->pos, bytes);
}

/**
 * @brief Replaces the whole line, the cursor at its end.
 *
 * @param le    The line.
 * @param text  New text.
 */

static void edit_set(struct line_edit *le, const char *text)
{
	edit_splice(le, 0, le->len, text);
}

/**
 * @brief Where the word before a position starts.
 *
 * @param le   The line.
 * @param pos  Position.
 * @return The start of the word, skipping spaces before it.
 */

static size_t word_start(const struct line_edit *le, size_t pos)
{
	while (pos && sp_cp_isspace(le->cps[pos - 1]))
		pos--;

	while (pos && !sp_cp_isspace(le->cps[pos - 1]))
		pos--;

	return pos;
}

/**
 * @brief Where the word after a position ends.
 *
 * @param le   The line.
 * @param pos  Position.
 * @return The end of the word, skipping spaces before it.
 */

static size_t word_end(const struct line_edit *le, size_t pos)
{
	while (pos < le->len && sp_cp_isspace(le->cps[pos]))
		pos++;

	while (pos < le->len && !sp_cp_isspace(le->cps[pos]))
		pos++;

	return pos;
}

/**
 * @brief Repaints the prompt and the line, and places the cursor.
 *
 * The text may wrap and hold newlines: the rows are counted as the
 * terminal fills them, so the next repaint starts from the prompt's row.
 *
 * @param le  The line.
 */

static void edit_render(struct line_edit *le)
{
	struct sp_buf *out = sp_buf_new();
	int cols = 80, row, col, cur_row = 0, cur_col = 0;
	char bytes[4];
	size_t i;

	if (sp_term_fd_size(STDOUT_FILENO, &cols, NULL) < 0 || cols < 1) {
		sp_err_clear();
		cols = 80;
	}

	if (le->cursor_row)
		sp_buf_addf(out, "\033[%dA", le->cursor_row);

	sp_buf_add(out, "\r\033[0m\033[J");
	sp_buf_add(out, le->prompt);
	row = le->prompt_width / cols;
	col = le->prompt_width % cols;

	for (i = 0; i <= le->len; i++) {
		uint32_t cp;
		int w;

		if (i == le->pos) {
			cur_row = col >= cols ? row + 1 : row;
			cur_col = col >= cols ? 0 : col;
		}

		if (i == le->len)
			break;

		cp = le->cps[i];

		if (cp == '\n') {
			sp_buf_add(out, "\n");
			row++;
			col = 0;
			continue;
		}

		if (cp == '\t') {
			w = 8 - col % 8;
		} else if (cp < 0x20 || cp == 0x7f) {
			w = 2;
		} else {
			w = sp_term_cp_width(cp);
			w = w < 0 ? 0 : w;
		}

		if (col + w > cols) {
			row++;
			col = 0;
		}

		if (cp == '\t')
			sp_buf_addf(out, "%*s", w, "");
		else if (cp < 0x20 || cp == 0x7f)
			sp_buf_addf(out, "^%c", cp == 0x7f ? '?' : (char)(cp + '@'));
		else
			sp_buf_addn(out, bytes, sp_utf8_encode(cp, bytes));

		col += w;
	}

	/* A full last row leaves the terminal waiting to wrap: wrap now. */

	if (col >= cols) {
		sp_buf_add(out, "\r\n");
		row++;
		col = 0;
	}

	if (row > cur_row)
		sp_buf_addf(out, "\033[%dA", row - cur_row);

	sp_buf_add(out, "\r");

	if (cur_col)
		sp_buf_addf(out, "\033[%dC", cur_col);

	le->cursor_row = cur_row;
	le->end_row = row;
	tty_write(sp_buf_str(out), out->len);
}

/**
 * @brief Clears the screen; the next repaint puts the line at the top.
 *
 * @param le  The line.
 */

static void edit_clear_screen(struct line_edit *le)
{
	tty_write("\033[H\033[2J", 7);
	le->cursor_row = 0;
}

/**
 * @brief Moves the terminal's cursor below the text, on a new line.
 *
 * @param le    The line.
 * @param mark  Written at the end of the text first, e.g. "^C"; NULL for none.
 */

static void edit_leave(struct line_edit *le, const char *mark)
{
	le->pos = le->len;
	edit_render(le);

	if (mark)
		tty_write(mark, strlen(mark));

	tty_write("\r\n", 2);
}

/**
 * @brief Shows another history entry in place of the line.
 *
 * @param le     The line.
 * @param delta  -1 for the older entry, 1 for the newer one.
 */

static void edit_browse(struct line_edit *le, int delta)
{
	struct sp_strv *list = history_entries();
	size_t next;

	if (le->browsing > list->len)
		le->browsing = list->len;

	if ((delta < 0 && !le->browsing) || (delta > 0 && le->browsing >= list->len))
		return;

	if (le->browsing == list->len)
		le->draft = edit_text(le, 0, le->len);

	next = delta < 0 ? le->browsing - 1 : le->browsing + 1;
	le->browsing = next;
	edit_set(le, next == list->len ? sp_or(le->draft, "") : list->items[next]);
}

/**
 * @brief The longest prefix, in whole characters, that all candidates share.
 *
 * @param candidates  Non-empty list.
 * @return The prefix.
 */

static char *common_prefix(const struct sp_strv *candidates)
{
	const char *first = candidates->items[0];
	size_t n = strlen(first), i, j;

	for (i = 1; i < candidates->len; i++) {
		for (j = 0; j < n && candidates->items[i][j] == first[j]; j++)
			;
		n = j;
	}

	/* Back off to a character boundary. */

	while (n && ((unsigned char)first[n] & 0xc0) == 0x80)
		n--;

	return sp_strndup(first, n);
}

/**
 * @brief Completes the word before the cursor.
 *
 * One candidate replaces the word, followed by a space; several extend it
 * to their common prefix, or are listed below the line when they share
 * no more than the word.
 *
 * @param le  The line.
 */

static void edit_complete(struct line_edit *le)
{
	struct sp_strv *candidates = sp_strv_new();
	size_t start = le->pos;
	const char *candidate, *word;
	struct sp_buf *out;
	char *replacement;
	int state;

	while (start && !(le->cps[start - 1] < 0x80 && strchr(editor.delims, (int)le->cps[start - 1])))
		start--;

	word = edit_text(le, start, le->pos);
	editor.line = edit_text(le, 0, le->len);
	editor.endidx = (int64_t)le->pos;

	for (state = 0; state < 10000; state++) {
		candidate = editor.completer(editor.completer_ctx, word, state);

		if (!candidate)
			break;

		sp_strv_push(candidates, sp_strdup(candidate));
	}

	sp_err_clear();
	editor.line = NULL;

	if (!candidates->len) {
		tty_write("\a", 1);

		return;
	}

	if (candidates->len == 1)
		replacement = sp_cat(candidates->items[0],
				     sp_endswith(candidates->items[0], "/") ? "" : " ", NULL);
	else
		replacement = common_prefix(candidates);

	if (sp_cplen(replacement) > sp_cplen(word) || candidates->len == 1) {
		edit_splice(le, start, le->pos, replacement);

		return;
	}

	/* Below the text, then a new prompt under the list. */

	out = sp_buf_new();

	if (le->end_row > le->cursor_row)
		sp_buf_addf(out, "\033[%dB", le->end_row - le->cursor_row);

	sp_buf_addf(out, "\r\n%s\r\n", sp_join("  ", candidates));
	tty_write(sp_buf_str(out), out->len);
	le->cursor_row = 0;
}

/**
 * @brief Applies one key to the line.
 *
 * @param le   The line.
 * @param key  The key.
 * @return 1 when the line is complete, 0 to go on, -1 with a pending
 *         EOFError or KeyboardInterrupt.
 */

static int edit_key(struct line_edit *le, const struct sp_term_key *key)
{
	uint32_t c = key->ctrl && key->code == SP_TERM_KEY_CHAR ? key->cp : 0;

	if (key->code == SP_TERM_KEY_PASTE_START || key->code == SP_TERM_KEY_PASTE_END) {
		le->in_paste = key->code == SP_TERM_KEY_PASTE_START;

		return 0;
	}

	if (le->in_paste) {
		if (key->code == SP_TERM_KEY_ENTER)
			edit_insert(le, '\n');
		else if (key->code == SP_TERM_KEY_TAB)
			edit_insert(le, '\t');
		else if (key->code == SP_TERM_KEY_CHAR && !key->ctrl)
			edit_insert(le, key->cp);

		return 0;
	}

	if (c == 'c') {
		edit_leave(le, "^C");

		return SP_RAISE_INT(&KeyboardInterrupt, "%s", "");
	}

	if (c == 'd' && !le->len) {
		edit_leave(le, NULL);

		return SP_RAISE_INT(&EOFError, "%s", "");
	}

	switch (key->code) {
	case SP_TERM_KEY_ENTER:
		edit_leave(le, NULL);

		return 1;
	case SP_TERM_KEY_CHAR:
		if (!key->ctrl && !key->alt)
			edit_insert(le, key->cp);
		else if (key->alt && key->cp == 'b')
			le->pos = word_start(le, le->pos);
		else if (key->alt && key->cp == 'f')
			le->pos = word_end(le, le->pos);
		else if (c == 'a')
			le->pos = 0;
		else if (c == 'e')
			le->pos = le->len;
		else if (c == 'b' && le->pos)
			le->pos--;
		else if (c == 'f' && le->pos < le->len)
			le->pos++;
		else if (c == 'd' && le->pos < le->len)
			edit_splice(le, le->pos, le->pos + 1, "");
		else if (c == 'k')
			edit_splice(le, le->pos, le->len, "");
		else if (c == 'u')
			edit_splice(le, 0, le->pos, "");
		else if (c == 'w')
			edit_splice(le, word_start(le, le->pos), le->pos, "");
		else if (c == 'p')
			edit_browse(le, -1);
		else if (c == 'n')
			edit_browse(le, 1);
		else if (c == 'l')
			edit_clear_screen(le);

		return 0;
	case SP_TERM_KEY_BACKSPACE:
		if (le->pos)
			edit_splice(le, le->pos - 1, le->pos, "");

		return 0;
	case SP_TERM_KEY_DELETE:
		if (le->pos < le->len) {
			size_t at = le->pos;

			edit_splice(le, at, at + 1, "");
			le->pos = at;
		}

		return 0;
	case SP_TERM_KEY_LEFT:
		le->pos = key->ctrl || key->alt ? word_start(le, le->pos) : le->pos ? le->pos - 1 : 0;

		return 0;
	case SP_TERM_KEY_RIGHT:
		le->pos = key->ctrl || key->alt ? word_end(le, le->pos)
						: le->pos < le->len ? le->pos + 1 : le->len;

		return 0;
	case SP_TERM_KEY_HOME:
		le->pos = 0;

		return 0;
	case SP_TERM_KEY_END:
		le->pos = le->len;

		return 0;
	case SP_TERM_KEY_UP:
		edit_browse(le, -1);

		return 0;
	case SP_TERM_KEY_DOWN:
		edit_browse(le, 1);

		return 0;
	case SP_TERM_KEY_TAB:
		if (editor.completer)
			edit_complete(le);
		else
			edit_insert(le, '\t');

		return 0;
	default:
		return 0;
	}
}

/**
 * @brief Edits one line on the terminal, in raw mode for the read only.
 *
 * @param prompt  Prompt, its ignore markers removed.
 * @return The line; NULL with a pending error.
 */

static char *edit_line(const char *prompt)
{
	static bool restore_registered;
	struct line_edit le = { 0 };
	struct termios saved, raw;
	struct sp_term_key key;
	struct sp_err_state *failure;
	char *line = NULL;
	int done = 0;

	if (sp_term_getattr(STDIN_FILENO, &saved) < 0)
		return NULL;

	if (!restore_registered) {
		sp_term_restore_at_exit(STDIN_FILENO);
		restore_registered = true;
	}

	raw = saved;
	raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
	raw.c_iflag &= ~(tcflag_t)(ICRNL | INLCR | IGNCR | IXON);
	raw.c_cc[VMIN] = 1;
	raw.c_cc[VTIME] = 0;

	if (sp_term_setattr(STDIN_FILENO, TCSADRAIN, &raw) < 0)
		return NULL;

	le.prompt = prompt;
	le.prompt_width = (int)sp_term_width(sp_term_strip_ansi(prompt));
	le.browsing = history_entries()->len;
	fflush(stdout);
	tty_write(SP_TERM_PASTE_ON, strlen(SP_TERM_PASTE_ON));
	edit_render(&le);

	while (!done) {
		int got = sp_term_read_key(STDIN_FILENO, -1, &key);

		if (got < 0) {
			done = -1;
			edit_leave(&le, NULL);
			break;
		}

		done = edit_key(&le, &key);

		/* Keys already waiting, a paste above all, are applied before one repaint. */

		if (!done && sp_term_select(STDIN_FILENO, 0) <= 0) {
			sp_err_clear();
			edit_render(&le);
		}
	}

	if (done > 0) {
		sp_err_clear();
		line = edit_text(&le, 0, le.len);
	}

	failure = sp_err_fetch();
	tty_write(SP_TERM_PASTE_OFF, strlen(SP_TERM_PASTE_OFF));

	if (sp_term_setattr(STDIN_FILENO, TCSADRAIN, &saved) < 0)
		sp_err_clear();

	sp_err_restore(failure);

	return line;
}

/**
 * @brief Removes the readline ignore markers from a prompt.
 *
 * @param prompt  Prompt with markers.
 * @return The prompt without them.
 */

static char *prompt_unmark(const char *prompt)
{
	return sp_replace(sp_replace(prompt, SP_TERM_IGNORE_START, ""), SP_TERM_IGNORE_END, "");
}

/**
 * @brief Reads a line from a pipe, and the rest of a bracketed paste.
 *
 * A pipe has no timing to go by: a line is a message, unless the writer
 * brackets it with the paste markers, whose text comes back whole.
 *
 * @return The text without its last newline; NULL with a pending error.
 */

static char *piped_line(void)
{
	char *line = stdin_line(), *before, *rest;
	struct sp_strv *parts;

	if (!line)
		return NULL;

	if (!*line)
		return static_cast<char*>(sp_raise(&EOFError, "EOF when reading a line"));

	line = sp_rstrip_chars(line, "\n");

	if (!sp_partition(line, SP_TERM_PASTE_START, &before, &rest))
		return line;

	parts = sp_strv_of(sp_cat(before, rest, NULL), NULL);

	while (!sp_contains(parts->items[parts->len - 1], SP_TERM_PASTE_END)) {
		char *next = stdin_line();

		if (!next)
			return NULL;

		if (!*next)
			break;

		sp_strv_push(parts, sp_rstrip_chars(next, "\n"));
	}

	return sp_replace(sp_join("\n", parts), SP_TERM_PASTE_END, "");
}

/**
 * @brief Reads one line from standard input, after writing a prompt.
 *
 * When standard input and output are both terminals, the line is edited in
 * place: cursor and word moves, deletion, history (up and down), completion
 * (tab) and bracketed paste, whose text comes back whole with its newlines.
 * Ctrl+C abandons the line, Ctrl+D on an empty line ends the input. The
 * terminal is in raw mode for the read only, so no line length limit
 * applies. A non-empty line is added to the history unless it repeats the
 * last entry. The prompt's readline ignore markers are removed.
 *
 * From a pipe, the prompt is written on standard output and a line is read;
 * text between the bracketed-paste markers comes back whole.
 *
 * @param prompt  Prompt, NULL for none.
 * @return The line without its newline; NULL with a pending error.
 * @exception EOFError at end of input, or on Ctrl+D on an empty line.
 * @exception KeyboardInterrupt on Ctrl+C, or when SIGINT arrived.
 */

char *sp_term_input(const char *prompt)
{
	char *line;
	struct sp_strv *list;

	prompt = sp_or(prompt, "");
	fflush(stderr);

	if (!sp_term_isatty(STDIN_FILENO)) {
		sp_term_write(prompt);
		fflush(stdout);

		return piped_line();
	}

	if (!sp_term_isatty(STDOUT_FILENO)) {
		fputs(prompt, stderr);
		fflush(stderr);
		line = stdin_line();

		if (line && !*line)
			return static_cast<char*>(sp_raise(&EOFError, "%s", ""));

		return line ? sp_rstrip_chars(line, "\n") : NULL;
	}

	line = edit_line(prompt_unmark(prompt));
	list = history_entries();

	if (line && *line && !(list->len && sp_streq(list->items[list->len - 1], line)))
		sp_term_history_add(line);

	return line;
}

/**
 * @brief Sets the function the completion key asks for candidates.
 *
 * Tab calls it with the word before the cursor and a state of 0, 1, 2...
 * until it returns NULL.
 *
 * @param fn   Completer, NULL to remove it.
 * @param ctx  Passed to fn.
 */

void sp_term_set_completer(sp_term_completer_fn fn, void *ctx)
{
	editor.completer = fn;
	editor.completer_ctx = ctx;
}

/**
 * @brief Sets the characters that separate the words completion works on.
 *
 * @param delims  Delimiters.
 */

void sp_term_set_completer_delims(const char *delims)
{
	editor.delims = sp_strdup(sp_or(delims, ""));
}

/**
 * @brief The line being edited.
 *
 * @return Its text so far, "" outside of line editing.
 */

const char *sp_term_get_line_buffer(void)
{
	return sp_or(editor.line, "");
}

/**
 * @brief Where the word being completed ends in the line.
 *
 * @return An index in code points, valid inside a completer.
 */

int64_t sp_term_get_endidx(void)
{
	return editor.endidx;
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
		return static_cast<char*>(sp_raise(&EOFError, "%s", ""));

	len = strlen(line);

	if (line[len - 1] == '\n')
		line[len - 1] = '\0';

	return line;
}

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

/**
 * @brief Name of the user running the process.
 *
 * The first non-empty of LOGNAME, USER, LNAME and USERNAME, else the
 * account database.
 *
 * @return The login name; NULL with a pending error.
 * @exception KeyError when the user id has no account.
 */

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
		return static_cast<char*>(sp_raise(&KeyError, "%s",
				sp_repr(sp_fmt("getpwuid(): uid not found: %ld", (long)getuid()))));

	return sp_strdup(found->pw_name);
}
