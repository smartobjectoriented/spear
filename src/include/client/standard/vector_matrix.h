/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Float32 matrices in the array-file format the vector index and its
 * embedding cache are stored in: a magic string, a short header giving the
 * element type and the shape, then the values in row order.
 *
 * A matrix is read by mapping its file, never by parsing it: one row per
 * source unit of a large document is gigabytes.
 */

#ifndef STANDARD_VECTOR_MATRIX_H
#define STANDARD_VECTOR_MATRIX_H

#include <common/sp.h>

class VectorMatrix;

/** Element type of the matrices this harness writes: little-endian float32. */

#define VECTOR_MATRIX_FLOAT32 "<f4"

/**
 * @brief An array file mapped read-only.
 *
 * The header is reported as the file states it, so a caller can refuse a
 * file of another element type or rank. data may be read as float32 rows
 * only when descr is VECTOR_MATRIX_FLOAT32 and ndim is 2.
 */

class VectorMatrix {
public:
	const float *data;	/**< rows * dimension values in row order, inside the mapping */
	size_t rows;		/**< first axis; 0 when the file declares no axis */
	size_t dimension;	/**< second axis; 0 when the file declares fewer than two */
	size_t ndim;		/**< number of axes the file declares */
	const char *descr;	/**< element type the file declares */
	size_t itemsize;	/**< bytes per element, from descr */
	bool fortran_order;	/**< true when the file stores its values column first */
	void *map;		/**< the mapping, released when the matrix is collected */
	size_t map_len;		/**< bytes mapped */

	/**
	 * @brief Maps an array file read-only and reads its header.
	 *
	 * The values are not read: the file must only be long enough to hold what
	 * its header declares.
	 *
	 * @param path  File to map.
	 * @return The matrix; NULL with a pending error on failure.
	 * @exception FileNotFoundError when the file does not exist.
	 * @exception OSError when it cannot be opened or mapped.
	 * @exception ValueError when it is not an array file, holds objects rather
	 *            than numbers, or is shorter than its header declares.
	 */

	static VectorMatrix *load(const char *path);

	/**
	 * @brief The array file holding count rows of dimension float32 values.
	 *
	 * Deterministic: the same rows always give the same bytes, which is what
	 * lets a checksum of the file identify the vectors.
	 *
	 * @param rows       count * dimension values in row order; may be NULL when count is 0.
	 * @param count      Number of rows.
	 * @param dimension  Values per row.
	 * @return The file's bytes.
	 */

	static struct sp_bytes encode(const float *rows, size_t count, size_t dimension);
};

/**
 * @brief One row of a float32 matrix of rank 2.
 *
 * @param matrix  A matrix whose descr is VECTOR_MATRIX_FLOAT32 and ndim is 2.
 * @param row     Row index, below matrix->rows.
 * @return The row's matrix->dimension values.
 */

static inline const float *vector_matrix_row(const VectorMatrix *matrix, size_t row)
{
	return matrix->data + row * matrix->dimension;
}

#endif
