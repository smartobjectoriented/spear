/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * tools/binary_extensions.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * File extensions of binary content, which text operations skip.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its tools/binary_extensions module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#include <client/agent/hermes/binary_extensions.h>

/**
 * @brief The binary extensions, lower case with their dot (".png", ".zip").
 *
 * ".pdf" is not one of them: its syntax is text and an agent may want to
 * inspect it.
 *
 * @return The set, which must not be modified.
 */

const Set *binary_extensions_binary_extensions(void)
{
	static Set *extensions;

	if (!extensions)
		extensions = Set::of(
			/* Images */
			".png", ".jpg", ".jpeg", ".gif", ".bmp", ".ico", ".webp", ".tiff", ".tif",
			/* Videos */
			".mp4", ".mov", ".avi", ".mkv", ".webm", ".wmv", ".flv", ".m4v", ".mpeg",
			".mpg",
			/* Audio */
			".mp3", ".wav", ".ogg", ".flac", ".aac", ".m4a", ".wma", ".aiff", ".opus",
			/* Archives */
			".zip", ".tar", ".gz", ".bz2", ".7z", ".rar", ".xz", ".z", ".tgz", ".iso",
			/* Executables and binaries */
			".exe", ".dll", ".so", ".dylib", ".bin", ".o", ".a", ".obj", ".lib",
			".app", ".msi", ".deb", ".rpm",
			/* Documents */
			".doc", ".docx", ".xls", ".xlsx", ".ppt", ".pptx",
			".odt", ".ods", ".odp",
			/* Fonts */
			".ttf", ".otf", ".woff", ".woff2", ".eot",
			/* Bytecode and VM artifacts */
			".pyc", ".pyo", ".class", ".jar", ".war", ".ear", ".node", ".wasm", ".rlib",
			/* Database files */
			".sqlite", ".sqlite3", ".db", ".mdb", ".idx",
			/* Design and 3D */
			".psd", ".ai", ".eps", ".sketch", ".fig", ".xd", ".blend", ".3ds", ".max",
			/* Flash */
			".swf", ".fla",
			/* Lock and profiling data */
			".lockb", ".dat", ".data",
			NULL);

	return extensions;
}

/**
 * @brief Whether a path has a binary extension.
 *
 * A string test only: what follows the last dot, case ignored.
 *
 * @param path  File path.
 * @return true when the extension is in binary_extensions_binary_extensions().
 */

bool binary_extensions_has_binary_extension(const char *path)
{
	ssize_t dot = sp_rfind(path, ".");

	if (dot == -1)
		return false;

	return Set::has(binary_extensions_binary_extensions(), sp_lower(path + dot));
}
