# Restore literal RCS pathnames that cvs-fast-export would otherwise rewrite.
# Read only fast-import control lines. Blob, message and tag data are opaque.
import sys


def quoted(path):
    # Git accepts C-style octal quoting for every byte, regardless of locale.
    return b'"' + b''.join(b'\\%03o' % byte for byte in path) + b'"'


def restore(aliases, stream, output):
    for line in stream:
        if line.startswith((b'M ', b'D ')):
            fields = line.rstrip(b'\n').split(b' ', 3 if line.startswith(b'M ') else 1)
            if fields[-1] in aliases:
                fields[-1] = aliases[fields[-1]]
                line = b' '.join(fields) + b'\n'
        output.write(line)
        if line.startswith(b'data '):
            size = line[5:].rstrip(b'\n')
            if not size.isdigit():
                raise ValueError('expected a byte count after data')
            remaining = int(size)
            while remaining:
                part = stream.read(min(remaining, 1024 * 1024))
                if not part:
                    raise EOFError('truncated fast-import data')
                output.write(part)
                remaining -= len(part)


with open(sys.argv[1], 'rb') as manifest:
    aliases = {name: quoted(path) for name, path in
               (line.rstrip(b'\n').split(b'\t') for line in manifest)}
restore(aliases, sys.stdin.buffer, sys.stdout.buffer)
