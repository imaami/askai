/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE

#include <err.h>
#include <errno.h>
#include <search.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define SOURCE_PREFIX "refs/rcs/source/"
#define LINKS_HEADER "child_source\tchild_commit\tparent_source\tparent_commit"
#define ATTESTATIONS_HEADER LINKS_HEADER "\tmode\tevidence"

struct tip {
	char oid[65];
};

struct source {
	char *name;
	struct tip *tips;
	size_t ntips, captips;
};

struct commit {
	char id[65], tree[65], recovered[65];
	char *parent_list;
	struct commit **parents, *link;
	struct commit **children;
	size_t nparents, nchildren, capchildren, pending, memberships;
	bool has_head;
};

struct ref {
	char *name;
	struct source *source;
	char oid[65];
};

struct member {
	struct commit *commit;
	struct source *source;
};

struct decision {
	struct commit *child, *parent;
	struct source *child_source, *parent_source;
	char *evidence;
};

static const char *repository;
static void *by_id;
static struct commit **commits;
static struct source **sources;
static struct ref *heads;
static struct member *members;
static struct decision *decisions;
static size_t ncommits, nsources, nheads, nmembers, ndecisions;
static size_t capcommits, capsources, capheads, capmembers, capdecisions;

static void *stitch_grow(void *ptr, size_t *cap, size_t element)
{
	if (*cap > SIZE_MAX / 2)
		errx(1, "array too large");
	*cap = *cap ? *cap * 2 : 16;
	ptr = reallocarray(ptr, *cap, element);
	if (!ptr)
		err(1, "reallocarray");
	return ptr;
}

#define APPEND(array, count, capacity, value) do {                     \
        if ((count) == (capacity))                                     \
                (array) = stitch_grow((array), &(capacity), sizeof *(array)); \
        (array)[(count)++] = (value);                                  \
} while (0)

static void *stitch_alloc(size_t n, size_t element)
{
	void *p = calloc(n ? n : 1, element);
	if (!p)
		err(1, "calloc");
	return p;
}

static char *stitch_copy(const char *s)
{
	char *p = strdup(s);
	if (!p)
		err(1, "strdup");
	return p;
}

static FILE *stitch_tmp(void)
{
	FILE *f = tmpfile();
	if (!f)
		err(1, "tmpfile");
	return f;
}

static void stitch_close(FILE *f)
{
	if (fclose(f) == EOF)
		err(1, "fclose");
}

static void stitch_rewind(FILE *f)
{
	if (ferror(f) || fseeko(f, 0, SEEK_SET))
		err(1, "temporary stream");
}

/* Give git an argv and seekable streams. Large histories do not depend on
 * shell quoting, ARG_MAX, or draining two full pipes in the right order. */
static int stitch_git(FILE *in, FILE *out, const char *const args[])
{
	const char *argv[20] = { "git", "--git-dir", repository };
	size_t n = 3;
	while (*args) {
		if (n == sizeof argv / sizeof *argv - 1)
			errx(1, "too many git arguments");
		argv[n++] = *args++;
	}
	if (in)
		stitch_rewind(in);
	pid_t pid = fork();
	if (pid < 0)
		err(1, "fork");
	if (!pid) {
		if ((in && dup2(fileno(in), STDIN_FILENO) < 0)
		    || (out && dup2(fileno(out), STDOUT_FILENO) < 0))
			_exit(126);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	int status;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			err(1, "waitpid");
	if (!WIFEXITED(status))
		errx(1, "git %s terminated abnormally", argv[3]);
	if (out)
		stitch_rewind(out);
	return WEXITSTATUS(status);
}

#define GIT(in, out, ...) stitch_command(in, out, (const char *const[]){ __VA_ARGS__, NULL })

static void stitch_command(FILE *in, FILE *out, const char *const argv[])
{
	int status = stitch_git(in, out, argv);
	if (status)
		errx(1, "git %s failed with exit status %d", argv[0], status);
}

static bool stitch_oid(const char *s)
{
	size_t len = strspn(s, "0123456789abcdef");
	return (len == 40 || len == 64) && !s[len];
}

static int stitch_compare(const void *a, const void *b)
{
	const struct commit *left = a, *right = b;
	return strcmp(left->id, right->id);
}

static struct commit *stitch_lookup(const char *id)
{
	struct commit key;
	if (!stitch_oid(id))
		errx(1, "invalid full lowercase object ID: %s", id);
	strcpy(key.id, id);
	struct commit **found = tfind(&key, &by_id, stitch_compare);
	return found ? *found : NULL;
}

static struct source *stitch_source(const char *name)
{
	for (size_t i = 0; i < nsources; i++)
		if (!strcmp(sources[i]->name, name))
			return sources[i];
	return NULL;
}

static void stitch_fields(char *line, char **v, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		v[i] = strsep(&line, "\t");
		if (!v[i])
			errx(1, "too few TSV fields");
	}
	if (line)
		errx(1, "too many TSV fields");
}

static bool stitch_line(FILE *file, char **line, size_t *capacity)
{
	ssize_t n = getline(line, capacity, file);
	if (n < 0) {
		if (!feof(file) || ferror(file))
			err(1, "getline");
		return false;
	}
	if (memchr(*line, 0, n))
		errx(1, "unexpected NUL in text");
	if ((*line)[n - 1] == '\n')
		(*line)[n - 1] = 0;
	return true;
}

static void stitch_refs(void)
{
	FILE *f = stitch_tmp();
	GIT(NULL, f, "for-each-ref", "--format=%(refname)%09%(objectname)", SOURCE_PREFIX);
	char *line = NULL;
	size_t cap = 0;
	while (stitch_line(f, &line, &cap)) {
		char *field[2];
		stitch_fields(line, field, 2);
		if (strncmp(field[0], SOURCE_PREFIX, sizeof SOURCE_PREFIX - 1)
		    || !stitch_oid(field[1]))
			errx(1, "invalid source ref record");
		char *kind = field[0] + sizeof SOURCE_PREFIX - 1;
		char *name = strsep(&kind, "/");
		if (!kind || !*name)
			errx(1, "invalid source ref: %s", name);
		char *branch = kind;
		kind = strsep(&branch, "/");
		bool head = !strcmp(kind, "heads");
		if (!branch || !*branch || (!head && strcmp(kind, "tags")))
			errx(1, "unexpected ref under %s%s", SOURCE_PREFIX, name);
		struct source *s = stitch_source(name);
		if (!s) {
			s = stitch_alloc(1, sizeof *s);
			s->name = stitch_copy(name);
			APPEND(sources, nsources, capsources, s);
		}
		struct tip tip;
		strcpy(tip.oid, field[1]);
		APPEND(s->tips, s->ntips, s->captips, tip);
		if (head) {
			struct ref ref = { .source = s, .name = stitch_copy(branch) };
			strcpy(ref.oid, field[1]);
			APPEND(heads, nheads, capheads, ref);
		}
	}
	free(line);
	stitch_close(f);
	if (!nheads)
		errx(1, "no source branch refs under %s", SOURCE_PREFIX);
}

static void stitch_load(struct source *s)
{
	FILE *tips = stitch_tmp(), *f = stitch_tmp();
	for (size_t i = 0; i < s->ntips; i++)
		if (fprintf(tips, "%s\n", s->tips[i].oid) < 0)
			err(1, "write source tips");
	free(s->tips);
	s->tips = NULL;
	GIT(tips, f, "log", "--no-decorate", "--no-show-signature", "--no-notes",
	    "--no-color", "--format=tformat:%H%x09%T%x09%P", "--stdin");
	stitch_close(tips);
	char *line = NULL;
	size_t cap = 0;
	while (stitch_line(f, &line, &cap)) {
		char *field[3];
		stitch_fields(line, field, 3);
		struct commit *c = stitch_lookup(field[0]);
		if (!c) {
			if (!stitch_oid(field[1]))
				errx(1, "invalid tree ID: %s", field[1]);
			c = stitch_alloc(1, sizeof *c);
			strcpy(c->id, field[0]);
			strcpy(c->tree, field[1]);
			c->parent_list = stitch_copy(field[2]);
			if (!tsearch(c, &by_id, stitch_compare))
				err(1, "tsearch");
			APPEND(commits, ncommits, capcommits, c);
		}
		struct member m = { .commit = c, .source = s };
		APPEND(members, nmembers, capmembers, m);
		c->memberships++;
	}
	free(line);
	stitch_close(f);
}

static void stitch_parents(void)
{
	for (size_t i = 0; i < ncommits; i++) {
		struct commit *c = commits[i];
		size_t cap = 0;
		char *cursor = c->parent_list;
		while (*cursor) {
			char *word = strsep(&cursor, " ");
			struct commit *p = stitch_lookup(word);
			if (!p)
				errx(1, "missing parent %s", word);
			APPEND(c->parents, c->nparents, cap, p);
			if (!cursor)
				break;
		}
		free(c->parent_list);
		c->parent_list = NULL;
	}
}

static int stitch_member_cmp(const void *a, const void *b)
{
	const struct member *x = a, *y = b;
	int cmp = strcmp(x->commit->tree, y->commit->tree);
	if (!cmp)
		cmp = strcmp(x->commit->id, y->commit->id);
	return cmp ? cmp : strcmp(x->source->name, y->source->name);
}

static void stitch_candidates(FILE *f)
{
	qsort(members, nmembers, sizeof *members, stitch_member_cmp);
	fputs("tree\tsource\tcommit\n", f);
	for (size_t i = 0; i < nmembers;) {
		size_t end = i + 1;
		bool different_commit = false, different_source = false;
		for (; end < nmembers && !strcmp(members[i].commit->tree,
		                                 members[end].commit->tree); end++) {
			different_commit |= members[i].commit != members[end].commit;
			different_source |= members[i].source != members[end].source;
		}
		if (different_commit && different_source)
			for (size_t j = i; j < end; j++)
				fprintf(f, "%s\t%s\t%s\n", members[j].commit->tree,
				        members[j].source->name, members[j].commit->id);
		i = end;
	}
	if (ferror(f))
		err(1, "write candidates");
}

static bool stitch_has(struct source *s, struct commit *c)
{
	if (!s || !c)
		return false;
	struct member m = { .source = s, .commit = c };
	return bsearch(&m, members, nmembers, sizeof m, stitch_member_cmp) != NULL;
}

/* Reachability from branch refs distinguishes graftable children from
 * tag-only historical anchors that can still serve as evidence or donors. */
static void stitch_mark_heads(void)
{
	struct commit **stack = stitch_alloc(ncommits, sizeof *stack);
	size_t n = 0;
	for (size_t i = 0; i < nheads; i++) {
		struct commit *c = stitch_lookup(heads[i].oid);
		if (!c)
			errx(1, "source head does not point to commit: %s", heads[i].name);
		if (!c->has_head) {
			c->has_head = true;
			stack[n++] = c;
		}
	}
	while (n) {
		struct commit *c = stack[--n];
		for (size_t j = 0; j < c->nparents; j++) {
			struct commit *p = c->parents[j];
			if (!p->has_head) {
				p->has_head = true;
				stack[n++] = p;
			}
		}
	}
	free(stack);
}

static void stitch_links(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f)
		err(1, "%s", path);
	char *line = NULL;
	size_t cap = 0, row = 0;
	while (stitch_line(f, &line, &cap)) {
		row++;
		if (!*line || (row == 1 && (!strcmp(line, LINKS_HEADER)
		                            || !strcmp(line, ATTESTATIONS_HEADER))))
			continue;
		char *v[4], *rest = line;
		for (size_t i = 0; i < 4; i++) {
			v[i] = strsep(&rest, "\t");
			if (!v[i])
				errx(1, "%s:%zu: incomplete link", path, row);
		}
		if (rest) {
			char *mode = strsep(&rest, "\t");
			if (strcmp(mode, "complete-snapshot") || !rest
			    || !rest[strspn(rest, " ")] || strpbrk(rest, "\t\r\v\f"))
				errx(1, "%s:%zu: expected complete-snapshot and a nonempty evidence field",
				     path, row);
		}
		struct decision d = {
			.child_source = stitch_source(v[0]), .child = stitch_lookup(v[1]),
			.parent_source = stitch_source(v[2]), .parent = stitch_lookup(v[3]),
			.evidence = rest ? stitch_copy(rest) : NULL
		};
		if (!stitch_has(d.child_source, d.child) || !stitch_has(d.parent_source, d.parent))
			errx(1, "%s:%zu: commit absent from named source", path, row);
		if (d.child_source == d.parent_source || d.child == d.parent
		    || d.child->memberships != 1 || d.child->link
		    || d.child->nparents > 1 || !d.child->has_head)
			errx(1, "%s:%zu: ambiguous, duplicate, or unsupported child", path, row);
		if (!d.evidence && strcmp(d.child->tree, d.parent->tree))
			errx(1, "%s:%zu: source trees differ", path, row);
		/* A redundant graft would throw away recorded intervening history. */
		int status = stitch_git(NULL, NULL, (const char *const[]){
			"merge-base", "--is-ancestor", d.parent->id, d.child->id, NULL
		});
		if (status != 1)
			errx(1, "%s:%zu: donor is an existing ancestor or lookup failed", path, row);
		d.child->link = d.parent;
		APPEND(decisions, ndecisions, capdecisions, d);
	}
	free(line);
	stitch_close(f);
}

static struct commit **stitch_order(void)
{
	struct commit **order = stitch_alloc(ncommits, sizeof *order);
	size_t n = 0;
	for (size_t i = 0; i < ncommits; i++) {
		struct commit *c = commits[i];
		if (c->link) {
			if (!c->nparents)
				c->parents = stitch_alloc(1, sizeof *c->parents);
			c->parents[0] = c->link;
			c->nparents = 1;
		}
		c->pending = c->nparents;
		for (size_t j = 0; j < c->nparents; j++) {
			struct commit *p = c->parents[j];
			APPEND(p->children, p->nchildren, p->capchildren, c);
		}
		if (!c->pending)
			order[n++] = c;
	}
	for (size_t i = 0; i < n; i++) {
		struct commit *c = order[i];
		for (size_t j = 0; j < c->nchildren; j++) {
			struct commit *child = c->children[j];
			if (!--child->pending)
				order[n++] = child;
		}
	}
	if (n != ncommits)
		errx(1, "approved attachments would create a cycle");
	for (size_t i = 0; i < ncommits; i++)
		commits[i]->has_head = false;
	stitch_mark_heads();
	for (size_t i = 0; i < ndecisions; i++)
		if (!decisions[i].child->has_head)
			errx(1, "approved baseline %s would disappear from recovered branches",
			     decisions[i].child->id);
	return order;
}

static void stitch_write(FILE *f, const void *bytes, size_t n)
{
	if (fwrite(bytes, 1, n, f) != n)
		err(1, "write");
}

/* Replace only the parent header block. Preserve author, committer, dates,
 * encodings and binary message bytes exactly. Never retain stale signatures. */
static void stitch_rehash(struct commit *c, const char *raw, size_t length)
{
	const char *end = raw + length;
	const char *nl = memchr(raw, '\n', length);
	if (!nl || nl - raw != (ptrdiff_t)(5 + strlen(c->tree)) ||
	    memcmp(raw, "tree ", 5) || memcmp(raw + 5, c->tree, nl - raw - 5))
		errx(1, "malformed tree in %s", c->id);
	const char *rest = nl + 1;
	while (end - rest >= 7 && !memcmp(rest, "parent ", 7)) {
		const char *next = memchr(rest, '\n', end - rest);
		if (!next)
			errx(1, "malformed parents in %s", c->id);
		rest = next + 1;
	}
	for (const char *header = rest; header < end && *header != '\n';) {
		const char *next = memchr(header, '\n', end - header);
		if (!next)
			errx(1, "malformed headers in %s", c->id);
		if ((next - header >= 6 && !memcmp(header, "gpgsig", 6))
		    || (next - header >= 9 && !memcmp(header, "mergetag ", 9)))
			errx(1, "cannot retain signatures while reparenting %s", c->id);
		header = next + 1;
	}
	FILE *input = stitch_tmp(), *out = stitch_tmp();
	stitch_write(input, raw, nl + 1 - raw);
	for (size_t j = 0; j < c->nparents; j++)
		if (fprintf(input, "parent %s\n", c->parents[j]->recovered) < 0)
			err(1, "write commit parents");
	stitch_write(input, rest, end - rest);
	GIT(input, out, "hash-object", "-t", "commit", "-w", "--stdin");
	char *line = NULL;
	size_t cap = 0;
	if (!stitch_line(out, &line, &cap) || !stitch_oid(line))
		errx(1, "missing rewritten commit ID for %s", c->id);
	strcpy(c->recovered, line);
	free(line);
	stitch_close(input);
	stitch_close(out);
}

static void stitch_rewrite(struct commit **order)
{
	FILE *ids = stitch_tmp();
	for (size_t i = 0; i < ncommits; i++) {
		struct commit *c = order[i];
		bool changed = c->link != NULL;
		for (size_t j = 0; j < c->nparents; j++)
			changed |= !c->parents[j]->recovered[0];
		if (changed) {
			if (fprintf(ids, "%s\n", c->id) < 0)
				err(1, "write object list");
		} else {
			strcpy(c->recovered, c->id);
		}
	}
	if (!ndecisions) {
		stitch_close(ids);
		return;
	}
	FILE *batch = stitch_tmp();
	GIT(ids, batch, "cat-file", "--batch");
	stitch_close(ids);
	char *line = NULL;
	size_t capacity = 0;
	for (size_t i = 0; i < ncommits; i++) {
		struct commit *c = order[i];
		if (c->recovered[0])
			continue;
		if (!stitch_line(batch, &line, &capacity))
			errx(1, "missing object %s", c->id);
		char *fields = line;
		char *id = strsep(&fields, " "), *type = strsep(&fields, " ");
		if (!type || !fields || strcmp(id, c->id) || strcmp(type, "commit")
		    || !*fields || fields[strspn(fields, "0123456789")])
			errx(1, "malformed batch response for %s", c->id);
		errno = 0;
		unsigned long long len = strtoull(fields, NULL, 10);
		if (errno || len > PTRDIFF_MAX)
			errx(1, "object too large: %s", c->id);
		char *raw = stitch_alloc(len, 1);
		if (fread(raw, 1, len, batch) != len || getc(batch) != '\n')
			errx(1, "truncated object %s", c->id);
		stitch_rehash(c, raw, len);
		free(raw);
	}
	free(line);
	stitch_close(batch);
}

static void stitch_publish(void)
{
	FILE *commands = stitch_tmp();
	for (size_t i = 0; i < nheads; i++) {
		const struct ref *r = &heads[i];
		struct commit *c = stitch_lookup(r->oid);
		if (fprintf(commands, "verify %s%s/heads/%s %s\n"
		                      "create refs/heads/recovered/%s/%s %s\n",
		            SOURCE_PREFIX, r->source->name, r->name, r->oid,
		            r->source->name, r->name, c->recovered) < 0)
			err(1, "write ref transaction");
	}
	GIT(commands, NULL, "update-ref", "--stdin");
	stitch_close(commands);
}

static FILE *stitch_report(const char *dir, const char *name, char **tmp, char **dst)
{
	if (asprintf(dst, "%s/%s.tsv", dir, name) < 0 || asprintf(tmp, "%s.XXXXXX", *dst) < 0)
		err(1, "asprintf");
	int fd = mkstemp(*tmp);
	if (fd < 0)
		err(1, "%s", *tmp);
	FILE *file = fdopen(fd, "w");
	if (!file)
		err(1, "fdopen");
	return file;
}

int main(int argc, char **argv)
{
	if (argc != 3 && argc != 4)
		errx(2, "usage: %s BARE_REPO REPORT_DIR [LINKS_TSV]", argv[0]);
	repository = argv[1];
	if (setenv("GIT_NO_REPLACE_OBJECTS", "1", 1))
		err(1, "setenv");
	stitch_refs();
	for (size_t i = 0; i < nsources; i++)
		stitch_load(sources[i]);
	stitch_parents();
	stitch_mark_heads();
	char *ctmp, *cdst, *dtmp, *ddst;
	FILE *cf = stitch_report(argv[2], "candidates", &ctmp, &cdst);
	stitch_candidates(cf);
	stitch_close(cf);
	if (argc == 4)
		stitch_links(argv[3]);
	struct commit **order = stitch_order();
	stitch_rewrite(order);
	char *atmp, *adst;
	FILE *af = stitch_report(argv[2], "attestations", &atmp, &adst);
	FILE *df = stitch_report(argv[2], "decisions", &dtmp, &ddst);
	if (fputs(ATTESTATIONS_HEADER "\n", af) == EOF)
		err(1, "write attestations");
	if (fputs(LINKS_HEADER "\trecovered_commit\n", df) == EOF)
		err(1, "write decisions");
	for (size_t i = 0; i < ndecisions; i++) {
		const struct decision *d = &decisions[i];
		if (fprintf(df, "%s\t%s\t%s\t%s\t%s\n", d->child_source->name, d->child->id,
		            d->parent_source->name, d->parent->id, d->child->recovered) < 0)
			err(1, "write decisions");
		if (d->evidence && fprintf(af, "%s\t%s\t%s\t%s\tcomplete-snapshot\t%s\n",
		                           d->child_source->name, d->child->id,
		                           d->parent_source->name, d->parent->id, d->evidence) < 0)
			err(1, "write attestations");
	}
	stitch_close(af);
	stitch_close(df);
	stitch_publish();
	if (rename(ctmp, cdst) || rename(dtmp, ddst) || rename(atmp, adst))
		err(1, "publish reports");
	return 0;
}
