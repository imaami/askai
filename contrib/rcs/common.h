/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ASKAI_RCS_COMMON_H_
#define ASKAI_RCS_COMMON_H_

#include <stdbool.h>
#include <stdio.h>

/** The offline tools exit on malformed input or an I/O failure. */
bool rcs_line (FILE *file, char **line, size_t *capacity);
bool rcs_oid (char const *text);
FILE *rcs_report (char const *name, char const *header);
void rcs_close (FILE *file);

#endif
