# Convert cvs-fast-export file operations to Git's tree semantics. RCS can
# delete the file z in the same changeset that creates files under z/.
import codecs
import shutil
import sys
import tempfile


def quoted(path):
    return b'"' + b''.join(b'\\%03o' % byte for byte in path) + b'"'


def copy_data(header, stream, output):
    size = header[5:-1]
    if not header.startswith(b'data ') or not header.endswith(b'\n') or not size.isdigit():
        raise ValueError('expected a length-framed data record')
    output.write(header)
    remaining = int(size)
    while remaining:
        part = stream.read(min(remaining, 1024 * 1024))
        if not part:
            raise EOFError('truncated fast-import data')
        output.write(part)
        remaining -= len(part)


def restore(aliases, stream, output):
    # One changeset at a time. Deletes go straight through. A later delete
    # of the same path also cancels its pending modification.
    pending = {}
    for line in stream:
        if line.startswith((b'M ', b'D ')):
            modify = line.startswith(b'M ')
            fields = line[:-1].split(b' ', 3 if modify else 1)
            path = fields[-1]
            if path.startswith(b'"') and path.endswith(b'"'):
                path = codecs.escape_decode(path[1:-1])[0]
            if path in aliases:
                path = aliases[path]
                fields[-1] = quoted(path)
                line = b' '.join(fields) + b'\n'
            old = pending.pop(path, None)
            if old and old[1] is not None:
                old[1].close()
            if modify:
                inline = None
                if fields[2] == b'inline':
                    inline = tempfile.SpooledTemporaryFile(max_size=1024 * 1024)
                    copy_data(stream.readline(), stream, inline)
                    if stream.peek(1)[:1] == b'\n':
                        inline.write(stream.read(1))
                pending[path] = (line, inline)
            else:
                output.write(line)
            continue

        for command, inline in pending.values():
            output.write(command)
            if inline is not None:
                inline.seek(0)
                shutil.copyfileobj(inline, output)
                inline.close()
        pending.clear()
        if line.startswith(b'data '):
            copy_data(line, stream, output)
        else:
            output.write(line)
    if pending:
        raise EOFError('truncated fast-import commit')


with open(sys.argv[1], 'rb') as manifest:
    aliases = dict(line.rstrip(b'\n').split(b'\t') for line in manifest)
restore(aliases, sys.stdin.buffer, sys.stdout.buffer)
