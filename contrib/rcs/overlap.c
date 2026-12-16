/* SPDX-License-Identifier: GPL-3.0-or-later */
/** Compare file revision bytes between independent RCS imports. */
#define _GNU_SOURCE

#include <err.h>
#include <glob.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "common.h"

static void
overlap_sql (sqlite3 *db, char const *sql)
{
	if (sqlite3_exec(db, sql, NULL, NULL, NULL) != SQLITE_OK)
		errx(1, "SQLite: %s", sqlite3_errmsg(db));
}

static sqlite3_stmt *
overlap_prepare (sqlite3 *db, char const *sql)
{
	sqlite3_stmt *stmt;
	if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK)
		errx(1, "SQLite: %s", sqlite3_errmsg(db));
	return stmt;
}

static void
overlap_text (sqlite3_stmt *stmt, int field, char const *text)
{
	if (sqlite3_bind_text(stmt, field, text, -1, SQLITE_TRANSIENT) != SQLITE_OK)
		errx(1, "SQLite: %s", sqlite3_errmsg(sqlite3_db_handle(stmt)));
}

static void
overlap_insert (sqlite3_stmt *stmt)
{
	if (sqlite3_step(stmt) != SQLITE_DONE || sqlite3_reset(stmt) != SQLITE_OK)
		errx(1, "SQLite: %s", sqlite3_errmsg(sqlite3_db_handle(stmt)));
}

/* import-rcs writes one validated Git blob ID per mapped file revision.
 * Keep the public mapping compact and join its two streams in input order.
 */
static void
overlap_map (sqlite3_stmt *insert, char const *filename)
{
	char *blobname;
	if (asprintf(&blobname, "%s.blobs", filename) < 0)
		err(1, "asprintf");
	FILE *map = fopen(filename, "r");
	if (!map)
		err(1, "%s", filename);
	FILE *blobs = fopen(blobname, "r");
	if (!blobs)
		err(1, "%s", blobname);
	char *source = strrchr(blobname, '/') + 1;
	*strchr(source, '.') = '\0';
	overlap_text(insert, 1, source);
	free(blobname);

	char *line = NULL, *blob = NULL;
	size_t capacity = 0, blob_capacity = 0, number = 1;
	if (!rcs_line(map, &line, &capacity) || strcmp(line, "path\trev\tcommit"))
		errx(1, "%s: expected path, rev and commit columns", filename);
	while (rcs_line(map, &line, &capacity)) {
		++number;
		char *rest = line;
		char const *path = strsep(&rest, "\t");
		char const *rev = strsep(&rest, "\t");
		if (!*path || !rev || !*rev || !rest || !rcs_oid(rest))
			errx(1, "%s:%zu: invalid revision mapping", filename, number);
		if (!rcs_line(blobs, &blob, &blob_capacity) || !rcs_oid(blob))
			errx(1, "%s:%zu: missing or invalid mapped blob", filename, number);
		overlap_text(insert, 2, path);
		overlap_text(insert, 3, rev);
		overlap_text(insert, 4, rest);
		overlap_text(insert, 5, blob);
		overlap_insert(insert);
	}
	if (rcs_line(blobs, &blob, &blob_capacity))
		errx(1, "%s: excess mapped blobs", filename);
	rcs_close(map);
	rcs_close(blobs);
	free(line);
	free(blob);
}

static void
overlap_report (sqlite3 *db, char const *name, char const *header, char const *sql)
{
	sqlite3_stmt *stmt = overlap_prepare(db, sql);
	FILE *out = rcs_report(name, header);
	int const cols = sqlite3_column_count(stmt);
	int rc;
	while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
		for (int i = 0; i < cols; ++i) {
			char const *value = (char const *)sqlite3_column_text(stmt, i);
			if (!value)
				errx(1, "SQLite: %s", sqlite3_errmsg(db));
			if (fputs(value, out) == EOF || fputc(i + 1 < cols ? '\t' : '\n', out) == EOF)
				err(1, "%s", name);
		}
	}
	if (rc != SQLITE_DONE)
		errx(1, "SQLite: %s", sqlite3_errmsg(db));
	sqlite3_finalize(stmt);
	rcs_close(out);
}

int
main (int argc, char **argv)
{
	if (argc != 2)
		errx(2, "usage: %s REPORT_DIR", argv[0]);
	if (chdir(argv[1]))
		err(1, "%s", argv[1]);
	sqlite3 *db;
	if (sqlite3_open("", &db) != SQLITE_OK)
		errx(1, "cannot create temporary SQLite database");
	overlap_sql(db,
		"BEGIN;"
		"CREATE TABLE rev(source TEXT,path TEXT,rev TEXT,sha TEXT NOT NULL,blob TEXT NOT NULL,"
		  "PRIMARY KEY(source,path,rev)) WITHOUT ROWID;");
	sqlite3_stmt *insert = overlap_prepare(db, "INSERT INTO rev VALUES (?,?,?,?,?)");
	glob_t maps;
	if (glob("revisions/*.tsv", GLOB_ERR, NULL, &maps))
		errx(1, "cannot enumerate revision maps");
	for (size_t i = 0; i < maps.gl_pathc; ++i)
		overlap_map(insert, maps.gl_pathv[i]);
	globfree(&maps);
	sqlite3_finalize(insert);
	overlap_sql(db,
		"CREATE INDEX numbered ON rev(path,rev,source);"
		"CREATE INDEX contents ON rev(path,blob,source,rev);"
		"CREATE TEMP TABLE seeds AS "
		  "SELECT a.source child,b.source donor,a.path,a.sha,a.blob,"
		  "min(b.rev) example,count(*) matches FROM rev a JOIN rev b "
		  "ON b.path=a.path AND b.blob=a.blob AND b.source<>a.source "
		  "WHERE a.rev='1.1' GROUP BY a.source,b.source,a.path;"
		"COMMIT;");
	/* Keep the original column order. Import now fails on a missing
	 * blob, so unavailable_numbered is always zero. */
	overlap_report(db, "overlaps.tsv",
		"child\tdonor\tequal_numbered\tdifferent_numbered\tunavailable_numbered"
		"\tmatched_initial_paths\tlive_initial_paths",
		"WITH sources AS (SELECT DISTINCT source name FROM rev),"
		"shared AS (SELECT a.source lo,b.source hi,"
		  "sum(a.blob=b.blob) same,sum(a.blob<>b.blob) diff "
		  "FROM rev a JOIN rev b ON b.path=a.path AND b.rev=a.rev "
		  "AND b.source>a.source GROUP BY a.source,b.source),"
		"matched AS (SELECT child,donor,count(*) n FROM seeds GROUP BY child,donor),"
		"initials AS (SELECT source,count(*) n FROM rev WHERE rev='1.1' GROUP BY source) "
		"SELECT c.name,d.name,coalesce(s.same,0),coalesce(s.diff,0),0,"
		  "coalesce(m.n,0),coalesce(i.n,0) "
		  "FROM sources c CROSS JOIN sources d "
		  "LEFT JOIN shared s ON s.lo=min(c.name,d.name) AND s.hi=max(c.name,d.name) "
		  "LEFT JOIN matched m ON m.child=c.name AND m.donor=d.name "
		  "LEFT JOIN initials i ON i.source=c.name "
		  "WHERE c.name<>d.name ORDER BY c.name,d.name");
	overlap_report(db, "conflicts.tsv",
		"source_a\tsource_b\tpath\trev\tcommit_a\tblob_a\tcommit_b\tblob_b",
		"SELECT a.source,b.source,a.path,a.rev,a.sha,a.blob,b.sha,b.blob "
		  "FROM rev a JOIN rev b ON b.path=a.path AND b.rev=a.rev "
		  "WHERE b.source>a.source AND b.blob<>a.blob "
		  "ORDER BY a.source,b.source,a.path,a.rev");
	overlap_report(db, "initial-matches.tsv",
		"child\tdonor\tpath\tinitial_commit\tblob\tdonor_rev_example"
		"\tdonor_commit_example\tmatching_donor_revisions",
		"SELECT s.child,s.donor,s.path,s.sha,s.blob,s.example,b.sha,s.matches "
		  "FROM seeds s JOIN rev b ON b.source=s.donor AND b.path=s.path "
		  "AND b.rev=s.example ORDER BY s.child,s.donor,s.path");
	if (sqlite3_close(db) != SQLITE_OK)
		errx(1, "closing temporary database");
	return 0;
}
