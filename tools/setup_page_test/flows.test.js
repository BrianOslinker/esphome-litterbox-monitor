// node tools/setup_page_test/flows.test.js: the page's flows, from the files the box packs, against a
// pretend box and just enough of a DOM. logic.test.js has the calculations; mock.py is for a real browser.
const assert = require('assert'), fs = require('fs'), path = require('path');
const dir = path.join(__dirname, '../../components/setup_page');
const read = (f) => fs.readFileSync(path.join(dir, f), 'utf8');
const SCRIPT = read('page.html').split('<script>')[1].split('</script>')[0]
  .replace('/*STEPS*/', () => read('calibrate_single.js') + read('weights.js'));

// ---- the DOM the page uses
class El {
  constructor(tag, attrs = {}) { this.tag = tag; this.attrs = { ...attrs }; this.children = []; this.on = {}; this.style = {}; this.hidden = false; }
  get id() { return this.attrs.id || ''; }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  get value() { return this._value ?? this.attrs.value ?? ''; }
  set value(v) { this._value = String(v); }
  adopt(kids) { return kids.map((k) => { if (k instanceof El) k.parent = this; return k instanceof El ? k : String(k); }); }
  append(...kids) { this.children.push(...this.adopt(kids)); }
  replaceChildren(...kids) { this.children = this.adopt(kids); }
  get textContent() { return this.children.map((k) => (k instanceof El ? k.textContent : k)).join(''); }
  set textContent(t) { this.children = [String(t)]; }
  get all() { return this.children.filter((k) => k instanceof El).flatMap((k) => [k, ...k.all]); }
  is(compound) {
    const [, tag, id, classes] = compound.match(/^([a-z0-9]*)(?:#([\w-]+))?((?:\.[\w-]+)*)$/);
    const mine = (this.attrs.class || '').split(' ');
    return (!tag || tag === this.tag) && (!id || id === this.id) && classes.split('.').filter(Boolean).every((c) => mine.includes(c));
  }
  matches(selector) {
    return selector.split(',').some((one) => {
      const chain = one.trim().split(/\s+/);
      if (!this.is(chain.pop())) return false;
      for (let up = this.parent; chain.length && up; up = up.parent) if (up.is(chain[chain.length - 1])) chain.pop();
      return !chain.length;
    });
  }
  querySelector(selector) { return this.all.find((e) => e.matches(selector)) || null; }
  closest(selector) { for (let e = this; e; e = e.parent) if (e.matches(selector)) return e; return null; }
  addEventListener(type, fn) { (this.on[type] ||= []).push(fn); }
  focus() { this.doc.activeElement = this; }
}
function makeDocument() {
  const body = new El('body'), listeners = {};
  const doc = {
    hidden: false, activeElement: null,
    createElement: (tag) => Object.assign(new El(tag), { doc }),
    getElementById: (id) => body.all.find((e) => e.id === id) || null,
    querySelector: (s) => body.querySelector(s),
    addEventListener: (type, fn) => (listeners[type] ||= []).push(fn),
    fire: (type, event) => (listeners[type] || []).forEach((fn) => fn(event)),
  };
  const bar = new El('div', { id: 'bar' });
  bar.append(new El('i'));
  body.append(bar, new El('p', { id: 'net' }), new El('p', { id: 'say' }), new El('section', { id: 'stage' }), new El('nav', { id: 'list' }));
  return doc;
}

// ---- the box: 20 counts a gram, the empty plate reads 81000
function makeBox(over) {
  return Object.assign({
    boot: 7, gen: 0, saved: 3, held: false, known: true, doubt: false, moving: false, flash: true, visit: false,
    cal: { zero: 81000, per_kg: 20000 }, load: 4120, box_g: 1690, lid_g: 491, captures: 0, capture: null, answer: 'ok', diff_g: 0,
    cats: [{ slot: 0, name: 'Cat 1', kg: 5.4 }, { slot: 1, name: 'Cat 2', kg: 7.2 }],
    posts: [], finishes: [], fault: () => null,
  }, over);
}
const counts = (b) => 81000 + b.load * 20;
function state(b) {
  const out = {
    boot: b.boot, gen: b.gen, cells: 1, held: b.held, answer: b.answer, capture: b.capture, measuring: false,
    kg: b.known ? (counts(b) - b.cal.zero) / b.cal.per_kg : null, saved: b.saved, doubt: b.doubt, cal: b.cal, known: b.known,
    box_g: b.box_g, lid_g: b.lid_g, cats: b.cats,
  };
  if (b.answer === 'changed') out.diff_g = b.diff_g;
  return out;
}
function post(b, name, q) {
  const wrote = () => { if (b.flash) b.saved++; };
  if (name === 'start') { b.held = true; b.answer = 'ok'; }
  else if (name === 'finish') {
    b.answer = (b.finishes.length && b.finishes.shift()) || 'ok';
    if (b.answer === 'ok') { b.held = false; b.doubt = !!b.doubtAfter; }
  } else if (name === 'measure') {
    if (!b.held) return 409;
    b.capture = { id: ++b.captures, ok: true, mean: [counts(b)], sd: [b.moving ? 400 : 4] };
  } else if (name === 'save') {
    if (+q.boot !== b.boot || +q.gen !== b.gen || !b.held) return 409;
    b.cal = { zero: Math.fround(+q.zero), per_kg: Math.fround(+q.per_kg) };
    b.known = true; b.gen++; wrote();
  } else if (name === 'box') { b.box_g = +q.g; wrote(); }
  else if (name === 'lid') { b.lid_g = +q.g; wrote(); }
  else if (name === 'cat') { if (!b.visit) { b.cats[+q.slot].kg = +q.kg; wrote(); } }
  else return 404;
  return 200;
}

// ---- one open page
const tick = async (n = 1) => { for (let i = 0; i < n; i++) await new Promise(setImmediate); };
let current = null;
async function open(box = makeBox(), store = new Map()) {
  if (current) current.dead = true; // a closed tab hears nothing more
  const me = current = { dead: false };
  const doc = makeDocument();
  let clock = 1e12;
  const storage = { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, v), removeItem: (k) => store.delete(k) };
  const fetch = async (url, opts) => {
    if (me.dead) return new Promise(() => {});
    const u = new URL(url, 'http://box'), name = u.pathname.replace('/setup/', ''), q = Object.fromEntries(u.searchParams);
    const fault = box.fault(name, q); // 'drop': never arrives. 'lose': arrives, no answer.
    if (fault === 'drop') throw new Error('no answer');
    let status = 200;
    if (opts.method === 'POST') {
      box.posts.push(u.pathname.replace('/setup/', '') + u.search);
      status = post(box, name, q);
    }
    if (fault === 'lose') throw new Error('no answer');
    const body = JSON.stringify(state(box));
    return { ok: status === 200, status, json: async () => JSON.parse(body) };
  };
  const later = (fn, ms) => setImmediate(() => { clock += ms; fn(); });
  const page = new Function('console', 'document', 'localStorage', 'fetch', 'setTimeout', 'clearTimeout', 'scrollTo', 'Date',
    SCRIPT + '\nreturn {get S(){return S},get busy(){return busy}};')({ error: () => {} }, doc, storage, fetch, later, clearImmediate, () => {}, { now: () => clock });
  const $ = (s) => doc.querySelector(s);
  const settle = async () => { await tick(10); while (page.busy != null) await tick(); await tick(10); };
  const buttons = () => [$('#stage'), $('#list')].flatMap((e) => e.all).filter((e) => e.tag === 'button');
  const label = (b) => b.attrs['aria-label'] || b.textContent.replace(/^[✓●○] /, '').replace(/, done$/, '');
  const texts = (e) => (e.all.some((k) => /^(p|h2|button|label|li)$/.test(k.tag)) ? e.children.filter((k) => k instanceof El).map(texts).join(' | ') : e.textContent);
  const p = {
    box, store, page, settle,
    get screen() { return texts($('#stage')); },
    has: (name) => buttons().some((b) => label(b) === name),
    plate: () => $('#stage').querySelector('.plate'),
    below: () => $('#stage').querySelector('.act').all.filter((e) => e.tag === 'button').map(label),
    async click(name) {
      const b = buttons().find((x) => label(x) === name);
      assert(b, 'no button "' + name + '" on: ' + p.screen);
      doc.fire('pointerdown', {});
      b.onclick();
      await settle();
    },
    type(id, v) {
      const e = doc.getElementById(id);
      assert(e, 'no field ' + id + ' on: ' + p.screen);
      e.value = v;
      e.oninput({ target: e });
    },
    sent: (name) => box.posts.filter((x) => x.split('?')[0] === name),
    async load(g) { box.load = g; await settle(); },
    async wait(ms) { clock += ms; await settle(); },
  };
  await settle();
  return p;
}
const shows = (p, re) => assert(re.test(p.screen), re + ' not on: ' + p.screen);
const not = (p, re) => assert(!re.test(p.screen), re + ' on: ' + p.screen);

const tests = [];
const test = (name, fn) => tests.push([name, fn]);
module.exports = { test, open, makeBox, shows, not, assert };

// Calibrates with 2000 g up to the Save screen.
async function toSave(p) {
  p.type('w', '2000');
  await p.load(4120);
  await p.click('Start');
  for (const g of [0, 2000, 0]) { await p.load(g); await p.click('Measure'); }
  shows(p, /Save the calibration/);
}

// ---- the guided corners
async function corners(p, grams) {
  for (const g of grams) { await p.load(g); await p.click('Measure'); }
}

test('corners from the list: the box on the plate is not in the average', async () => {
  const p = await open(makeBox({ load: 4120 }));
  await p.click('Corners');
  shows(p, /Take everything off the plate/);
  shows(p, /box, lid and litter too/i);
  shows(p, /Have a steady object of about 2 kg ready\./);
  await corners(p, [0]);
  shows(p, /front left corner/);
  await corners(p, [2000, 2000, 2000, 1966]);
  shows(p, /Back right reads 34 g less than the other corners\. More than 20 g apart: /);
  shows(p, /check the foot and cell at the back right first, and that nothing touches the plate\./);
  shows(p, /On the plate now \| 1966 g/);
  assert.deepStrictEqual(p.box.posts.map((x) => x.split('?')[0]), ['start', 'measure', 'measure', 'measure', 'measure', 'measure']);
});

test('corners: counted from the empty reading, whatever stands there', async () => {
  const p = await open();
  await p.click('Corners');
  await corners(p, [300, 2300, 2300, 2300, 2300]);
  shows(p, /The corners agree: 0 g/);
  await p.click('Check again');
  shows(p, /front left corner/);
});

test('corners: under 250 g nothing is seen without a typed weight', async () => {
  const p = await open();
  await p.click('Corners');
  await corners(p, [0, 249]);
  shows(p, /No weight seen/);
  shows(p, /front left corner/);
  await corners(p, [250]);
  shows(p, /front right corner/);
});

test('corners: Back, Measure again, Skip, reload, reopen', async () => {
  let p = await open();
  await p.click('Corners');
  await corners(p, [0, 2000, 2000]);
  await p.click('Back to the previous corner');
  shows(p, /front right corner/);
  await corners(p, [1990]);
  shows(p, /back left corner/);
  p = await open(p.box, p.store);
  shows(p, /back left corner/);
  shows(p, /front right 1,990 g/);
  await corners(p, [2000, 2000]);
  await p.click('Measure again: back left, 2,000 g');
  await corners(p, [1900]);
  shows(p, /Back left reads 97 g less than the other corners/);
  await p.click('Done');
  shows(p, /empty box/i);
  await p.click('Corners');
  shows(p, /Take everything off/);
  await p.click('Skip');
  shows(p, /empty box/i);
});

test('corners: another calibration or a restart drops the readings', async () => {
  const p = await open();
  await p.click('Corners');
  await corners(p, [0, 2000]);
  p.box.gen++;
  await p.settle();
  shows(p, /calibrated since/);
  shows(p, /Take everything off/);
  await corners(p, [0, 2000]);
  Object.assign(p.box, { boot: 8, held: false });
  await p.settle();
  shows(p, /restarted/);
  assert(!p.page.S.cn);
});

test('corners: an empty reading that never settles says what to do', async () => {
  const p = await open();
  await p.click('Corners');
  p.box.moving = true;
  await corners(p, [0]);
  shows(p, /calibrate again/);
  shows(p, /Take everything off/);
});

test('corners right after Save: the last empty reading serves', async () => {
  const p = await open();
  await toSave(p);
  await p.click('Save');
  shows(p, /The calibration is saved\./);
  shows(p, /front left corner/);
  shows(p, /Optional/);
  await corners(p, [999]);
  shows(p, /No weight seen/); // under half the typed 2000 g
  await corners(p, [1000]);
  shows(p, /front right corner/);
  not(p, /calibration is saved/);
});

// ---- F1: a box in doubt
test('a box in doubt: the start screen says so, and one button gets to "Put the box back"', async () => {
  let p = await open(makeBox({ doubt: true }));
  shows(p, /isn’t sure what is on it, so scoops and refills don’t count yet/);
  shows(p, /or wait until a cat has been/);
  assert(p.has('Start'), 'a calibration can still be started');
  p = await open(p.box, p.store);
  shows(p, /isn’t sure what is on it/);
  await p.click('The box is standing as it should');
  shows(p, /Put the box back/);
  assert.deepStrictEqual(p.box.posts, ['start']);
});

test('the doubt message goes when the box is sure again', async () => {
  const p = await open(makeBox({ doubt: true }));
  p.box.doubt = false;
  await p.settle();
  not(p, /isn’t sure/);
  assert(!p.has('The box is standing as it should'));
});

test('Done on a box still in doubt after "Yes, that’s the box"', async () => {
  const p = await open(makeBox({ finishes: ['changed', 'ok'] }));
  await p.click('Corners');
  await p.click('Stop: put the box back');
  await p.click('The box is back');
  p.box.fault = (name) => { if (name === 'finish') p.box.doubtAfter = true; return null; };
  await p.click('Yes, that’s the box');
  shows(p, /Saved as it stands\. Visits, waste and litter count again once a cat has been\./);
  not(p, /next clean|isn’t sure/);
});

// ---- F2: a wrong old calibration must not refuse the empty plate
test('a very wrong old calibration: the empty reading is taken, and judged with the weight on', async () => {
  // 200 times too few counts per kg: the noise of an empty plate looks like 80 g by it.
  const p = await open(makeBox({ cal: { zero: 81000, per_kg: 100 } }));
  p.type('w', '2000');
  await p.click('Start');
  await p.load(0);
  await p.click('Measure');
  shows(p, /Put the known weight/);
  for (const g of [2000, 0]) { await p.load(g); await p.click('Measure'); }
  shows(p, /Save the calibration/);
});

test('an empty reading that moved is measured again, once the weight shows it', async () => {
  const p = await open();
  p.type('w', '2000');
  await p.click('Start');
  p.box.moving = true;
  await p.load(0);
  await p.click('Measure');
  p.box.moving = false;
  await p.load(2000);
  await p.click('Measure');
  shows(p, /It keeps moving/);
  shows(p, /Take everything off the plate/);
});

// ---- F3 to F8
const toBack = async (p) => { await p.click('Corners'); await p.click('Stop: put the box back'); };

test('F3: a measured box starts the totals afresh, and the page says so', async () => {
  const p = await open(makeBox({ load: 1690 }));
  await p.click('Empty box');
  await p.click('Measure');
  await p.click('Skip');
  await p.click('Skip');
  shows(p, /totals afresh/);
  not(p, /added litter/);
});

test('F3: so does a first calibration', async () => {
  const p = await open(makeBox({ known: false, cal: { zero: 0, per_kg: 1 } }));
  await toSave(p);
  await p.click('Save');
  for (let i = 0; i < 4; i++) await p.click('Skip');
  shows(p, /totals afresh/);
});

test('F3: otherwise added litter is asked about, and the question says what Yes does', async () => {
  const p = await open(makeBox({ finishes: ['changed'], diff_g: 3000 }));
  await toBack(p);
  shows(p, /If you added litter meanwhile, the box asks you about it/);
  await p.click('The box is back');
  shows(p, /3000 g more than before/);
  shows(p, /once a cat has been/);
});

test('F4: a Finish that never arrived is not "Done" after the hold times out', async () => {
  const p = await open();
  await toBack(p);
  p.box.fault = (name) => (name === 'finish' ? 'drop' : null);
  await p.click('The box is back');
  shows(p, /isn’t finished/);
  p.box.held = false;
  await p.settle();
  shows(p, /This was left too long, or finished on another phone/);
});

test('F4: nor when contact was lost until long after', async () => {
  const p = await open();
  await toBack(p);
  let down = false;
  p.box.fault = (name) => ((down ||= name === 'finish') ? 'drop' : null);
  await p.click('The box is back');
  p.box.held = false;
  await p.wait(16 * 60000);
  p.box.fault = () => null;
  await p.settle();
  shows(p, /left too long/);
});

test('F4: a Finish whose answer was lost is still "Done"', async () => {
  const p = await open();
  await toBack(p);
  p.box.fault = (name) => (name === 'finish' ? 'lose' : null);
  await p.click('The box is back');
  shows(p, /The box is recording visits again/);
  shows(p, /^Done/);
});

test('F5: the typed weight and each stored weight are shown again', async () => {
  const p = await open();
  await toSave(p);
  shows(p, /Using 2,000 g as your weight\./);
  await p.click('Save');
  await p.click('Skip');
  await p.load(1690);
  await p.click('Measure');
  shows(p, /Empty box: 1,690 g saved\./);
  p.type('lid', '400');
  await p.click('Use this');
  shows(p, /Lid: 400 g saved\./);
});

test('F5: a lid about as heavy as the box is asked about', async () => {
  const p = await open();
  await p.click('Lid');
  p.type('lid', '1600');
  await p.click('Use this');
  shows(p, /about as much as the whole box/);
  assert.strictEqual(p.sent('lid').length, 0);
  await p.click('Type it again');
  await p.click('Yes, weigh the lid');
  await p.load(1690);
  await p.click('Measure');
  await p.load(0);
  await p.click('Measure');
  shows(p, /about as much as the whole box/);
  await p.click('Yes, use it');
  assert.strictEqual(p.sent('lid').length, 1);
});

test('F6: asks before finishing with the known weight still on', async () => {
  const p = await open();
  p.type('w', '2000');
  await p.click('Start');
  await p.click('Stop: put the box back');
  await p.load(2000);
  await p.click('The box is back');
  shows(p, /Is the known weight still on the plate\?/);
  assert.strictEqual(p.sent('finish').length, 0);
  await p.click('I’ll take it off');
  await p.load(4120);
  await p.click('The box is back');
  shows(p, /^Done/);
});

test('F6: "No, that is the box" finishes', async () => {
  const p = await open(makeBox({ box_g: 3500 }));
  p.type('w', '2000');
  await p.click('Start');
  await p.click('Stop: put the box back');
  await p.load(2000);
  await p.click('The box is back');
  await p.click('No, that is the box');
  shows(p, /^Done/);
});

test('F7: a weight that can’t be stored is not called waiting', async () => {
  const p = await open(makeBox({ flash: false }));
  await p.click('Cats');
  p.type('cat0', '6');
  await p.click('Save the weights');
  shows(p, /couldn’t store it, so a restart would lose it/);
  not(p, /when it has left/);
  p.box.flash = true;
  await p.click('Save the weights');
  assert.strictEqual(p.sent('cat').length, 2, 'sent again');
});

test('F7: a weight behind a visit still waits', async () => {
  const p = await open(makeBox({ visit: true }));
  await p.click('Cats');
  p.type('cat0', '6');
  await p.click('Save the weights');
  shows(p, /when it has left/);
});

test('F8: a step opened from Done says visits aren’t recorded', async () => {
  const p = await open();
  await toBack(p);
  await p.click('The box is back');
  await p.click('Lid');
  shows(p, /Visits aren’t recorded while this page is in use/);
});

// ---- F9: the calibration and first weights, as the box is told about them
test('the zero check refuses with the weight still on', async () => {
  const p = await open();
  p.type('w', '2000');
  await p.click('Start');
  for (const g of [0, 2000, 2000]) { await p.load(g); await p.click('Measure'); }
  shows(p, /it should read 0 g, but it reads 2000 g/);
  shows(p, /Take the weight off again/);
});

test('Save sends the readings and the typed weight as they are', async () => {
  const p = await open();
  await toSave(p);
  await p.click('Save');
  assert.deepStrictEqual(p.sent('save'), ['save?zero=81000&per_kg=20000&boot=7&gen=0']);
});

for (const [what, change] of [['a restart', { boot: 8, held: false }], ['a newer calibration', { gen: 1 }]]) {
  test('nothing is saved after ' + what, async () => {
    const p = await open();
    await toSave(p);
    Object.assign(p.box, change);
    await p.click('Save');
    assert.strictEqual(p.sent('save').length, 0);
    shows(p, /Nothing was saved from them/);
  });
}

test('a calibration the box already has is not sent again', async () => {
  const p = await open();
  await toSave(p);
  p.box.flash = false;
  await p.click('Save');
  shows(p, /couldn’t store it/);
  await p.click('Save');
  assert.strictEqual(p.sent('save').length, 1);
  shows(p, /couldn’t store it/); // it looked again, and says what it found
});

test('the page knows the hold it started: Stop on the first screen', async () => {
  let p = await open();
  p.type('w', '2000');
  await p.click('Start');
  await p.click('‹ Back');
  assert(p.has('Stop: put the box back'));
  p = await open(p.box, p.store);
  assert(p.has('Stop: put the box back'));
});

test('a known weight that keeps moving is refused', async () => {
  const p = await open();
  p.type('w', '2000');
  await p.click('Start');
  await p.load(0);
  await p.click('Measure');
  p.box.moving = true;
  await p.load(2000);
  await p.click('Measure');
  shows(p, /It keeps moving/);
  shows(p, /Put the known weight on the plate/);
  assert.strictEqual(p.sent('measure').length, 4, 'once empty, three times with the weight');
});

test('"Yes, that’s the box" finishes with sure=1', async () => {
  const p = await open(makeBox({ finishes: ['changed'] }));
  await toBack(p);
  await p.click('The box is back');
  await p.click('Yes, that’s the box');
  assert.deepStrictEqual(p.sent('finish'), ['finish?sure=0', 'finish?sure=1']);
});

test('a measured box is sent as measured, a typed one as typed', async () => {
  const p = await open(makeBox({ load: 1690 }));
  await p.click('Empty box');
  await p.click('Measure');
  p.type('lid', '0');
  await p.click('Use this');
  await p.click('Empty box');
  p.type('box', '1700');
  await p.click('Use this');
  assert.deepStrictEqual(p.sent('box'), ['box?g=1690&measured=1', 'box?g=1700&measured=0']);
});

test('a box much heavier than the stored one is asked about before it is sent', async () => {
  const p = await open();
  await p.click('Empty box');
  await p.click('Measure');
  shows(p, /4,120 g is much more than the 1,690 g stored/);
  assert.strictEqual(p.sent('box').length, 0);
  await p.click('Yes, use it');
  assert.deepStrictEqual(p.sent('box'), ['box?g=4120&measured=1']);
});

// ---- the last review
test('a new box in doubt is not offered "standing as it should"', async () => {
  const p = await open(makeBox({ known: false, doubt: true, cal: { zero: 0, per_kg: 1 } }));
  assert(!p.has('The box is standing as it should'), p.screen);
  not(p, /isn’t sure/);
  assert(p.has('Start'));
});

test('an uncalibrated box is never left on "Put the box back", also after a reload', async () => {
  for (const held of [true, false]) {
    const store = new Map([['litterbox-setup-1', JSON.stringify({ step: 'back', g: '', did: {}, draft: {}, t: 1e12, run: 7 })]]);
    const p = await open(makeBox({ known: false, held, cal: { zero: 0, per_kg: 1 } }), store);
    shows(p, /Your weight/);
    assert(p.has('Start'), p.screen);
  }
});

const toResult = async (p, grams) => { await p.click('Corners'); await corners(p, [0, ...grams]); shows(p, /Corner check/); };

test('the corner result has Stop', async () => {
  const p = await open();
  await toResult(p, [2000, 2000, 2000, 2000]);
  await p.click('Stop: put the box back');
  shows(p, /Put the box back/);
});

test('a 2 kg object is seen after 10,000 g was typed', async () => {
  const p = await open(makeBox({ cal: { zero: 81000, per_kg: 20000 } }));
  p.type('w', '10000');
  await p.click('Start');
  for (const g of [0, 10000, 0]) { await p.load(g); await p.click('Measure'); }
  await p.click('Save');
  await corners(p, [2000]);
  shows(p, /front right corner/);
});

test('over 20 % out: measure again, and if it reads the same, the foot and cell', async () => {
  const p = await open();
  await toResult(p, [2000, 2000, 900, 2000]);
  shows(p, /Back left reads 900 g, very different from the others\. Was the weight changed or moved off\? Measure that corner again\. If it reads the same again, check the foot and cell there\./);
});

const squares = (p) => p.plate().all.filter((e) => e.matches('.plate div'));
const flagged = (p) => squares(p).filter((e) => e.matches('.bad')).map((e) => e.textContent);
const hidden = (e) => { for (; e; e = e.parent) if (e.attrs['aria-hidden']) return true; return false; };

test('the result: Measure again in each square, three buttons below', async () => {
  const p = await open();
  await toResult(p, [2000, 2000, 2000, 2000]);
  const inPlate = p.plate().all.filter((e) => e.tag === 'button');
  assert.deepStrictEqual(inPlate.map((b) => b.textContent), Array(4).fill('Measure again'));
  assert(inPlate.every((b) => !hidden(b)), 'reachable by a screen reader');
  assert.deepStrictEqual(p.below(), ['Done', 'Check again', 'Stop: put the box back']);
  assert.deepStrictEqual(flagged(p), []);
  await p.click('Measure again: front right, 2,000 g');
  shows(p, /front right corner/);
});

test('one heavy corner is named and marked', async () => {
  const p = await open();
  await toResult(p, [2000, 2034, 2000, 2000]);
  shows(p, /Front right reads 34 g more than the other corners\. More than 20 g apart: check the foot and cell at the front right first/);
  assert.strictEqual(flagged(p).length, 1);
  assert(/Front right.*⚠.*2,034 g/.test(flagged(p)[0]) && !/✓/.test(flagged(p)[0]), flagged(p)[0]);
  assert(p.has('Measure again: front right, 2,034 g, check this one'));
});

test('two corners out: the lightest and the heaviest, the named one marked', async () => {
  const p = await open();
  await toResult(p, [2030, 2030, 2000, 2000]);
  shows(p, /Back left is the lightest and front left the heaviest, 30 g apart/);
  assert.strictEqual(flagged(p).length, 1);
  assert(/Back left/.test(flagged(p)[0]));
});

if (require.main === module) {
  (async () => {
    let failed = 0;
    for (const [name, fn] of tests) {
      try {
        await Promise.race([fn(), new Promise((_, no) => { setTimeout(() => no(new Error('timed out')), 5000).unref(); })]);
      } catch (e) {
        failed++;
        console.log('FAIL ' + name + ': ' + e.message.slice(0, 600));
      }
    }
    console.log(failed ? failed + ' of ' + tests.length + ' failed' : 'ALL OK (' + tests.length + ')');
    process.exit(failed ? 1 : 0);
  })();
}
