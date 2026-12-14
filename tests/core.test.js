// Checks the pure functions of src/ui.html: the code between its "core" and "page" marker lines.
// Run: node tests/core.test.js
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('assert/strict');

const html = fs.readFileSync(path.join(__dirname, '..', 'src', 'ui.html'), 'utf8');
const from = html.indexOf('// ---------- core (pure: no DOM) ----------');
const to = html.indexOf('// ---------- page ----------');
assert.ok(from > 0 && to > from, 'marker lines not found in src/ui.html');
const ctx = vm.createContext({});
vm.runInContext(html.slice(from, to), ctx);
const get = name => vm.runInContext(name, ctx);
// Arrays made in the context aren't this realm's: compare plain copies.
const plain = v => JSON.parse(JSON.stringify(v));
const same = (actual, expected, msg) => assert.deepEqual(plain(actual), expected, msg);

let failed = 0, passed = 0;
function test(name, fn) {
  try {
    fn();
    passed++;
  } catch (e) {
    failed++;
    console.log(`FAIL ${name}\n  ${e.message.split('\n').join('\n  ')}`);
  }
}

// ---- settings ----
const cleanSettings = get('cleanSettings'), DEFAULTS = get('DEFAULTS');
test('settings: missing or broken ones are the defaults', () => {
  same(cleanSettings(null), plain(DEFAULTS));
  same(cleanSettings('x'), plain(DEFAULTS));
  same(cleanSettings({ theme: 'pink', lang: 'fr', mode: 'blocks', tab: 'x', panel: 0 }),
    { ...plain(DEFAULTS), panel: true });
  same(cleanSettings({ lang: 'constructor' }).lang, 'auto');
});
test('settings: good ones are kept', () => {
  const s = { theme: 'light', lang: 'zh-TW', mode: 'size', panel: false, tab: 'types' };
  same(cleanSettings(s), s);
});

// ---- words ----
const WORDS = get('WORDS'), LANGS = get('LANGS'), setLanguage = get('setLanguage'), tr = get('tr');
function inLang(lang, fn) {
  setLanguage(lang);
  try { fn(); } finally { setLanguage('en'); }
}
test('every language has the words English has, of the same kind', () => {
  const shape = v => typeof v === 'object' ? Object.fromEntries(Object.entries(v).map(([k, x]) => [k, shape(x)])) : typeof v;
  for (const lang of Object.keys(WORDS)) same(shape(WORDS[lang]), shape(WORDS.en), lang);
  same(Object.keys(LANGS), Object.keys(WORDS));
});
test('words with something in them', () => {
  assert.equal(tr('files', '1', 1), '1 file');
  assert.equal(tr('files', '1,234', 1234), '1,234 files');
  assert.equal(tr('smallItems', '1', 1), '1 small item');
  assert.equal(tr('driveFree', '41 GB', '512 GB'), '41 GB free of 512 GB');
  inLang('zh-TW', () => {
    assert.equal(tr('files', '1', 1), '1 個檔案');
    assert.equal(tr('driveFree', '41 GB', '512 GB'), '可用 41 GB，共 512 GB');
  });
});
test('durations', () => {
  assert.equal(tr('duration', 0), '0.0 s');
  assert.equal(tr('duration', 2345), '2.3 s');
  assert.equal(tr('duration', 9960), '10 s');
  assert.equal(tr('duration', 42400), '42 s');
  assert.equal(tr('duration', 125000), '2 min 05 s');
  inLang('zh-TW', () => assert.equal(tr('duration', 125000), '2 分 05 秒'));
});
test('an unknown language is English', () => {
  inLang('fr', () => assert.equal(tr('stop'), 'Stop'));
  inLang('constructor', () => assert.equal(tr('stop'), 'Stop'));
});
test('every category has a name in every language', () => {
  for (const lang of Object.keys(WORDS))
    for (const cat of get('CATEGORIES')) assert.ok(WORDS[lang].cats[cat], `${lang} ${cat}`);
});

// ---- numbers ----
const formatSize = get('formatSize'), formatPercent = get('formatPercent'), formatCount = get('formatCount');
test('sizes, as Explorer counts them', () => {
  assert.equal(formatSize(0), '0 B');
  assert.equal(formatSize(undefined), '0 B');
  assert.equal(formatSize(1023), '1023 B');
  assert.equal(formatSize(1024), '1.00 KB');
  assert.equal(formatSize(1536), '1.50 KB');
  assert.equal(formatSize(10 * 1024), '10.0 KB');
  assert.equal(formatSize(999 * 1024), '999 KB');
  assert.equal(formatSize(1000 * 1024), '0.98 MB');
  assert.equal(formatSize(5.5 * 1024 ** 3), '5.50 GB');
  assert.equal(formatSize(2 * 1024 ** 4), '2.00 TB');
  assert.equal(formatSize(3 * 1024 ** 6), '3072 PB');
});
test('counts and percentages', () => {
  assert.equal(formatCount(1234567), '1,234,567');
  assert.equal(formatPercent(1, 4), '25%');
  assert.equal(formatPercent(1, 40), '2.5%');
  assert.equal(formatPercent(1, 10000), '<0.1%');
  assert.equal(formatPercent(0, 10), '0.0%');
  assert.equal(formatPercent(1, 0), '');
});

// ---- file types ----
const extOf = get('extOf'), categoryOf = get('categoryOf'), CAT_EXTS = get('CAT_EXTS');
test('extensions (as scan.h ExtOf finds them)', () => {
  assert.equal(extOf('a.TXT'), 'txt');
  assert.equal(extOf('archive.tar.gz'), 'gz');
  assert.equal(extOf('.gitignore'), '');
  assert.equal(extOf('README'), '');
  assert.equal(extOf('name.'), '');
  assert.equal(extOf('x.abcdefghijkl'), 'abcdefghijkl');
  assert.equal(extOf('x.abcdefghijklm'), '');
  assert.equal(extOf('Report v1.final draft'), '');
  assert.equal(extOf('ÄÖ.ÄÖ'), 'ÄÖ');  // only A-Z are lowered, as in scan.h
});
test('categories', () => {
  assert.equal(categoryOf('mp4'), 'video');
  assert.equal(categoryOf('dll'), 'program');
  assert.equal(categoryOf('pak'), 'game');
  assert.equal(categoryOf(''), 'other');
  assert.equal(categoryOf('constructor'), 'other');
  assert.equal(categoryOf('weird'), 'other');
});
test('no extension is in two categories', () => {
  const seen = new Map();
  for (const [cat, list] of Object.entries(CAT_EXTS))
    for (const e of list.split(' ')) {
      assert.ok(e && e === e.toLowerCase() && !e.includes('.'), `bad entry "${e}" in ${cat}`);
      assert.ok(!seen.has(e), `${e} is in ${seen.get(e)} and ${cat}`);
      seen.set(e, cat);
    }
});
test('every category has a color in both themes, and ink for its labels', () => {
  const colors = get('CAT_COLORS'), catInk = get('catInk');
  for (const cat of get('CATEGORIES')) {
    assert.match(colors.light[cat], /^#[0-9a-f]{6}$/, cat);
    assert.match(colors.dark[cat], /^#[0-9a-f]{6}$/, cat);
  }
  assert.equal(catInk('archive', false), '#0b0b0b');
  assert.equal(catInk('archive', true), '#ffffff');
  assert.equal(catInk('video', false), '#ffffff');
});
test('types summed by category', () => {
  const typesByCategory = get('typesByCategory');
  same(typesByCategory([
    { e: 'mp4', s: 100, c: 2 }, { e: 'jpg', s: 30, c: 9 }, { e: 'mkv', s: 50, c: 1 },
    { e: '', s: 20, c: 4 }, { e: '*', s: 5, c: 7 }, { e: 'png', s: 0, c: 1 },
  ]), [
    { cat: 'video', s: 150, c: 3 }, { cat: 'image', s: 30, c: 10 }, { cat: 'other', s: 25, c: 11 },
  ]);
});

// ---- the treemap ----
const squarify = get('squarify'), layoutTree = get('layoutTree'), hitTest = get('hitTest');
const near = (a, b, msg) => assert.ok(Math.abs(a - b) < 1e-6, `${msg}: ${a} is not ${b}`);
const area = r => r.w * r.h;
test('squarify: areas follow the values and fill the space', () => {
  const values = [60, 60, 40, 30, 20, 20, 10, 6, 4];
  const total = values.reduce((a, b) => a + b);
  const rects = squarify(values, 10, 20, 600, 400);
  assert.equal(rects.length, values.length);
  let sum = 0;
  rects.forEach((r, i) => {
    near(area(r), values[i] / total * 600 * 400, `area ${i}`);
    assert.ok(r.x >= 10 - 1e-9 && r.y >= 20 - 1e-9 && r.x + r.w <= 610 + 1e-6 && r.y + r.h <= 420 + 1e-6, `rect ${i} inside`);
    sum += area(r);
  });
  near(sum, 600 * 400, 'all of it');
  for (let i = 0; i < rects.length; i++)  // no two overlap
    for (let j = i + 1; j < rects.length; j++) {
      const a = rects[i], b = rects[j];
      const ox = Math.min(a.x + a.w, b.x + b.w) - Math.max(a.x, b.x), oy = Math.min(a.y + a.h, b.y + b.h) - Math.max(a.y, b.y);
      assert.ok(ox <= 1e-6 || oy <= 1e-6, `${i} and ${j} overlap`);
    }
});
test('squarify: blocks come out about square', () => {
  const rects = squarify([1, 1, 1, 1], 0, 0, 200, 200);
  for (const r of rects) { near(r.w, 100, 'w'); near(r.h, 100, 'h'); }
  const one = squarify([5], 3, 4, 70, 30);
  same(one, [{ x: 3, y: 4, w: 70, h: 30 }]);
});
test('squarify: nothing to fill', () => {
  same(squarify([], 0, 0, 10, 10), []);
  same(squarify([0, 0], 1, 2, 10, 10), [{ x: 1, y: 2, w: 0, h: 0 }, { x: 1, y: 2, w: 0, h: 0 }]);
  same(squarify([5], 1, 2, 0, 10), [{ x: 1, y: 2, w: 0, h: 0 }]);
});

// A view as main.cpp sends it.
const view = {
  n: '', s: 1000, d: 0, f: 7, c: [
    { n: 'big', s: 600, d: 1, f: 4, c: [
      { n: 'movie.mp4', s: 400 },
      { n: 'sub', s: 150, d: 2, f: 2 },  // not opened (no "c")
      { n: '', s: 50, k: 30 },
    ] },
    { n: 'b.zip', s: 300 },
    { n: 'empty', s: 0, d: 3, f: 0 },
    { n: 'c.txt', s: 100 },
  ],
};
test('layoutTree: what is drawn, in drawing order', () => {
  const boxes = layoutTree(view, 800, 500);
  same(boxes.map(b => [b.node.n, b.depth, b.parent]), [
    ['', 0, -1], ['big', 1, 0], ['movie.mp4', 2, 1], ['sub', 2, 1], ['', 2, 1], ['b.zip', 1, 0], ['c.txt', 1, 0],
  ]);
  const root = boxes[0], big = boxes[1];
  same([root.x, root.y, root.w, root.h, root.head, root.open], [0, 0, 800, 500, 0, true]);
  assert.equal(big.head, get('HEAD'));
  assert.equal(big.open, true);
  assert.equal(boxes[3].open, false, 'a folder with nothing sent is closed');
  // The blocks of a folder sit inside it, below its title strip.
  for (const i of [2, 3, 4]) {
    const b = boxes[i];
    assert.ok(b.x >= big.x + 1 && b.y >= big.y + big.head && b.x + b.w <= big.x + big.w - 1 + 1e-6 &&
      b.y + b.h <= big.y + big.h - 1 + 1e-6, `${b.node.n} inside big`);
  }
  // Sizes keep their ratios (less the gaps).
  near((big.w + 1) * (big.h + 1), 0.6 * 800 * 500, 'big takes 60%');
});
test('layoutTree: small folders get no title, tiny ones show nothing inside', () => {
  const small = layoutTree({ n: '', s: 10, d: 0, c: [{ n: 'f', s: 10, d: 1, c: [{ n: 'a', s: 1 }] }] }, 30, 30);
  assert.equal(small[1].head, 0);
  assert.equal(small.length, 3);
  const tiny = layoutTree({ n: '', s: 10, d: 0, c: [{ n: 'f', s: 10, d: 1, c: [{ n: 'a', s: 1 }] }] }, 7, 7);
  same(tiny.map(b => b.node.n), ['', 'f']);
  assert.equal(tiny[1].open, false);
});
test('layoutTree: an empty view is just itself', () => {
  same(layoutTree({ n: '', s: 0, d: 0, c: [] }, 100, 100).length, 1);
  same(layoutTree({ n: '', s: 0, d: 0 }, 100, 100).length, 1);
});
test('hitTest finds the deepest block', () => {
  const boxes = layoutTree(view, 800, 500);
  const at = i => { const b = boxes[i]; return hitTest(boxes, b.x + b.w / 2, b.y + b.h / 2); };
  for (const i of [2, 3, 4, 5, 6]) assert.equal(at(i), i, boxes[i].node.n);
  const big = boxes[1];
  assert.equal(hitTest(boxes, big.x + 3, big.y + 3), 1, 'title strip');
  assert.equal(hitTest(boxes, -1, 5), -1, 'outside');
  assert.equal(hitTest(boxes, 799.5, 499.5), 0, 'in a gap: the view itself');
});
test('the folder right below the view, names and paths', () => {
  const boxes = layoutTree(view, 800, 500);
  const topBoxOf = get('topBoxOf'), boxNames = get('boxNames'), joinPath = get('joinPath'), boxTarget = get('boxTarget');
  assert.equal(topBoxOf(boxes, 3), 1);
  assert.equal(topBoxOf(boxes, 5), 5);
  assert.equal(topBoxOf(boxes, 0), -1);
  same(boxNames(boxes, 3), ['big', 'sub']);
  assert.equal(joinPath('C:\\', ['big', 'sub']), 'C:\\big\\sub');
  assert.equal(joinPath('C:\\x', ['big', '']), 'C:\\x\\big');
  assert.equal(joinPath('\\\\nas\\share', []), '\\\\nas\\share');
  same(boxTarget(boxes, 3), { dir: 2, name: '', folder: true });
  same(boxTarget(boxes, 2), { dir: 1, name: 'movie.mp4', folder: false });
  same(boxTarget(boxes, 4), { dir: 1, name: '', folder: true }, 'small items: their folder');
  same(boxTarget(boxes, 6), { dir: 0, name: 'c.txt', folder: false });
});
test('text cut to fit', () => {
  const fitText = get('fitText'), measure = t => t.length * 10;
  assert.equal(fitText(measure, 'hello', 50), 'hello');
  assert.equal(fitText(measure, 'hello world', 50), 'hell…');
  assert.equal(fitText(measure, 'hello', 15), '');
  assert.equal(fitText(measure, 'hello', 0), '');
});

console.log(`${passed} passed, ${failed} failed`);
process.exit(failed ? 1 : 0);
