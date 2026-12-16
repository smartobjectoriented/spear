/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the layout artifact checks and of reading diagram cells back out
 * of it. The expected values are the reference output for the same artifact.
 */

#include <stdlib.h>

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/standard/diagram_geometry.h>
#include <client/standard/standard_layout.h>

/** A page whose one row prints two diagram cells side by side. */

static const char artifact_json[] =
	"{\"artifact_version\": 1, \"layout_extractor_version\": \"poppler-tsv"
	"-v1\", \"source_pdf_sha256\": \"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	"aaaaaaaaaaaaaaaaaaaaaaaaaaa\", \"pages\": [{\"page\": 5, \"size\": [0"
	".0, 0.0, 600.0, 800.0], \"blocks\": [{\"block\": 0, \"bbox\": [0, 0, "
	"500, 40], \"lines\": [{\"line\": 0, \"bbox\": [10.0, 10.0, 40.0, 20.0"
	"], \"words\": [{\"text\": \"31\", \"bbox\": [10, 10, 20, 20]}, {\"tex"
	"t\": \"16\", \"bbox\": [30, 10, 40, 20]}]}, {\"line\": 1, \"bbox\": ["
	"60.0, 30.0, 250.0, 40.0], \"words\": [{\"text\": \"Horizontal\", \"bb"
	"ox\": [60, 30, 110, 40]}, {\"text\": \"Beamwidth\", \"bbox\": [112, 3"
	"0, 160, 40]}, {\"text\": \"(15..0),\", \"bbox\": [162, 30, 200, 40]},"
	" {\"text\": \"Degrees\", \"bbox\": [202, 30, 250, 40]}]}, {\"line\": "
	"2, \"bbox\": [300.0, 30.0, 480.0, 40.0], \"words\": [{\"text\": \"Ver"
	"tical\", \"bbox\": [300, 30, 340, 40]}, {\"text\": \"Beamwidth\", \"b"
	"box\": [342, 30, 390, 40]}, {\"text\": \"(15..0),\", \"bbox\": [392, "
	"30, 430, 40]}, {\"text\": \"Degrees\", \"bbox\": [432, 30, 480, 40]}]"
	"}]}]}], \"layout_fingerprint\": \"c04f2c92fe5c6a63876d424fc0383427c55"
	"29a422a308ec11788f101d778685d\"}";

#define SHA_A "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"

/**
 * @brief An artifact validates against its own PDF and fails once tampered with.
 */

static void test_validate(void)
{
	sp_val *artifact = sp_json_loads(artifact_json);

	SP_EXPECT(standard_layout_validate_layout(artifact, SHA_A) == artifact);
	SP_EXPECT(standard_layout_validate_layout(artifact, "b") == NULL);
	SP_EXPECT_STR(sp_err_msg(), "layout artifact belongs to a different PDF");
	sp_err_clear();
	artifact = sp_json_loads(artifact_json);
	spv_set_str(artifact, "layout_extractor_version", "other");
	SP_EXPECT(standard_layout_validate_layout(artifact, NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "layout fingerprint mismatch");
	sp_err_clear();
}

/**
 * @brief The two printed cells of a flattened row are found and kept apart.
 */

static void test_cells(void)
{
	char template_[] = "/tmp/test_diagram_geometry.XXXXXX";
	char *root = mkdtemp(template_);
	char *dir;
	Vec *cells;
	const Cell *first, *second;
	sp_val *unit;

	SP_EXPECT(root != NULL);
	if (!root)
		return;

	setenv("SPEAR_STANDARDS_ROOT", root, 1);
	dir = sp_path_join(root, "s", "r", NULL);
	SP_EXPECT_INT(sp_fs_makedirs(dir, 0700, true), 0);
	SP_EXPECT_INT(sp_fs_write_text(sp_path_join(dir, "layout.json", NULL), artifact_json), 0);

	unit = spv_dict_of("page", spv_int(5), "source_id", spv_str("std-x"),
			   "text", spv_str("1    Horizontal Beamwidth (15..0), Degrees        "
					   "Vertical Beamwidth (15..0), Degrees"), NULL);
	cells = diagram_geometry_cells_for_unit(unit, "s", "r");
	SP_EXPECT(cells != NULL);
	if (!cells)
		return;

	SP_EXPECT_INT(cells->len, 2);
	if (cells->len != 2)
		return;

	first = static_cast<const Cell*>(cells->items[0]);
	second = static_cast<const Cell*>(cells->items[1]);
	SP_EXPECT_STR(first->key(), "horizontalbeamwidthdegrees");
	SP_EXPECT_STR(second->key(), "verticalbeamwidthdegrees");
	SP_EXPECT_INT(first->msb, 15);
	SP_EXPECT_INT(first->lsb, 0);
	SP_EXPECT_STR(sp_json_dumps(second->provenance()),
		      "{\"source_id\": \"std-x\", \"page\": 5, \"block\": 0, \"line\": 2, \""
		      "bbox\": [300.0, 30.0, 480.0, 40.0], \"text\": \"Vertical Beamwidth (1"
		      "5..0), Degrees\", \"range_text\": \"(15..0)\"}");
	SP_EXPECT_INT(diagram_geometry_independent(cells)->len, 1);
	SP_EXPECT_STR(diagram_geometry_layout_fingerprint("s", "r"),
		      "c04f2c92fe5c6a63876d424fc0383427c5529a422a308ec11788f101d778685d");
	sp_fs_rmtree(root, true);
}

/**
 * @brief Runs the layout tests.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_validate);
	SP_RUN(test_cells);

	return sp_test_report();
}
