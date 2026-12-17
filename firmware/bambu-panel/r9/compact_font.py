"""Build the AB1 camera font from the original SDK font and staged UI."""
from fontTools import subset
from fontTools.ttLib import TTFont
from pathlib import Path
import sys

source, app, dest = map(Path, sys.argv[1:])
font = TTFont(source, recalcTimestamp=False)
available = set(font.getBestCmap())
# Keep punctuation, Latin, symbols, GB2312 level one, and every UI literal.
keep = {c for c in available if not 0x4E00 <= c <= 0x9FFF
        or chr(c).encode('gb2312', 'ignore') < b'\xd8'}
for path in app.rglob('*'):
    if path.suffix in ('.c', '.inc', '.h'):
        keep.update(map(ord, set(path.read_text(encoding='utf-8'))))
sub = subset.Subsetter()
sub.populate(unicodes=keep)
sub.subset(font)
font.save(dest)
assert available & keep <= set(TTFont(dest).getBestCmap())
print('Camera font bytes saved:', source.stat().st_size - dest.stat().st_size)
