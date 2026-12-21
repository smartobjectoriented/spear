/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Renders the identity at the sizes it is actually used at, through a
 * headless google-chrome screenshot of a generated proof page.
 */

#include <tools/design/logo/proof.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>

/**
 * @brief The proof page, every "{i}" standing for the image directory's URI.
 *
 * @return The HTML template.
 */

const char *IdentityProof::html(void)
{
	return "<!doctype html><meta charset=\"utf-8\"><style>\n"
	       " body{margin:0;font:13px/1.4 \"Liberation Sans\",Arial,sans-serif;color:#12263A;\n"
	       "      background:#fff;width:1160px}\n"
	       " .r{display:flex;align-items:center;gap:24px;padding:14px 24px;"
	       "border-top:1px solid #e6ebef}\n"
	       " .l{width:132px;color:#5a6b7a;font-size:11px;text-transform:uppercase;"
	       "letter-spacing:.7px;flex:none}\n"
	       " .b{padding:10px 14px;border-radius:6px;display:flex;align-items:center;gap:18px}\n"
	       " .w{background:#fff;border:1px solid #e6ebef} .d{background:#0f1720}\n"
	       " .s{background:#2980b9} .c{background:#2980b9;padding:10px}\n"
	       " .c>div{background:#e8f1f8;border-radius:8px;padding:7px 12px;display:flex;"
	       "align-items:center}\n"
	       " .m img{filter:grayscale(1) contrast(1.4)} h1{font-size:18px;margin:20px 24px 4px}\n"
	       " .n{color:#8b98a5;font-size:11px;margin:2px 24px}\n"
	       "</style><h1>SPEARKA identity</h1>\n"
	       "<div class=\"r\"><div class=\"l\">mark</div>\n"
	       " <div class=\"b w\"><img src=\"{i}/spearka-favicon.svg\" height=\"16\">\n"
	       "  <img src=\"{i}/spearka-favicon.svg\" height=\"24\">"
	       "<img src=\"{i}/spearka-favicon.svg\" height=\"32\">\n"
	       "  <img src=\"{i}/spearka-favicon.svg\" height=\"48\">"
	       "<img src=\"{i}/spearka-mark.svg\" height=\"64\"></div>\n"
	       " <div class=\"b d\"><img src=\"{i}/spearka-favicon.svg\" height=\"16\">\n"
	       "  <img src=\"{i}/spearka-favicon.svg\" height=\"32\">"
	       "<img src=\"{i}/spearka-mark.svg\" height=\"64\"></div></div>\n"
	       "<div class=\"n\">favicon at 16 \xc2\xb7 24 \xc2\xb7 32 \xc2\xb7 48 px, "
	       "then the lined mark at 64 px</div>\n"
	       "<div class=\"r\"><div class=\"l\">sidebar</div>\n"
	       " <div class=\"b s\"><img src=\"{i}/spearka-mark.svg\" height=\"64\"></div>\n"
	       " <div class=\"b c\"><div><img src=\"{i}/spearka-mark.svg\" height=\"64\"></div></div>"
	       "</div>\n"
	       "<div class=\"n\">bare theme blue, then on the light card the CSS adds</div>\n"
	       "<div class=\"r\"><div class=\"l\">horizontal</div>\n"
	       " <div class=\"b w\"><img src=\"{i}/spearka-logo-horizontal.svg\" height=\"60\"></div>"
	       "</div>\n"
	       "<div class=\"r\"><div class=\"l\">landing</div>\n"
	       " <div class=\"b w\"><img src=\"{i}/spearka-logo.svg\" height=\"104\"></div></div>\n"
	       "<div class=\"r m\"><div class=\"l\">monochrome</div>\n"
	       " <div class=\"b w\"><img src=\"{i}/spearka-logo-horizontal.svg\" height=\"46\">\n"
	       "  <img src=\"{i}/spearka-favicon.svg\" height=\"32\">"
	       "<img src=\"{i}/spearka-favicon.svg\" height=\"16\"></div>\n"
	       " <div class=\"b d\"><img src=\"{i}/spearka-favicon.svg\" height=\"32\"></div></div>\n";
}

/**
 * @brief Program entry: writes the page, screenshots it, removes the page.
 *
 * @param argc  Argument count (arguments are ignored).
 * @param argv  Arguments.
 * @return 0, or 1 when the page cannot be written or the browser fails.
 */

int IdentityProof::main(int argc, char **argv)
{
	const char *here = sp_path_join(sp_app_root(), "doc", "design", "logo", NULL);
	const char *img = sp_path_join(sp_app_root(), "doc", "source", "img", NULL);
	const char *p = sp_path_join(here, ".proof.html", NULL);
	struct sp_proc_opts opts = { .capture_output = true, .check = true };
	Strv *argv_chrome;

	if (sp_app_help(argc, argv,
			"\n"
			"Renders the identity proof page with google-chrome into\n"
			"doc/design/logo/proof.png."))
		return 0;

	if (sp_fs_write_text(p, sp_replace(IdentityProof::html(), "{i}", sp_path_as_uri(img))))
		goto fail;

	argv_chrome = Strv::of("google-chrome", "--headless", "--disable-gpu", "--no-sandbox",
				 "--hide-scrollbars", "--force-device-scale-factor=2",
				 "--window-size=1160,640",
				 sp_cat("--screenshot=", here, "/proof.png", NULL),
				 sp_cat("file://", p, NULL), NULL);
	if (!sp_proc_run(argv_chrome, &opts))
		goto fail;

	if (sp_fs_unlink(p, false))
		goto fail;

	printf("  wrote proof.png\n");

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
