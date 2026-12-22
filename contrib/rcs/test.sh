#!/usr/bin/env bash
# End-to-end check using GNU RCS, cvs-fast-export and Git.
set -eE -o pipefail
trap 'echo "test failed on line $LINENO" >&2' ERR

here=$(dirname -- "$(realpath -e -- "$0")")
source "$here/environment.sh"
importer=$here/rcs-to-git
work=$(mktemp -d)
work=$(rcs_path -e "$work")
trap 'rm -rf -- "$work"' EXIT
cd -- "$work"

checkin() (
	cd -- "$1"
	printf '%s\n' "$5" > "$2"
	ci -q -l -wdev "-d$3/01/01 12:00:00" "-m$4" -t-fixture "$2"
)

mkdir -p 'main copy'/src/RCS 'main copy'/RCS freeze/src/RCS freeze/RCS
checkin 'main copy' src/value 2000 'Start project' initial
checkin 'main copy' config 2000 'Start project' 'mode=fixed'
checkin 'main copy' src/value 2001 'Prepare release' common
cp -a -- 'main copy' backup
cp -a -- backup fork
checkin 'main copy' src/value 2002 'Freeze release' release
checkin 'main copy' src/value 2003 'Develop main' main
checkin fork src/value 2002 'Develop fork' fork
checkin freeze src/value 2004 'Start from frozen release' release
checkin freeze config 2005 'Complete frozen baseline' 'mode=fixed'
checkin freeze src/value 2006 'Fix frozen release' maintenance
for source in 'main copy' fork; do
	rcs -q -nRELEASE:1.3 "$source/src/RCS/value,v"
	rcs -q -nRELEASE:1.1 "$source/RCS/config,v"
done

sources=("main=$PWD/main copy" "backup=$PWD/backup" "fork=$PWD/fork" "freeze=$PWD/freeze")
archive_hashes() { find . -type f -name '*,v' -print0 | sort -z | xargs -0 sha256sum; }
archive_hashes > masters.before

repo=$PWD/unattended.git
g() { git -C "$repo" "$@"; }
raw() { g rev-parse "refs/rcs/source/$1/heads/master"; }
recovered() { g rev-parse "refs/heads/recovered/$1/master"; }

# The invoking Git checkout and scratch directory must not leak into the import.
GIT_DIR="$work/no-such-repo" GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=core.bare \
	GIT_CONFIG_VALUE_0=false TMPDIR=. "$importer" -v -o "$repo" "${sources[@]}"
test ! -e "$work/no-such-repo"
g fsck --strict --no-progress
main=$(raw main)
backup=$(raw backup)
fork=$(raw fork)
freeze=$(raw freeze)
for source in main backup fork freeze; do
	test "$(raw "$source")" = "$(recovered "$source")"
	g cat-file -e "rcs-evidence:revisions/$source.tsv"
done
for report in sources candidates decisions; do
	g cat-file -e "rcs-evidence:$report.tsv"
done

# Both copies assigned revision 1.3 to different bytes after the backup.
test "$(g merge-base "$main" "$fork")" = "$backup"
test "$(g rev-parse "$main~2")" = "$backup"
test "$(g rev-parse "$fork^")" = "$backup"
compare_blob() {
	co -q -kb "-p$3" "$1/src/RCS/value,v" > expected
	g cat-file blob "$2:src/value" > actual
	cmp expected actual
}
compare_blob backup "$backup" 1.2
compare_blob 'main copy' "$main^" 1.3
compare_blob fork "$fork" 1.3
compare_blob freeze "$freeze^" 1.1
compare_blob freeze "$freeze" 1.2
check_revmap() {
	g show "rcs-evidence:revisions/$1.tsv" > revisions.tsv
	grep -Fqx -- "$(printf 'src/value\t1.3\t%s' "$2")" revisions.tsv
}
check_revmap main "$(g rev-parse "$main^")"
check_revmap fork "$fork"
for source in main fork; do
	g show "rcs-evidence:symbols/$source.tsv" > symbols.tsv
	grep -Fqx -- $'src/value\tRELEASE\t1.3' symbols.tsv
done
test "$(g rev-parse refs/tags/source/main/RELEASE^{tree})" = "$(g rev-parse "$main^^{tree}")"
test "$(g rev-parse refs/tags/source/fork/RELEASE^{tree})" = "$(g rev-parse "$fork^{tree}")"
g show rcs-evidence:overlaps.tsv > overlaps.tsv
grep -Fqx -- $'fork\tmain\t3\t1\t0\t2\t2' overlaps.tsv
g show rcs-evidence:conflicts.tsv > conflicts.tsv
conflict=$(printf 'fork\tmain\tsrc/value\t1.3\t%s\t%s\t%s\t%s' \
	"$fork" "$(g rev-parse "$fork:src/value")" \
	"$(g rev-parse "$main^")" "$(g rev-parse "$main^:src/value")")
grep -Fqx -- "$conflict" conflicts.tsv
g show rcs-evidence:initial-matches.tsv > initial.tsv
initial=$(printf 'freeze\tmain\tsrc/value\t%s\t%s\t1.3\t%s\t1' \
	"$(g rev-parse "$freeze~2")" "$(g rev-parse "$main^:src/value")" "$(g rev-parse "$main^")")
grep -Fqx -- "$initial" initial.tsv

# The freeze restarted numbering and took two check-ins to populate.
# Its first complete tree matches one older state of main.
child=$(g rev-parse "$freeze^")
parent=$(g rev-parse "$main^")
tree=$(g rev-parse "$child^{tree}")
test "$child" != "$parent"
test "$tree" = "$(g rev-parse "$parent^{tree}")"
test "$(g rev-parse "$child^^{tree}")" != "$tree"
if g merge-base "$freeze" "$main" > /dev/null; then
	echo 'unattended conversion joined the reseeded source' >&2
	exit 1
fi
g show rcs-evidence:candidates.tsv > candidates.tsv
for row in "$(printf '%s\tmain\t%s' "$tree" "$parent")" \
	   "$(printf '%s\tfreeze\t%s' "$tree" "$child")"; do
	grep -Fqx -- "$row" candidates.tsv
done

printf 'freeze\t%s\tmain\t%s\n' "$child" "$parent" > links.tsv
repo=$PWD/linked.git
"$importer" -o "$repo" -l links.tsv "${sources[@]}"
g fsck --strict --no-progress
test "$(raw main)" = "$main"
test "$(raw freeze)" = "$freeze"
linked=$(recovered freeze)
test "$linked" != "$freeze"
test "$(g rev-list --parents -1 "$linked^")" = "$(g rev-parse "$linked^") $parent"
test "$(g rev-parse "$linked^{tree}")" = "$(g rev-parse "$freeze^{tree}")"
test "$(g rev-parse "$linked^^{tree}")" = "$tree"
g merge-base --is-ancestor "$backup" "$linked"
g show rcs-evidence:decisions.tsv > decisions.tsv
grep -Fqx -- "$(printf 'freeze\t%s\tmain\t%s\t%s' "$child" "$parent" "$(g rev-parse "$linked^")")" decisions.tsv

printf 'freeze\t%s\tmain\t%s\n' "$child" "$main" > wrong.tsv
if "$importer" -o "$PWD/wrong.git" -l wrong.tsv "${sources[@]}"; then
	echo 'accepted an explicit link between different trees' >&2
	exit 1
fi
test ! -e "$PWD/wrong.git"
# A complete snapshot that already differs from its known donor may be
# attached explicitly. The evidence text survives in Git along with the diff.
header=$'child_source\tchild_commit\tparent_source\tparent_commit\tmode\tevidence'
printf '%s\n' "$header" > attested.tsv
reason='Fixture freeze manifest records the main tip and a local change to src/value.'
printf 'freeze\t%s\tmain\t%s\tcomplete-snapshot\t%s\n' "$child" "$main" "$reason" >> attested.tsv
repo=$PWD/attested.git
"$importer" -o "$repo" -l attested.tsv "${sources[@]}"
g show rcs-evidence:attestations.tsv > evidence.tsv
cmp attested.tsv evidence.tsv
attested=$(g rev-parse "$(recovered freeze)^")
test "$(g rev-parse "$attested^")" = "$main"
test "$(g rev-parse "$attested^{tree}")" = "$tree"
test "$(g diff --name-only "$main" "$attested")" = src/value
test "$(raw freeze)" = "$freeze"
# A second freeze head keeps the older splice reachable even after the
# younger splice would sever their original ancestor relationship.
git init --quiet --bare nested.git
git -C nested.git fetch --quiet --no-tags "$repo" 'refs/rcs/source/*:refs/rcs/source/*'
git -C nested.git update-ref refs/rcs/source/freeze/heads/older "$child"
mkdir nested-reports
stitch="${importer%/*}/build/stitch"
reject_links() {
	if "$stitch" nested.git nested-reports "$1"; then
		echo "accepted invalid links in $1" >&2
		exit 1
	fi
	test -z "$(git -C nested.git for-each-ref --format='%(refname)' refs/heads/recovered/)"
}
cp links.tsv nested.tsv
printf 'freeze\t%s\tfork\t%s\tcomplete-snapshot\tFixture rebase onto fork\n' "$freeze" "$fork" >> nested.tsv
reject_links nested.tsv
tac nested.tsv > reversed.tsv
reject_links reversed.tsv
cp links.tsv cycle.tsv
printf 'main\t%s\tfreeze\t%s\n' "$parent" "$child" >> cycle.tsv
reject_links cycle.tsv
# A donor can itself have recovered ancestors. This chain runs from the
# recovered main tip through the freeze tip and back to the original main base.
cp links.tsv chained.tsv
printf 'main\t%s\tfreeze\t%s\tcomplete-snapshot\tFixture rebase onto freeze\n' "$main" "$freeze" >> chained.tsv
GIT_FLUSH=0 "$stitch" nested.git nested-reports chained.tsv
test "$(git -C nested.git rev-parse refs/heads/recovered/main/master^)" = "$linked"
printf 'freeze\t%s\tmain\t%s\tcomplete-snapshot\t   \n' "$child" "$main" > empty-evidence.tsv
if "$importer" -o "$PWD/empty-evidence.git" -l empty-evidence.tsv "${sources[@]}"; then
	echo 'accepted an attestation without supporting evidence' >&2
	exit 1
fi
test ! -e "$PWD/empty-evidence.git"
archive_hashes > masters.after
cmp masters.before masters.after
# An RCS collection may independently version both spellings. The payload
# and log below look like exporter file operations and must survive intact.
mkdir -p spelling/src/RCS spelling/RCS
# Both operations belong to the same reconstructed commit. An exporter
# that deletes z after writing z/x loses the new directory contents.
checkin spelling z 1995 'Add leaf' old
(cd spelling && ci -q -f -r -wdev -sdead '-d1996/01/01 12:00:00' '-mReplace leaf' z)
mkdir -p spelling/z/RCS
checkin spelling z/x 1996 'Replace leaf' new
alias=$(printf '%s' src/.cvsignore | sha256sum)
control="D rcs-import-${alias%% *}"
checkin spelling src/.gitignore 2001 git-ignore 'literal Git ignore'
checkin spelling src/.cvsignore 2002 "$control" "$control"
repo=$PWD/spelling.git
"$importer" -v -o "$repo" "spelling=$PWD/spelling"
test "$(g show HEAD:src/.cvsignore)" = "$control"
test "$(g show HEAD:src/.gitignore)" = 'literal Git ignore'
test "$(g log -1 --format=%s HEAD)" = "$control"
replacement=$(g log --format=%H --fixed-strings --grep='Replace leaf' HEAD)
test "$(g show "$replacement^:z")" = old
test "$(g show "$replacement:z/x")" = new
# A delete of the very same path cancels a buffered write, even if the
# exporter quoted the path differently on the two commands.
printf '%s\n' 'M 100644 :1 a' 'D "\141"' '' done |
	python3 "${importer%/*}/restore-paths.py" /dev/null > ops
printf '%s\n' 'D "\141"' '' done | cmp - ops
echo 'RCS recovery integration test passed'
