# Read the archive/path list, path aliases, Git marks, exporter revision map,
# then the GNU rlog -h stream. Write mapped revisions on stdout and the
# independent per-file symbols to fd 3.
BEGIN {
	FS = OFS = "\t"
	print "path", "rev", "commit"
	print "path", "symbol", "target" > "/dev/fd/3"
}

function fail(message) {
	print "import-rcs: " message > "/dev/stderr"
	bad = 1
	exit 1
}

FILENAME == ARGV[1] { paths[$1] = $2; source[$2] = 1; next }
FILENAME == ARGV[2] { original[$1] = $2; next }
FILENAME == ARGV[3] { split($0, pair, " "); marks[pair[1]] = pair[2]; next }

FILENAME == ARGV[4] {
	# Names can contain spaces. Only the last two fields have fixed syntax.
	if (!match($0, / [0-9]+(\.[0-9]+)+ :[0-9]+$/)) fail("malformed revision mapping: " $0)
	path = substr($0, 1, RSTART-1)
	split(substr($0, RSTART+1), pair, " ")
	if (path in original) path = original[path]
	if (!(path in source)) fail("unexpected mapped path: " path)
	rev = pair[1]
	oid = marks[pair[2]]
	if (oid !~ /^[0-9a-f]+$/ || (length(oid) != 40 && length(oid) != 64))
		fail("missing mark: " $0)
	if (!seen[path,rev]++) count[path]++
	print path, rev, oid
	next
}

/^RCS file: / {
	if (archive != "") fail("incomplete rlog header: " archive)
	archive = substr($0, 11)
	if (!(archive in paths)) fail("unexpected rlog header: " archive)
	next
}

$0 == "symbolic names:" {
	if (archive == "" || section) fail("unexpected symbolic names section: " archive)
	section = 1
	next
}

section == 1 {
	if ($0 ~ /^keyword substitution: /) {
		section = 2
		next
	}
	if ($0 !~ /^\t[^[:space:]:]+: [0-9]+(\.[0-9]+)*$/)
		fail("malformed symbolic name in " archive ": " $0)
	split(substr($0, 2), pair, ": ")
	print paths[archive], pair[1], pair[2] > "/dev/fd/3"
	next
}

/^total revisions: [0-9]+$/ {
	if (section != 2) fail("missing symbolic names section: " archive)
	total = substr($0, 18) + 0
	mapped = count[paths[archive]] + 0
	if (mapped != total)
		printf "import-rcs: %s: mapped %d of %d RCS revisions; review dead, omitted or synthetic revisions\n", archive, mapped, total > "/dev/stderr"
	delete paths[archive]
	archive = ""
	section = 0
}

END {
	if (bad) exit 1
	for (archive in paths) fail("missing or incomplete rlog header: " archive)
}
