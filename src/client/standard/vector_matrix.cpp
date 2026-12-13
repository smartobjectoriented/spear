/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Float32 matrices in the array-file format the vector index and its
 * embedding cache are stored in.
 *
 * The file is a magic string, a format version, the length of a header, the
 * header (a dict literal giving the element type, the storage order and the
 * shape, padded with spaces up to a newline) and then the values.
 */

#include <client/standard/vector_matrix.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAGIC "\x93NUMPY"
#define MAGIC_LEN 6
#define ARRAY_ALIGN 64

/* Room kept after the first axis, so a file can grow in place without moving its values. */

#define GROWTH_AXIS_MAX_DIGITS 21

/**
 * @brief Releases the mapping of a matrix that is being collected.
 *
 * @param obj  The struct vector_matrix.
 * @param ctx  Unused.
 */

static void unmap_matrix(void *obj, void *ctx)
{
	struct vector_matrix *matrix = static_cast<struct vector_matrix*>(obj);

	if (matrix->map)
		munmap(matrix->map, matrix->map_len);
}

/**
 * @brief Raises the error of a file that ends before a part of its header.
 *
 * @param what      The part being read.
 * @param expected  Bytes that part needs.
 * @param got       Bytes the file still had.
 * @return Always NULL.
 */

static void *short_read(const char *what, size_t expected, size_t got)
{
	return sp_raise(&ValueError, "EOF: reading %s, expected %zu bytes got %zu", what, expected,
			got);
}

/**
 * @brief Finds the value of a key in a header's dict literal.
 *
 * @param header  The header text.
 * @param key     Key, quotes included.
 * @return The first character of the value; NULL when the key is absent or
 *         is not followed by a colon.
 */

static const char *header_value(const char *header, const char *key)
{
	const char *at = strstr(header, key);

	if (!at)
		return NULL;

	at += strlen(key);

	while (*at == ' ')
		at++;

	if (*at != ':')
		return NULL;

	at++;

	while (*at == ' ')
		at++;

	return at;
}

/**
 * @brief Reads the element type, storage order and shape from a header.
 *
 * @param header  The header text.
 * @param matrix  Receives descr, itemsize, fortran_order, ndim, rows and dimension.
 * @param count   Receives the number of elements.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the header cannot be read, names an element
 *            type that is not a plain number, or declares a size that
 *            cannot be represented.
 */

static int parse_header(const char *header, struct vector_matrix *matrix, size_t *count)
{
	const char *descr = header_value(header, "'descr'");
	const char *order = header_value(header, "'fortran_order'");
	const char *shape = header_value(header, "'shape'");
	const char *end;
	char *digits_end;
	size_t total = 1;

	if (!descr || !order || !shape || *shape != '(')
		return SP_RAISE_INT(&ValueError, "Cannot parse header: %s", sp_repr(header));

	if (*descr != '\'' || !(end = strchr(descr + 1, '\'')))
		return SP_RAISE_INT(&ValueError, "descr is not a valid dtype descriptor: %s",
				    sp_repr(sp_strip(descr)));

	matrix->descr = sp_strndup(descr + 1, (size_t)(end - descr - 1));

	if (strchr(matrix->descr, 'O'))
		return SP_RAISE_INT(&ValueError, "Array can't be memory-mapped: objects in dtype.");

	/* Byte order, one type letter, then the size in bytes. */

	if (strlen(matrix->descr) < 3 || !strchr("<>|=", matrix->descr[0]) ||
	    !strchr("fiubc", matrix->descr[1]))
		return SP_RAISE_INT(&ValueError, "descr is not a valid dtype descriptor: %s",
				    sp_repr(matrix->descr));

	errno = 0;
	matrix->itemsize = strtoul(matrix->descr + 2, &digits_end, 10);

	if (errno || *digits_end || matrix->itemsize == 0 || matrix->itemsize > 32)
		return SP_RAISE_INT(&ValueError, "descr is not a valid dtype descriptor: %s",
				    sp_repr(matrix->descr));

	if (sp_startswith(order, "True"))
		matrix->fortran_order = true;
	else if (sp_startswith(order, "False"))
		matrix->fortran_order = false;
	else
		return SP_RAISE_INT(&ValueError, "fortran_order must be a valid bool: %s",
				    sp_repr(sp_strip(order)));

	shape++;

	for (;;) {
		unsigned long long axis;

		while (*shape == ' ')
			shape++;

		if (*shape == ')')
			break;

		if (*shape < '0' || *shape > '9')
			return SP_RAISE_INT(&ValueError, "shape is not valid: %s",
					    sp_repr(sp_strip(header_value(header, "'shape'"))));

		errno = 0;
		axis = strtoull(shape, &digits_end, 10);

		if (errno || __builtin_mul_overflow(total, (size_t)axis, &total))
			return SP_RAISE_INT(&ValueError, "shape is not valid: %s",
					    sp_repr(sp_strip(header_value(header, "'shape'"))));

		if (matrix->ndim == 0)
			matrix->rows = (size_t)axis;
		else if (matrix->ndim == 1)
			matrix->dimension = (size_t)axis;

		matrix->ndim++;
		shape = digits_end;

		while (*shape == ' ')
			shape++;

		if (*shape == ',')
			shape++;
		else if (*shape != ')')
			return SP_RAISE_INT(&ValueError, "shape is not valid: %s",
					    sp_repr(sp_strip(header_value(header, "'shape'"))));
	}

	*count = total;

	return 0;
}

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

struct vector_matrix *vector_matrix_load(const char *path)
{
	struct vector_matrix *matrix = SP_NEW(struct vector_matrix);
	uint8_t preamble[12];
	struct stat st;
	size_t length_size, header_len, offset, count, bytes;
	ssize_t got;
	char *header;
	void *map;
	int fd;

	fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return static_cast<struct vector_matrix*>(sp_raise_errno(errno, path));

	if (fstat(fd, &st) < 0) {
		int err = errno;

		close(fd);

		return static_cast<struct vector_matrix*>(sp_raise_errno(err, path));
	}

	got = pread(fd, preamble, sizeof(preamble), 0);

	if (got < 0) {
		int err = errno;

		close(fd);

		return static_cast<struct vector_matrix*>(sp_raise_errno(err, path));
	}

	if (got == 0) {
		close(fd);

		return static_cast<struct vector_matrix*>(sp_raise(&EOFError, "No data left in file"));
	}

	if ((size_t)got >= 4 && (!memcmp(preamble, "PK\x03\x04", 4) ||
				 !memcmp(preamble, "PK\x05\x06", 4))) {
		close(fd);

		return static_cast<struct vector_matrix*>(sp_raise(&Exception, "File is not a zip file"));
	}

	if ((size_t)got < MAGIC_LEN || memcmp(preamble, MAGIC, MAGIC_LEN)) {
		close(fd);

		return static_cast<struct vector_matrix*>(sp_raise(&ValueError,
				"This file contains pickled (object) data. If you trust the file "
				"you can load it unsafely using the `allow_pickle=` keyword "
				"argument or `pickle.load()`."));
	}

	if ((size_t)got < MAGIC_LEN + 2) {
		close(fd);

		return static_cast<struct vector_matrix*>(short_read("magic string", MAGIC_LEN + 2, (size_t)got));
	}

	if (preamble[7] != 0 || preamble[6] < 1 || preamble[6] > 3) {
		close(fd);

		return static_cast<struct vector_matrix*>(sp_raise(&ValueError,
				"Invalid version (%d, %d). we only support format version (1,0), "
				"(2,0), and (3,0)", preamble[6], preamble[7]));
	}

	length_size = preamble[6] == 1 ? 2 : 4;

	if ((size_t)got < MAGIC_LEN + 2 + length_size) {
		close(fd);

		return static_cast<struct vector_matrix*>(short_read("array header length", length_size,
				  (size_t)got - (MAGIC_LEN + 2)));
	}

	header_len = preamble[8] | ((size_t)preamble[9] << 8);

	if (length_size == 4)
		header_len |= ((size_t)preamble[10] << 16) | ((size_t)preamble[11] << 24);

	offset = MAGIC_LEN + 2 + length_size;
	header = static_cast<char*>(sp_alloc_atomic(header_len + 1));
	got = pread(fd, header, header_len, (off_t)offset);

	if (got < 0) {
		int err = errno;

		close(fd);

		return static_cast<struct vector_matrix*>(sp_raise_errno(err, path));
	}

	if ((size_t)got < header_len) {
		close(fd);

		return static_cast<struct vector_matrix*>(short_read("array header", header_len, (size_t)got));
	}

	header[header_len] = '\0';
	offset += header_len;

	if (parse_header(header, matrix, &count) < 0) {
		close(fd);

		return NULL;
	}

	if (__builtin_mul_overflow(count, matrix->itemsize, &bytes) ||
	    bytes > (size_t)st.st_size || offset > (size_t)st.st_size - bytes) {
		close(fd);

		return static_cast<struct vector_matrix*>(sp_raise(&ValueError, "mmap length is greater than file size"));
	}

	if (bytes == 0) {
		close(fd);
		matrix->data = (const float *)(const void *)header;

		return matrix;
	}

	map = mmap(NULL, offset + bytes, PROT_READ, MAP_SHARED, fd, 0);

	if (map == MAP_FAILED) {
		int err = errno;

		close(fd);

		return static_cast<struct vector_matrix*>(sp_raise_errno(err, path));
	}

	close(fd);
	matrix->map = map;
	matrix->map_len = offset + bytes;
	matrix->data = (const float *)(const void *)((const char *)map + offset);
	sp_set_finalizer(matrix, unmap_matrix, NULL);

	return matrix;
}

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

struct sp_bytes vector_matrix_encode(const float *rows, size_t count, size_t dimension)
{
	struct sp_bytes out;
	char *header, *first_axis;
	size_t header_len, pad, total;
	uint8_t *data;

	first_axis = sp_fmt("%zu", count);
	header = sp_fmt("{'descr': '%s', 'fortran_order': False, 'shape': (%s, %zu), }%*s",
			VECTOR_MATRIX_FLOAT32, first_axis, dimension,
			(int)(GROWTH_AXIS_MAX_DIGITS - strlen(first_axis)), "");

	/* The values start on a multiple of the alignment; the newline is counted. */

	header_len = strlen(header) + 1;
	pad = ARRAY_ALIGN - ((MAGIC_LEN + 4 + header_len) % ARRAY_ALIGN);
	header_len += pad;
	total = MAGIC_LEN + 4 + header_len + count * dimension * sizeof(float);
	data = static_cast<uint8_t*>(sp_alloc_atomic(total + 1));
	memcpy(data, MAGIC, MAGIC_LEN);
	data[6] = 1;
	data[7] = 0;
	data[8] = (uint8_t)(header_len & 0xff);
	data[9] = (uint8_t)(header_len >> 8);
	memset(data + 10, ' ', header_len);
	memcpy(data + 10, header, strlen(header));
	data[10 + header_len - 1] = '\n';

	if (count && dimension)
		memcpy(data + 10 + header_len, rows, count * dimension * sizeof(float));

	out.data = data;
	out.len = total;

	return out;
}
