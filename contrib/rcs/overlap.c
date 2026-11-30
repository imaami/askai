/* SPDX-License-Identifier: GPL-3.0-or-later */
/** Compare file revision bytes between independent RCS imports. */
#define _GNU_SOURCE
#include <ctype.h>
#include <err.h>
#include <errno.h>
#include <glob.h>
#include <sqlite3.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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

static bool
overlap_oid (char const *oid)
{
	size_t len = strspn(oid, "0123456789abcdef");
	return (len == 40 || len == 64) && !oid[len];
}

/* Rowids record request order across all per-source maps. The temporary
 * database keeps memory usage independent of the number of revisions.
 */
static void
overlap_map (sqlite3 *db, FILE *requests, char const *filename)
{
	char *source = strdup(filename + sizeof("revisions/") - 1);
	if (!source)
		err(1, "strdup");
	source[strlen(source) - (sizeof(".tsv") - 1)] = '\0';
	size_t id_len = strspn(source, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-");
	if (!isalnum((unsigned char)source[0]) || id_len > 64 || source[id_len])
		errx(1, "%s: invalid source ID", filename);
	FILE *map = fopen(filename, "r");
	if (!map)
		err(1, "%s", filename);

	sqlite3_stmt *stmt = overlap_prepare(db, "INSERT INTO sources VALUES (?)");
	overlap_text(stmt, 1, source);
	overlap_insert(stmt);
	sqlite3_finalize(stmt);
	stmt = overlap_prepare(db, "INSERT INTO rev(source,path,rev,sha) VALUES (?,?,?,?)");
	overlap_text(stmt, 1, source);
	char *line = NULL;
	size_t cap = 0;
	ssize_t len = getline(&line, &cap, map);
	if (len != (ssize_t)sizeof("path\trev\tcommit\n") - 1 || strcmp(line, "path\trev\tcommit\n"))
		errx(1, "%s: expected path, rev and commit columns", filename);
	size_t number = 1;
	while ((len = getline(&line, &cap, map)) >= 0) {
		++number;
		if (len < 2 || line[len-1] != '\n' || memchr(line, '\r', len) || memchr(line, '\0', len))
			errx(1, "%s:%zu: invalid record", filename, number);
		line[len-1] = '\0';
		char *fields = line;
		char const *path = strsep(&fields, "\t");
		char const *rev = strsep(&fields, "\t");
		if (!*path || !rev || !*rev || !fields || !overlap_oid(fields))
			errx(1, "%s:%zu: invalid path, revision or object ID", filename, number);
		overlap_text(stmt, 2, path);
		overlap_text(stmt, 3, rev);
		overlap_text(stmt, 4, fields);
		overlap_insert(stmt);
		/* Verify both objects: a nonexistent commit must never be
		 * classified as an absent file in a valid commit. */
		if (fprintf(requests, "%s\n%s:%s\n", fields, fields, path) < 0)
			err(1, "write git requests");
	}
	if (ferror(map) || !feof(map))
		err(1, "%s", filename);
	fclose(map);
	free(line);
	free(source);
	sqlite3_finalize(stmt);
}

static void
overlap_rewind (FILE *file)
{
	if (fflush(file) || fseeko(file, 0, SEEK_SET))
		err(1, "rewind temporary file");
}

/* Spool the batch input and output. Git never waits for us to drain its
 * output while we are blocked writing more requests.
 */
static void
overlap_git (FILE *requests, FILE *results, char const *repo)
{
	overlap_rewind(requests);
	pid_t child = fork();
	if (child < 0)
		err(1, "fork");
	if (!child) {
		if (dup2(fileno(requests), STDIN_FILENO) < 0 || dup2(fileno(results), STDOUT_FILENO) < 0)
			_exit(126);
		execlp("git", "git", "--no-replace-objects", "--git-dir", repo, "cat-file",
		       "--batch-check=%(objecttype) %(objectname)", (char *)NULL);
		_exit(127);
	}
	int status;
	while (waitpid(child, &status, 0) < 0)
		if (errno != EINTR)
			err(1, "waitpid");
	if (!WIFEXITED(status) || WEXITSTATUS(status))
		errx(1, "git cat-file failed");
	overlap_rewind(results);
}

static void
overlap_blobs (sqlite3 *db, FILE *results)
{
	sqlite3_stmt *rev = overlap_prepare(db, "SELECT rowid,sha,path FROM rev ORDER BY rowid");
	sqlite3_stmt *add = overlap_prepare(db, "INSERT INTO hashes VALUES (?,?)");
	char *line = NULL;
	size_t cap = 0;
	int rc;
	while ((rc = sqlite3_step(rev)) == SQLITE_ROW) {
		char const *sha = (char const *)sqlite3_column_text(rev, 1);
		if (!sha)
			errx(1, "SQLite: %s", sqlite3_errmsg(db));
		size_t n = strlen(sha);
		ssize_t len = getline(&line, &cap, results);
		if (len != (ssize_t)(sizeof("commit ") + n) || line[len-1] != '\n' ||
		    memcmp(line, "commit ", sizeof("commit ") - 1) ||
		    memcmp(line + sizeof("commit ") - 1, sha, n))
			errx(1, "revision map references invalid commit %s", sha);
		len = getline(&line, &cap, results);
		if (len < 1 || line[len-1] != '\n')
			errx(1, "git cat-file: incomplete response");
		line[len-1] = '\0';
		if (!strncmp(line, "blob ", 5) && overlap_oid(line + 5)) {
			if (sqlite3_bind_int64(add, 1, sqlite3_column_int64(rev, 0)) != SQLITE_OK)
				errx(1, "SQLite: %s", sqlite3_errmsg(db));
			overlap_text(add, 2, line + 5);
			overlap_insert(add);
		} else {
			char const *path = (char const *)sqlite3_column_text(rev, 2);
			if (!path)
				errx(1, "SQLite: %s", sqlite3_errmsg(db));
			size_t p = strlen(path);
			/* The mapping can refer to a dead revision. A directory
			 * at the former path also has no file bytes to compare. */
			if (!strncmp(line, "tree ", 5) && overlap_oid(line + 5))
				continue;
			if ((size_t)len != n + 1 + p + sizeof(" missing") ||
			    memcmp(line, sha, n) || line[n] != ':' ||
			    memcmp(line + n + 1, path, p) || strcmp(line + n + 1 + p, " missing"))
				errx(1, "git cat-file: unexpected response for %s:%s", sha, path);
		}
	}
	if (rc != SQLITE_DONE)
		errx(1, "SQLite: %s", sqlite3_errmsg(db));
	if (fgetc(results) != EOF || ferror(results))
		errx(1, "git cat-file: unexpected trailing data or read error");
	sqlite3_finalize(add);
	sqlite3_finalize(rev);
	free(line);
}

static void
overlap_report (sqlite3 *db, char const *name, char const *header, char const *sql)
{
	sqlite3_stmt *stmt = overlap_prepare(db, sql);
	FILE *out = fopen(name, "wx");
	if (!out)
		err(1, "%s", name);
	if (fprintf(out, "%s\n", header) < 0)
		err(1, "%s", name);
	int rc;
	while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
		int cols = sqlite3_column_count(stmt);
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
	if (fclose(out))
		err(1, "%s", name);
}

int
main (int argc, char **argv)
{
	if (argc != 3)
		errx(2, "usage: %s BARE_REPO REPORT_DIR", argv[0]);
	char *repo = realpath(argv[1], NULL);
	if (!repo || chdir(argv[2]))
		err(1, "open repository or report directory");
	sqlite3 *db;
	if (sqlite3_open("", &db) != SQLITE_OK)
		errx(1, "cannot create temporary SQLite database");
	overlap_sql(db,
		"BEGIN;"
		"CREATE TABLE sources(name TEXT PRIMARY KEY) WITHOUT ROWID;"
		"CREATE TABLE rev(source TEXT,path TEXT,rev TEXT,sha TEXT,blob TEXT,"
		  "UNIQUE(source,path,rev));"
		"CREATE TABLE hashes(id INTEGER PRIMARY KEY,blob TEXT);");
	FILE *requests = tmpfile();
	FILE *results = tmpfile();
	if (!requests || !results)
		err(1, "tmpfile");
	glob_t maps;
	if (glob("revisions/*.tsv", GLOB_ERR, NULL, &maps))
		errx(1, "cannot enumerate revision maps");
	for (size_t i = 0; i < maps.gl_pathc; ++i)
		overlap_map(db, requests, maps.gl_pathv[i]);
	globfree(&maps);
	overlap_git(requests, results, repo);
	fclose(requests);
	free(repo);
	overlap_blobs(db, results);
	fclose(results);
	overlap_sql(db,
		"UPDATE rev SET blob=(SELECT blob FROM hashes WHERE id=rev.rowid);"
		"DROP TABLE hashes;"
		"CREATE INDEX numbered ON rev(path,rev,source);"
		"CREATE INDEX contents ON rev(path,blob,source,rev);"
		"CREATE TEMP TABLE seeds AS "
		  "SELECT a.source child,b.source donor,a.path,a.sha,a.blob,"
		  "min(b.rev) example,count(*) matches FROM rev a JOIN rev b "
		  "ON b.path=a.path AND b.blob=a.blob AND b.source<>a.source "
		  "WHERE a.rev='1.1' GROUP BY a.source,b.source,a.path;"
		"COMMIT;");
	overlap_report(db, "overlaps.tsv",
		"child\tdonor\tequal_numbered\tdifferent_numbered\tunavailable_numbered"
		"\tmatched_initial_paths\tlive_initial_paths",
		"WITH shared AS (SELECT a.source child,b.source donor,"
		  "sum(a.blob=b.blob) same,sum(a.blob<>b.blob) diff,"
		  "sum(a.blob IS NULL OR b.blob IS NULL) unavailable "
		  "FROM rev a JOIN rev b ON b.path=a.path AND b.rev=a.rev "
		  "AND b.source<>a.source GROUP BY a.source,b.source),"
		"matched AS (SELECT child,donor,count(*) n FROM seeds GROUP BY child,donor),"
		"initials AS (SELECT source,count(*) n FROM rev WHERE rev='1.1' "
		  "AND blob IS NOT NULL GROUP BY source) "
		"SELECT c.name,d.name,coalesce(s.same,0),coalesce(s.diff,0),"
		  "coalesce(s.unavailable,0),coalesce(m.n,0),coalesce(i.n,0) "
		  "FROM sources c CROSS JOIN sources d "
		  "LEFT JOIN shared s ON s.child=c.name AND s.donor=d.name "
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
