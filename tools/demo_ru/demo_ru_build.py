# The 1997 demo in Russian: DEMO\DATA\TEXT\RUSSIAN\{DIALOG,GAME}\*.MSG built from the demo's English texts.
# A line the full game also has (the same words, or nearly) takes the full game's Russian line; the others come
# from demo_ru_manual.txt ("FILE|number|Russian", FILE like DIALOG\LEX.MSG), written by hand.
# Usage: demo_ru_build.py dump          -- writes demo_ru_todo.txt: the lines still without Russian
#        demo_ru_build.py write <game>  -- writes the Russian files into <game>\DEMO\DATA\TEXT\RUSSIAN
import difflib, os, re, sys
sys.path.insert(0, r'C:\Users\User\Desktop\FalloutCoop_Dev\tools')
import dat1

HERE = os.path.dirname(os.path.abspath(__file__))
if len(sys.argv) > 3:
    HERE = sys.argv[3]
DEMO_DAT = r'C:\Users\User\Desktop\FalloutTest\DEMO\FALLDEMO.DAT'
FULL = r'C:\Users\User\Desktop\FalloutTest\DATA\TEXT'
MANUAL = os.path.join(HERE, 'demo_ru_manual.txt')

def parse(text):
    out = []
    for m in re.finditer(r'\{(\d+)\}\{([^}]*)\}\{([^}]*)\}', text, re.S):
        out.append((int(m.group(1)), m.group(2), m.group(3)))
    return out

def norm(t):
    return re.sub(r'[^a-z0-9 ]', '', re.sub(r'\s+', ' ', t).strip().lower())

demo = open(DEMO_DAT, 'rb').read()
demo_files = {}
for path, attr, offset, size, packed in dat1.entries(demo):
    if path.startswith('TEXT\\') and path.endswith('.MSG'):
        raw = demo[offset:offset + (packed if attr == 0x40 else size)]
        body = dat1.lzss(raw, size) if attr == 0x40 else raw
        demo_files[path[5:]] = parse(body.decode('latin-1'))

pairs = {}
by_file = {}
for kind in ('DIALOG', 'GAME'):
    for name in os.listdir(os.path.join(FULL, 'ENGLISH', kind)):
        en_path = os.path.join(FULL, 'ENGLISH', kind, name)
        ru_path = os.path.join(FULL, 'RUSSIAN', kind, name)
        if not os.path.exists(ru_path):
            continue
        en = parse(open(en_path, encoding='latin-1').read())
        ru = {n: t for n, _, t in parse(open(ru_path, encoding='cp1251').read())}
        for number, _, text in en:
            if number in ru and norm(text):
                pairs.setdefault(norm(text), ru[number])
                by_file.setdefault(kind + '\\' + name.upper(), []).append((norm(text), ru[number]))

manual = {}
if os.path.exists(MANUAL):
    for line in open(MANUAL, encoding='utf-8'):
        line = line.rstrip('\n')
        if line.count('|') >= 2 and not line.startswith('#'):
            f, n, t = line.split('|', 2)
            manual[(f.strip().upper(), int(n))] = t

def russian_of(fname, number, text):
    key = norm(text)
    if not key:
        return text
    if (fname, number) in manual:
        return manual[(fname, number)]
    if key in pairs:
        return pairs[key]
    # Nearly the same line: in the same file of the full game first, then anywhere.
    candidates = by_file.get(fname, [])
    best = difflib.get_close_matches(key, [c[0] for c in candidates], 1, 0.86)
    if best:
        return dict(candidates)[best[0]]
    return None


def specs(text):
    # The printf placeholders in order (%s, %d...): the game's code passes values in its own order.
    return re.findall(r'%[-+ 0#]*[0-9]*(?:\.[0-9]+)?[sdcuxXif]', text)

def full_lines(kind_language, fname):
    path = os.path.join(FULL, kind_language, fname)
    if not os.path.exists(path):
        return {}
    encoding = 'cp1251' if kind_language == 'RUSSIAN' else 'latin-1'
    return {n: (snd, t) for n, snd, t in parse(open(path, encoding=encoding).read())}

mismatched = []
todo = []
for fname, lines in sorted(demo_files.items()):
    for number, sound, text in lines:
        if russian_of(fname, number, text) is None:
            todo.append('%s|%d|%s' % (fname, number, re.sub(r'\s+', ' ', text).strip()))

if sys.argv[1] == 'dump':
    open(os.path.join(HERE, 'demo_ru_todo.txt'), 'w', encoding='utf-8').write('\n'.join(todo) + '\n')
    print(len(todo), 'lines to translate,', sum(len(t) for t in todo), 'chars')
elif sys.argv[1] == 'write':
    out_root = os.path.join(sys.argv[2], 'DEMO', 'DATA', 'TEXT', 'RUSSIAN')
    left = 0
    for fname, lines in demo_files.items():
        path = os.path.join(out_root, fname)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        rows = []
        full_en = full_lines('ENGLISH', fname) if fname.startswith('GAME' + chr(92)) else {}
        full_ru = full_lines('RUSSIAN', fname) if fname.startswith('GAME' + chr(92)) else {}
        for number, sound, text in lines:
            # The game's code fills the line in: when the demo's placeholders differ from the full game's
            # (COMBAT.MSG 513: "%s %s hit for %d" against "%s were hit for %d" -- a crash in every fight),
            # the full game's line it is.
            if number in full_en and specs(full_en[number][1]) != specs(text):
                mismatched.append('%s %d' % (fname, number))
                if number in full_ru:
                    rows.append('{%d}{%s}{%s}' % (number, full_ru[number][0], full_ru[number][1].replace('ё', 'е')))
                    continue
            ru = russian_of(fname, number, text)
            if ru is None:
                ru = text
                left += 1
            # No "yo" in the game's letters.
            ru = ru.replace('ё', 'е').replace('Ё', 'Е')
            rows.append('{%d}{%s}{%s}' % (number, sound, ru))
        # Lines only the translation has (the demo's own file lost them to a missing bracket).
        have = set(n for n, _, _ in lines)
        for (mf, mn), mt in sorted(manual.items()):
            if mf == fname and mn not in have:
                rows.append('{%d}{}{%s}' % (mn, mt.replace('ё', 'е')))
                have.add(mn)
        # The game's own lines the demo's files lack (the engine asks for some, e.g. PROTO.MSG 493 when
        # looking at a thing with no description -- that crashed): taken from the full game.
        if fname.startswith('GAME' + chr(92)):
            full_ru = os.path.join(FULL, 'RUSSIAN', fname)
            if os.path.exists(full_ru):
                for number, sound, text in parse(open(full_ru, encoding='cp1251').read()):
                    if number not in have:
                        rows.append('{%d}{%s}{%s}' % (number, sound, text.replace('ё', 'е')))
        open(path, 'w', encoding='cp1251', errors='replace', newline='\r\n').write('\n'.join(rows) + '\n')
        # And the English demo the same way (loose files in DEMO\DATA win over the demo's archive).
        if fname.startswith('GAME' + chr(92)):
            full_en = os.path.join(FULL, 'ENGLISH', fname)
            if os.path.exists(full_en):
                full_en_lines = full_lines('ENGLISH', fname)
                en_rows = []
                for n, snd, t in lines:
                    if n in full_en_lines and specs(full_en_lines[n][1]) != specs(t):
                        snd, t = full_en_lines[n]
                    en_rows.append('{%d}{%s}{%s}' % (n, snd, t))
                demo_have = set(n for n, _, _ in lines)
                for number, sound, text in parse(open(full_en, encoding='latin-1').read()):
                    if number not in demo_have:
                        en_rows.append('{%d}{%s}{%s}' % (number, sound, text))
                en_path = os.path.join(sys.argv[2], 'DEMO', 'DATA', 'TEXT', 'ENGLISH', fname)
                os.makedirs(os.path.dirname(en_path), exist_ok=True)
                open(en_path, 'w', encoding='latin-1', errors='replace', newline='\r\n').write('\n'.join(en_rows) + '\n')
        continue
        open(path, 'w', encoding='cp1251', errors='replace', newline='\r\n').write('\n'.join(rows) + '\n')
    print('written to', out_root, '- lines still English:', left)
    print('lines with other placeholders, the full game\'s used:', ', '.join(mismatched))
