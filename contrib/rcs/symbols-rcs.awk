# Inputs: archive<TAB>Git path, then GNU rlog -h output for those archives.
# The caller uses LC_ALL=C and rejects tabs and line breaks in archive paths.
# Use the importer's path map so historical names follow the same RCS/Attic
# normalization as revision records. Keep numeric targets exactly as written.
BEGIN { FS = OFS = "\t"; print "path", "symbol", "target" }

function fail(message) {
	print "import-rcs: " message > "/dev/stderr"
	bad = 1
	exit 1
}

FILENAME == ARGV[1] { paths[$1] = $2; next }

/^RCS file: / {
	if (archive != "") fail("missing symbolic names section: " archive)
	archive = substr($0, 11)
	if (!(archive in paths)) fail("unexpected rlog header: " archive)
	next
}

$0 == "symbolic names:" {
	if (archive == "" || symbols)
		fail("unexpected symbolic names section: " archive)
	symbols = 1
	next
}

symbols {
	if ($0 ~ /^keyword substitution: /) {
		delete paths[archive]
		archive = ""
		symbols = 0
		next
	}
	if ($0 !~ /^\t[^[:space:]:]+: [0-9]+(\.[0-9]+)*$/)
		fail("malformed symbolic name in " archive ": " $0)
	split(substr($0, 2), pair, ": ")
	print paths[archive], pair[1], pair[2]
}

END {
	if (bad) exit 1
	for (archive in paths) fail("missing symbolic names section: " archive)
}
