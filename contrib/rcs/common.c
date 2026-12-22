/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <err.h>
#include <string.h>

#include "common.h"

bool
rcs_line (FILE *file, char **line, size_t *capacity)
{
	ssize_t n = getline(line, capacity, file);
	if (n < 0) {
		if (ferror(file) || !feof(file))
			err(1, "getline");
		return false;
	}
	if (memchr(*line, 0, (size_t)n))
		errx(1, "unexpected NUL in text");
	if ((*line)[n - 1] == '\n')
		(*line)[n - 1] = 0;
	return true;
}

bool
rcs_oid (char const *text)
{
	size_t len = strspn(text, "0123456789abcdef");
	return (len == 40 || len == 64) && !text[len];
}

void
rcs_close (FILE *file)
{
	if (ferror(file))
		errx(1, "I/O error on stream");
	if (fclose(file))
		err(1, "fclose");
}

FILE *
rcs_report (char const *name, char const *header)
{
	FILE *out = fopen(name, "wx");
	if (!out || fprintf(out, "%s\n", header) < 0)
		err(1, "%s", name);
	return out;
}
