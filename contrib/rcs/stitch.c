/* SPDX-License-Identifier: GPL-3.0-or-later */
/** Reconcile reviewed RCS baselines in a private, staged bare repository. */
#define _GNU_SOURCE

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <search.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common.h"

#define SOURCE_PREFIX "refs/rcs/source/"
#define LINKS_HEADER "child_source\tchild_commit\tparent_source\tparent_commit"
#define ATTESTATIONS_HEADER LINKS_HEADER "\tmode\tevidence"

struct commit {
	struct commit *donor;
	size_t nparents, next;
	char id[65], tree[65], recovered[65];
	bool shared, has_head, affected;
	enum { NEW, VISITING, DONE } state;
	struct commit *parents[];
};

struct head {
	struct commit *tip;
	char const *source;
	char *branch;
};

struct member {
	struct commit *commit;
	char const *source;
};

struct decision {
	struct member child, parent;
	char *evidence;
};

#define VECTOR(type) struct { type *items; size_t len, cap; }
struct history {
	void *by_id;
	VECTOR(char *) sources;
	VECTOR(struct commit *) commits;
	VECTOR(struct member) members;
	VECTOR(struct head) heads;
	VECTOR(struct decision) decisions;
};
#undef VECTOR

static void *
stitch_grow (void *ptr, size_t *cap, size_t element)
{
	if (*cap > SIZE_MAX / 2)
		errx(1, "array too large");
	*cap = *cap ? *cap * 2 : 16;
	ptr = reallocarray(ptr, *cap, element);
	if (!ptr)
		err(1, "reallocarray");
	return ptr;
}

#define APPEND(v, value) do {                                           \
        if ((v).len == (v).cap)                                         \
                (v).items = stitch_grow((v).items, &(v).cap, sizeof *(v).items); \
        (v).items[(v).len++] = (value);                                 \
} while (0)

static char *
stitch_copy (char const *s)
{
	char *p = strdup(s);
	if (!p)
		err(1, "strdup");
	return p;
}

/* Keep large streams on the same filesystem as the staged reports. */
static FILE *
stitch_scratch (char *name)
{
	int fd = mkostemp(name, O_CLOEXEC);
	if (fd < 0)
		err(1, "temporary file");
	FILE *f = fdopen(fd, "w+");
	if (!f)
		err(1, "fdopen");
	return f;
}

static FILE *
stitch_tmp (void)
{
	char name[] = ".stitch-XXXXXX";
	FILE *f = stitch_scratch(name);
	if (unlink(name))
		err(1, "unlink");
	return f;
}

static void
stitch_rewind (FILE *f)
{
	if (ferror(f) || fseeko(f, 0, SEEK_SET))
		err(1, "temporary stream");
}

/* No shell, command length limits on revision lists, or pipe deadlocks. */
static pid_t
stitch_spawn (int in, int out, char *const argv[])
{
	pid_t pid = fork();
	if (pid < 0)
		err(1, "fork");
	if (!pid) {
		if ((in >= 0 && dup2(in, STDIN_FILENO) < 0)
		    || (out >= 0 && dup2(out, STDOUT_FILENO) < 0))
			_exit(126);
		execvp(*argv, argv);
		_exit(127);
	}
	return pid;
}

static int
stitch_wait (pid_t pid)
{
	int status;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			err(1, "waitpid");
	if (!WIFEXITED(status))
		errx(1, "Git terminated abnormally");
	return WEXITSTATUS(status);
}

static void
stitch_git (FILE *in, FILE *out, char *const argv[])
{
	if (in)
		stitch_rewind(in);
	pid_t child = stitch_spawn(in ? fileno(in) : -1, out ? fileno(out) : -1, argv);
	if (stitch_wait(child))
		errx(1, "git %s failed", argv[1]);
	if (out)
		stitch_rewind(out);
}

#define GIT(in, out, ...) stitch_git(in, out, (char *const[]){ "git", __VA_ARGS__, NULL })

static int
stitch_compare (void const *a, void const *b)
{
	struct commit const *left = a, *right = b;
	return strcmp(left->id, right->id);
}

static struct commit *
stitch_lookup (struct history *h, char const *id)
{
	struct commit key;
	if (!id || !rcs_oid(id))
		errx(1, "expected a full lowercase commit ID");
	strcpy(key.id, id);
	struct commit **found = tfind(&key, &h->by_id, stitch_compare);
	return found ? *found : NULL;
}

/* Reverse topological order from Git makes every parent available at
 * first sight of a commit, even when archives share part of their history. */
static struct commit *
stitch_commit (struct history *h, char *line)
{
	char *id = strsep(&line, "\t"), *tree = strsep(&line, "\t");
	if (!line || !rcs_oid(tree))
		errx(1, "invalid commit record");
	struct commit *c = stitch_lookup(h, id);
	if (c) {
		c->shared = true;
		return c;
	}
	size_t slots = 1;  /* A root may acquire one parent. */
	for (char const *p = line; *p; ++p)
		slots += *p == ' ';
	if (slots > (SIZE_MAX - sizeof *c) / sizeof *c->parents)
		errx(1, "too many parents");
	c = calloc(1, sizeof *c + slots * sizeof *c->parents);
	if (!c)
		err(1, "calloc");
	strcpy(c->id, id);
	strcpy(c->tree, tree);
	while (line && *line) {
		struct commit *p = stitch_lookup(h, strsep(&line, " "));
		if (!p)
			errx(1, "missing parent of %s", id);
		c->parents[c->nparents++] = p;
	}
	if (!tsearch(c, &h->by_id, stitch_compare))
		err(1, "tsearch");
	APPEND(h->commits, c);
	return c;
}

static void
stitch_load (struct history *h, char const *source)
{
	char *glob;
	if (asprintf(&glob, "--glob=" SOURCE_PREFIX "%s/*", source) < 0)
		err(1, "asprintf");
	FILE *f = stitch_tmp();
	GIT(NULL, f, "log", "--no-decorate", "--no-show-signature", "--no-notes",
	    "--no-color", "--reverse", "--topo-order", "--format=tformat:%H%x09%T%x09%P", glob);
	free(glob);
	char *line = NULL;
	size_t cap = 0;
	while (rcs_line(f, &line, &cap)) {
		struct member m = { stitch_commit(h, line), source };
		APPEND(h->members, m);
	}
	free(line);
	rcs_close(f);
}

static void
stitch_refs (struct history *h)
{
	FILE *f = stitch_tmp();
	GIT(NULL, f, "for-each-ref", "--sort=refname", "--format=%(refname:strip=3)%09%(objectname)",
	    SOURCE_PREFIX);
	char *line = NULL;
	char *source = NULL;
	size_t cap = 0;
	while (rcs_line(f, &line, &cap)) {
		char *id = line;
		char *branch = strsep(&id, "\t");
		char *name = strsep(&branch, "/"), *kind = strsep(&branch, "/");
		if (!id || !branch || !*branch || !*name || (strcmp(kind, "heads") && strcmp(kind, "tags")))
			errx(1, "unexpected ref under " SOURCE_PREFIX);
		if (!source || strcmp(name, source)) {
			source = stitch_copy(name);
			APPEND(h->sources, source);
			stitch_load(h, source);
		}
		if (strcmp(kind, "heads"))
			continue;
		struct head head = { stitch_lookup(h, id), source, stitch_copy(branch) };
		if (!head.tip)
			errx(1, "missing commit for %s/%s", source, branch);
		head.tip->has_head = true;
		APPEND(h->heads, head);
	}
	free(line);
	rcs_close(f);
	if (!h->heads.len)
		errx(1, "no source branches under " SOURCE_PREFIX);
}

static int
stitch_member_cmp (void const *a, void const *b)
{
	struct member const *x = a, *y = b;
	int cmp = strcmp(x->commit->tree, y->commit->tree);
	if (!cmp)
		cmp = strcmp(x->commit->id, y->commit->id);
	return cmp ? cmp : strcmp(x->source, y->source);
}

static void
stitch_candidates (struct history const *h, FILE *f)
{
	struct member const *m = h->members.items;
	for (size_t i = 0; i < h->members.len;) {
		size_t end = i + 1;
		bool other_source = false;
		while (end < h->members.len && !strcmp(m[i].commit->tree, m[end].commit->tree)) {
			other_source |= m[i].source != m[end].source;
			++end;
		}
		/* Rows are sorted by tree, commit, then interned source. */
		if (other_source && m[i].commit != m[end - 1].commit)
			for (size_t j = i; j < end; j++)
				fprintf(f, "%s\t%s\t%s\n", m[j].commit->tree, m[j].source, m[j].commit->id);
		i = end;
	}
}

static struct member
stitch_member (struct history *h, char **fields)
{
	char *source = strsep(fields, "\t"), *id = strsep(fields, "\t");
	struct member key = { stitch_lookup(h, id), source };
	if (!key.commit)
		errx(1, "unknown commit %s", id);
	struct member *m = bsearch(&key, h->members.items, h->members.len, sizeof key, stitch_member_cmp);
	if (!m)
		errx(1, "commit %s absent from source %s", id, source);
	return *m;
}

static char *
stitch_evidence (char *rest, size_t row)
{
	if (!rest)
		return NULL;
	char const *mode = strsep(&rest, "\t");
	if (strcmp(mode, "complete-snapshot") || !rest || !rest[strspn(rest, " ")] || strpbrk(rest, "\t\r\v\f"))
		errx(1, "link %zu: expected complete-snapshot and nonempty evidence", row);
	return stitch_copy(rest);
}

static void
stitch_links (struct history *h, FILE *f)
{
	/* A tag-only commit is a valid donor, but cannot be a baseline. */
	for (size_t i = h->commits.len; i; --i) {
		struct commit *c = h->commits.items[i - 1];
		if (c->has_head)
			for (size_t j = 0; j < c->nparents; ++j)
				c->parents[j]->has_head = true;
	}
	char *line = NULL;
	size_t cap = 0, row = 0;
	while (rcs_line(f, &line, &cap)) {
		++row;
		if (!*line || (row == 1 && (!strcmp(line, LINKS_HEADER) || !strcmp(line, ATTESTATIONS_HEADER))))
			continue;
		char *rest = line;
		struct decision d = { .child = stitch_member(h, &rest) };
		d.parent = stitch_member(h, &rest);
		d.evidence = stitch_evidence(rest, row);
		struct commit *child = d.child.commit, *parent = d.parent.commit;
		if (d.child.source == d.parent.source || child->shared || child->donor
		    || child->nparents > 1 || !child->has_head)
			errx(1, "link %zu: ambiguous, duplicate, or unsupported child", row);
		if (!d.evidence && strcmp(child->tree, parent->tree))
			errx(1, "link %zu: source trees differ", row);
		/* A donor from an existing path would discard intervening commits.
		 * Only a commit present in both histories can be an ancestor. */
		if (parent->shared) {
			char *args[] = { "git", "merge-base", "--is-ancestor", parent->id, child->id, NULL };
			int status = stitch_wait(stitch_spawn(-1, -1, args));
			if (!status)
				errx(1, "link %zu: donor is already an ancestor", row);
			if (status != 1)
				errx(1, "link %zu: git merge-base failed", row);
		}
		child->donor = parent;
		APPEND(h->decisions, d);
	}
	free(line);
}

#undef APPEND

/* First propagate changes through the ORIGINAL graph. A second cut below
 * a graft would disconnect them even if another head still reached both. */
static size_t
stitch_apply (struct history *h)
{
	size_t changed = 0;
	for (size_t i = 0; i < h->commits.len; ++i) {
		struct commit *c = h->commits.items[i];
		for (size_t j = 0; j < c->nparents; ++j)
			c->affected |= c->parents[j]->affected;
		if (c->donor) {
			if (c->affected)
				errx(1, "overlapping baselines in original ancestry of %s", c->id);
			c->parents[0] = c->donor;
			c->nparents = 1;
			c->affected = true;
		}
		changed += c->affected;
	}
	return changed;
}

/* Donors may themselves require rewriting. Walk the new edges iteratively
 * so even a long linear history uses no recursion or reverse adjacency. */
static struct commit **
stitch_order (struct history const *h, size_t changed)
{
	struct commit **order = calloc(changed, sizeof *order);
	if (!order)
		err(1, "calloc");
	/* The traversal stack grows down from the end of the output array. */
	size_t end = 0, top = changed;
	for (size_t i = 0; i < h->commits.len; ++i) {
		struct commit *root = h->commits.items[i];
		if (!root->affected || root->state == DONE)
			continue;
		order[--top] = root;
		while (top < changed) {
			struct commit *c = order[top];
			c->state = VISITING;
			if (c->next == c->nparents) {
				c->state = DONE;
				++top;
				order[end++] = c;
				continue;
			}
			struct commit *p = c->parents[c->next++];
			if (p->state == VISITING)
				errx(1, "approved attachments would create a cycle");
			if (p->affected && p->state == NEW)
				order[--top] = p;
		}
	}
	return order;
}

static char const *
stitch_id (struct commit const *c)
{
	return c->affected ? c->recovered : c->id;
}

/* Copy everything after the parent block verbatim, including non-UTF-8
 * messages and unknown headers. A signature would no longer be valid. */
static void
stitch_object (struct commit *c, FILE *out, char const *raw, size_t size)
{
	size_t const width = strlen(c->tree);
	size_t const tree = sizeof("tree ") - 1 + width;
	if (size <= tree || raw[tree] != '\n' || memcmp(raw, "tree ", 5) || memcmp(raw + 5, c->tree, width))
		errx(1, "malformed tree in %s", c->id);

	size_t rest = tree + 1, at = rest;
	while (at < size && raw[at] != '\n') {
		char const *header = raw + at;
		char const *nl = memchr(header, '\n', size - at);
		if (!nl)
			errx(1, "malformed header in %s", c->id);
		size_t const n = (size_t)(nl - header);
		if ((n >= 6 && !memcmp(header, "gpgsig", 6)) || (n >= 9 && !memcmp(header, "mergetag ", 9)))
			errx(1, "cannot retain signatures while reparenting %s", c->id);
		if (at == rest && n >= 7 && !memcmp(header, "parent ", 7))
			rest += n + 1;
		at += n + 1;
	}
	if (at == size)
		errx(1, "missing header terminator in %s", c->id);
	stitch_rewind(out);
	fprintf(out, "tree %s\n", c->tree);
	for (size_t j = 0; j < c->nparents; ++j)
		fprintf(out, "parent %s\n", stitch_id(c->parents[j]));
	size_t const len = size - rest;
	if (fwrite(raw + rest, 1, len, out) != len || ferror(out) || fflush(out))
		err(1, "write commit");
	off_t length = ftello(out);
	if (length < 0 || ftruncate(fileno(out), length))
		err(1, "truncate commit");
}

static size_t
stitch_length (FILE *batch, char **line, size_t *cap, char const *oid)
{
	if (!rcs_line(batch, line, cap))
		errx(1, "missing object %s", oid);
	char *size = *line;
	char *id = strsep(&size, " "), *type = strsep(&size, " ");
	if (!size || strcmp(id, oid) || strcmp(type, "commit") || !*size || size[strspn(size, "0123456789")])
		errx(1, "malformed batch response for %s", oid);
	errno = 0;
	unsigned long long len = strtoull(size, NULL, 10);
	if (!len || errno || len > PTRDIFF_MAX)
		errx(1, "invalid commit size for %s", oid);
	return len;
}

static void
stitch_rewrite (struct commit **order, size_t count)
{
	FILE *ids = stitch_tmp(), *batch = stitch_tmp();
	for (size_t i = 0; i < count; ++i)
		fprintf(ids, "%s\n", order[i]->id);
	GIT(ids, batch, "cat-file", "--batch");
	rcs_close(ids);

	/* hash-object flushes one ID per input path. Reuse the same private
	 * file only after Git has read it and returned the new parent ID. */
	char name[] = ".commit-XXXXXX";
	FILE *object = stitch_scratch(name);
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair))
		err(1, "socketpair");
	char *args[] = { "git", "hash-object", "-t", "commit", "-w", "--no-filters", "--stdin-paths", NULL };
	if (setenv("GIT_FLUSH", "1", 1))
		err(1, "setenv");
	pid_t pid = stitch_spawn(pair[1], pair[1], args);
	close(pair[1]);
	FILE *hashes = fdopen(pair[0], "r");
	if (!hashes)
		err(1, "fdopen");

	char *line = NULL, *raw = NULL;
	size_t cap = 0, room = 0;
	for (size_t i = 0; i < count; ++i) {
		struct commit *c = order[i];
		size_t len = stitch_length(batch, &line, &cap, c->id);
		if (len > room) {
			raw = realloc(raw, len);
			if (!raw)
				err(1, "realloc");
			room = len;
		}
		if (fread(raw, 1, len, batch) != len || getc(batch) != '\n')
			errx(1, "truncated object %s", c->id);
		stitch_object(c, object, raw, len);
		if (dprintf(pair[0], "%s\n", name) < 0 || !rcs_line(hashes, &line, &cap) || !rcs_oid(line))
			errx(1, "missing rewritten commit ID for %s", c->id);
		strcpy(c->recovered, line);
	}
	free(raw);
	free(line);
	rcs_close(hashes);
	if (stitch_wait(pid))
		errx(1, "git hash-object failed");
	rcs_close(object);
	if (unlink(name))
		err(1, "unlink temporary commit");
	rcs_close(batch);
}

static void
stitch_publish (struct history const *h)
{
	FILE *commands = stitch_tmp();
	for (size_t i = 0; i < h->heads.len; ++i) {
		struct head const *r = &h->heads.items[i];
		fprintf(commands, "verify " SOURCE_PREFIX "%s/heads/%s %s\n"
		                  "create refs/heads/recovered/%s/%s %s\n",
		        r->source, r->branch, r->tip->id, r->source, r->branch, stitch_id(r->tip));
	}
	GIT(commands, NULL, "update-ref", "--stdin");
	rcs_close(commands);
}

static void
stitch_reports (struct history const *h)
{
	FILE *cf = rcs_report("candidates.tsv", "tree\tsource\tcommit");
	stitch_candidates(h, cf);
	rcs_close(cf);
	FILE *af = rcs_report("attestations.tsv", ATTESTATIONS_HEADER);
	FILE *df = rcs_report("decisions.tsv", LINKS_HEADER "\trecovered_commit");
	for (size_t i = 0; i < h->decisions.len; ++i) {
		struct decision const *d = &h->decisions.items[i];
		fprintf(df, "%s\t%s\t%s\t%s\t%s\n", d->child.source, d->child.commit->id,
		        d->parent.source, d->parent.commit->id, d->child.commit->recovered);
		if (d->evidence)
			fprintf(af, "%s\t%s\t%s\t%s\tcomplete-snapshot\t%s\n", d->child.source,
			        d->child.commit->id, d->parent.source, d->parent.commit->id, d->evidence);
	}
	rcs_close(af);
	rcs_close(df);
}

static void
stitch_fini (struct history *h)
{
	for (size_t i = 0; i < h->heads.len; ++i)
		free(h->heads.items[i].branch);
	for (size_t i = 0; i < h->sources.len; ++i)
		free(h->sources.items[i]);
	for (size_t i = 0; i < h->decisions.len; ++i)
		free(h->decisions.items[i].evidence);
	tdestroy(h->by_id, free);
	free(h->sources.items);
	free(h->heads.items);
	free(h->members.items);
	free(h->commits.items);
	free(h->decisions.items);
	*h = (struct history){ 0 };
}

int
main (int argc, char **argv)
{
	if (argc != 3 && argc != 4)
		errx(2, "usage: %s BARE_REPO REPORT_DIR [LINKS_TSV]", argv[0]);
	char *repo = realpath(argv[1], NULL);
	if (!repo || setenv("GIT_DIR", repo, 1) || setenv("GIT_NO_REPLACE_OBJECTS", "1", 1))
		err(1, "%s", argv[1]);
	free(repo);
	FILE *links = NULL;
	if (argc == 4) {
		links = fopen(argv[3], "re");
		if (!links)
			err(1, "%s", argv[3]);
	}
	if (chdir(argv[2]))
		err(1, "%s", argv[2]);
	struct history history = { 0 };
	stitch_refs(&history);
	qsort(history.members.items, history.members.len, sizeof *history.members.items, stitch_member_cmp);
	if (links) {
		stitch_links(&history, links);
		rcs_close(links);
		size_t changed = stitch_apply(&history);
		if (changed) {
			struct commit **order = stitch_order(&history, changed);
			stitch_rewrite(order, changed);
			free(order);
		}
	}
	stitch_reports(&history);
	stitch_publish(&history);
	stitch_fini(&history);
	return 0;
}
