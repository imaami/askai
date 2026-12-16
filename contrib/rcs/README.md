# Recovering a project from several RCS archives

`rcs-to-git` takes one directory per independent backup, fork or release
freeze. It imports each into a separate namespace with `cvs-fast-export`,
compares file revisions and complete Git trees, and creates a single bare
repository. For an older backup that imports as an ancestor of a newer
copy, the shared commits already have the same Git object IDs. The two
source names become useful landmarks on one history. Independently
reseeded archives can be attached at a reviewed baseline on a second run.

## Run an import

On Debian 13, install the offline dependencies and build the two C helpers.

```sh
sudo apt install --no-install-recommends build-essential pkg-config libsqlite3-dev git rcs cvs-fast-export python3
make -C contrib/rcs
make -C contrib/rcs check
```

The offline helpers build as GNU C17 and use Git plumbing and SQLite.
The driver also uses Bash, GNU core utilities, awk and Python 3. Python
streams the exporter output and orders file deletions before child writes
when a file becomes a directory in a single changeset.

On RHEL 9 the corresponding development packages are gcc, make,
pkgconf-pkg-config and sqlite-devel. GNU RCS is packaged in EPEL 9.
Check availability of `cvs-fast-export` in your enabled repositories, or
run the import on Debian and transfer the resulting Git repository. The
Askai host uses its own normal build requirements.

Pass read-only, stable copies of the archive directories. Each directory
should start at the same logical project root. Plain RCS needs no CVSROOT.
A directory such as `src/RCS/x.c,v` supplies the project path `src/x.c`.
Point the importer at the parent of `src` if that prefix belongs in Git.
Preserve the execute bits on the masters when copying them.

```sh
contrib/rcs/rcs-to-git -v -o /tmp/project-survey.git \
    trunk=/archive/current old=/archive/backup freeze=/archive/frozen

git -C /tmp/project-survey.git log --graph --oneline --decorate --branches
git -C /tmp/project-survey.git show rcs-evidence:overlaps.tsv
git -C /tmp/project-survey.git show rcs-evidence:candidates.tsv
git -C /tmp/project-survey.git show rcs-evidence:diagnostics/freeze.txt
```

The first source chooses the default checkout. The output must be a new
path outside the inputs. The command builds beside that path and publishes
the result after Git's consistency check. The source trees can stay mounted
read-only. `-v` costs one GNU RCS checkout per mapped revision. It hashes
the bytes from `co -q -kb -pREV` and compares them with the Git blob at
the mapped path and commit. This checks binary and keyword-containing files
without working-tree expansion. Exporter warnings and per-file discrepancies
in revision counts go to stderr and into the evidence tag.

## Inspect the evidence

| Ref or file inside tag `rcs-evidence` | Contents |
| --- | --- |
| `refs/heads/archive/SOURCE/BRANCH` | Original per-source Git conversion |
| `refs/heads/recovered/SOURCE/BRANCH` | History with approved parent links applied |
| `refs/tags/source/SOURCE/TAG` | Tag as interpreted by the exporter, scoped to the source |
| `sources.tsv`, `exporter-version.txt` | Source names, branch/tag/revision counts and converter version |
| `revisions/SOURCE.tsv` | Git path and RCS revision mapped to a commit in the original import |
| `symbols/SOURCE.tsv` | Original per-file RCS symbol and its numeric target, including branch symbols |
| `overlaps.tsv` | For each ordered source pair, counts of matching/conflicting same-numbered revisions and matched initial file contents |
| `conflicts.tsv` | The competing commit and blob IDs for each same-path, same-number conflict |
| `initial-matches.tsv` | For each mapped live 1.1, a same-path byte match in the donor, an example donor revision and the number of matching revisions |
| `candidates.tsv` | Groups of identical **complete Git trees** appearing in distinct commits across sources. Includes intermediate commits and tagged histories |
| `decisions.tsv`, `attestations.tsv` | Applied links, their rewritten child IDs, and any supplied complete-snapshot evidence |
| `diagnostics/SOURCE.txt` | Converter diagnostics and revision-count warnings |

`trunk:src/x.c 1.3` and `freeze:src/x.c 1.3` may contain different bytes.
`conflicts.tsv` keeps both. A byte-identical file can also turn up in
multiple check-ins or in a later revert. `initial-matches.tsv` compares
versions at any date and only at the same path. Its example revision does
not establish the donor's identity. A mixed-version checkout can match
many files without matching any single project tree.

For a freeze, look for per-file release symbols, release manifests, and
any `RCS/.rcsfreeze.log` or `.rcsfreeze.ver` in the original material.
An old expanded RCS keyword checked into a fresh master can identify a
donor revision even if the numbering restarted. For example:

```sh
co -q -kb -p1.1 /archive/frozen/src/RCS/billing.c,v | ident
```

## Attach a reviewed snapshot

In `candidates.tsv`, find a child commit containing the complete freeze
and an independently supported donor commit with the same tree ID. The
child may occur several commits after the new repository started if the
initial import took multiple check-ins. Write one tab-separated record
per approved link. Copy the **full original commit IDs** from the reports.

```sh
printf '%s\t%s\t%s\t%s\n' freeze "$child_oid" trunk "$donor_oid" > links.tsv

contrib/rcs/rcs-to-git -v -l links.tsv -o /tmp/project.git \
    trunk=/archive/current old=/archive/backup freeze=/archive/frozen
```

Four columns require identical Git trees, including paths, bytes and
file modes. When independent records establish the parent of a **complete
snapshot with known changes**, append two columns. The fifth is the
literal `complete-snapshot`. The sixth is the supporting evidence. For
example, with the IDs set from the original imports:

```sh
printf '%s\t%s\t%s\t%s\t%s\t%s\n' freeze "$child_oid" trunk "$donor_oid" \
    complete-snapshot 'Release manifest lists the donor and the two local edits' > links.tsv
```

A reviewed link makes the donor the parent of the child baseline. For a
non-root baseline this replaces the imported initialization parent on the
recovered branch. Descendant commit IDs change as a consequence. Their
trees, authors, timestamps and messages are retained. The original
initialization commits and tags remain reachable through the archive refs.
The parent must belong to the named donor. Cycles, duplicate links and
ambiguous edits of a child shared by several sources are rejected.
Only one baseline per original line of descent can be replaced. A later
cut would sever the earlier attachment, even when another branch still
reaches it. A donor can itself have recovered ancestors, and the order of
rows in the links file does not matter.

A partial directory copy may omit live files. Attesting such a directory
as complete would turn those omissions into apparent deletions.

## Askai

Build the Askai host as usual, then add these arguments to its existing
launch command:

```sh
--git /tmp/project-survey.git --rcs-history
```

An agent can call `rcs_history` with
`{"repo":"project-survey","section":"sources"}`, compare `overlaps` and
`candidates`, then look up `revisions` or `symbols` with a `source`
argument. Askai's ordinary `git` tool can diff the commits and search the
evidence tag. Large result tables can be searched with `git grep`; the
host's standard output window and capture limit apply. The MCP tool is
read-only. To apply a reviewed decision list, run the batch command with
`-l` and a fresh output path.

To transport **all** refs, including the independent evidence tag, use
`git clone --mirror` or `git bundle create /path/to/project.bundle --all`
from the output repository. For an ordinary network clone, fetch the
evidence tag explicitly with `git fetch origin tag rcs-evidence` if needed.

## What needs checking on the originals

* The input inventory selects regular files ending in `,v`. Inventory
  suffixless masters, symlinked trees, unversioned working files and
  release media separately. Tabs, CR or LF in master paths cannot be
  represented by these reports. Keep the original masters and provenance.
* RCS records a revision tree per file. Without cross-file commit IDs
  the exporter groups compatible author, log and timestamps into project
  commits. Different collections can produce different groupings of the
  same file events. Whole-tree matches, file overlap, or shared timestamps
  alone do not prove parentage.
* A tag or branch can refer to only part of the project. Compare full
  release manifests and branch trees to known distributions. In the
  integration investigation, versions 1.59, 2.5 and 2.6 all lost the name of
  a GNU RCS branch symbol. Version 1.59 dropped an unbranched file from a
  side branch that 2.5 and 2.6 retained. Both 2.x versions treated branch
  1.1.1 as a CVS vendor branch and omitted that file from its tree. The symbol inventory retains the original
  targets for inspection. Matching individual changed blobs does not verify
  the inherited files on a branch or tag.
* Git has limited mode information. The converter derives the executable
  bit from the master, so a backup that lost permissions can differ even
  when all bytes match. A missing source path gives no evidence of a
  historical deletion by itself.
* The revision map covers the file revisions the exporter mapped to
  commits. Content-no-op and dead revisions can be omitted, and some
  conversions issue diagnostics about RCS quirks. Review the source
  counts, diagnostics, original symbols and actual release payloads
  before treating a recovered branch as authoritative. In a forced check-in
  with identical bytes and a new message, 1.59 retained the event and
  2.5 dropped it. The independent count reported the discrepancy.
