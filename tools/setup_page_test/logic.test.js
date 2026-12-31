// node tools/setup_page_test/logic.test.js: the calculations of the setup page, taken
// from between the LOGIC marks of the files the box packs.
const assert = require('assert'), fs = require('fs'), path = require('path');
const dir = path.join(__dirname, '../../components/setup_page');
let code = '';
for (const f of ['page.html', 'calibrate_single.js', 'weights.js']) {
  if (!fs.existsSync(path.join(dir, f))) continue;
  for (const m of fs.readFileSync(path.join(dir, f), 'utf8').matchAll(/\/\*LOGIC\*\/([\s\S]*?)\/\*END LOGIC\*\//g)) code += m[1];
}
assert(!/\b(document|window|localStorage|fetch)\b/.test(code), 'the logic is free of the page');
const L = new Function(code + ';return {grams,knownWeight,moving,calibration,zeroCheck,change,stale,mine,stored,MOVING,lidFrom,typedLid,typedBox,holding,catWeight,mixUps,dropDrafts,carried,progress,unstored,startError,unsaved,ownHold,boxQuestion,backFrom,keptReading,keeps,CORNERS,cornerGrams,noWeight,cornersHold,nextCorner,cornerResult,emptyAfterSave,afterYes,endedByFinish,weightLeft,lidQuestion}')();

const cap = (mean, sd = 4) => ({ mean, sd });
const zero = cap(81000);

assert.strictEqual(L.grams('2,05'), 2.05);
assert.strictEqual(L.grams(' 2050.5 '), 2050.5);
for (const bad of ['', ' ', '2 kg', '1,234.5', '-5', '1e3', 'abc', '.']) assert(Number.isNaN(L.grams(bad)), bad);

assert.deepStrictEqual(L.knownWeight('500'), { g: 500 });
assert.deepStrictEqual(L.knownWeight('2050,5'), { g: 2050.5 });
assert.deepStrictEqual(L.knownWeight('40000'), { g: 40000 });
for (const bad of ['2', '499', '40001', '', '2 kg']) {
  const r = L.knownWeight(bad);
  assert(r.error && r.g === undefined, bad);
  assert(/500/.test(r.error) && /40,000/.test(r.error), 'the limits: ' + r.error);
}

assert.deepStrictEqual(L.calibration(zero, cap(121000), 2000), { zero: 81000, per_kg: 20000 });
assert.deepStrictEqual(L.calibration(zero, cap(41000), 2000), { zero: 81000, per_kg: -20000 });
let r = L.calibration(zero, cap(81900), 2000);
assert(/^No weight seen/.test(r.error) && r.redo === 'loaded', r.error);
// 20000 counts per kg: 60 counts are 3 g, 40 are 2 g.
assert.strictEqual(L.calibration(cap(81000, 60), cap(121000), 2000).redo, 'zero');
assert.strictEqual(L.calibration(zero, cap(121000, 60), 2000).redo, 'loaded');
assert.strictEqual(L.calibration(cap(81000, 60), cap(121000, 60), 2000).redo, 'zero');
assert.strictEqual(L.calibration(zero, cap(121000, 60), 2000).error, L.MOVING);
assert.strictEqual(L.calibration(cap(81000, 40), cap(121000, 40), 2000).per_kg, 20000);
assert.strictEqual(L.calibration(cap(81000, 40), cap(41000, 40), 2000).per_kg, -20000);
assert.strictEqual(L.moving(cap(0, 60), -20000), true);
assert.strictEqual(L.moving(cap(0, 40), -20000), false);

const cal = { zero: 81000, per_kg: 20000 };
assert.deepStrictEqual(L.zeroCheck(cal, cap(81100)), { g: 5, ok: true });
assert.deepStrictEqual(L.zeroCheck(cal, cap(80900)), { g: -5, ok: true });
assert.strictEqual(L.zeroCheck(cal, cap(81102)).ok, false);
assert.strictEqual(L.zeroCheck(cal, cap(80898)).ok, false);
assert.strictEqual(L.zeroCheck({ zero: 81000, per_kg: -20000 }, cap(80900)).g, 5);

assert.strictEqual(L.change(null, 20000), null);
assert(Math.abs(L.change(20000, 21020) - 5.1) < 1e-9 && L.change(20000, 21020) > 5);
assert(Math.abs(L.change(20000, 19020) - 4.9) < 1e-9 && L.change(20000, 19020) < 5);
assert(L.change(20000, -20000) > 5);

const session = { boot: 7, gen: 2 };
assert(/restarted/.test(L.stale(session, { boot: 8, gen: 0 })));
assert(/calibrat/.test(L.stale(session, { boot: 7, gen: 3 })));
assert.strictEqual(L.stale(session, { boot: 7, gen: 2 }), null);
assert.strictEqual(L.stale({}, { boot: 7, gen: 2 }), null, 'nothing measured yet');

// A save: what was sent, against what the box says. Its floats are the sent numbers, rounded.
const sent = { zero: 81000.123, per_kg: 20000.77, boot: 7, gen: 2, saved: 4 };
const box = (o) => Object.assign({ boot: 7, gen: 3, saved: 5, known: true,
  cal: { zero: Number(Math.fround(sent.zero).toPrecision(9)), per_kg: Number(Math.fround(sent.per_kg).toPrecision(9)) } }, o);
assert.strictEqual(L.stored(sent, box()), true);
assert.strictEqual(L.stored(sent, box({ saved: 4 })), false, 'not in flash yet');
assert.strictEqual(L.mine(sent, box({ saved: 4 })), true);
assert.strictEqual(L.stored(sent, box({ gen: 4 })), false);
assert.strictEqual(L.stored(sent, box({ gen: 2, saved: 4 })), false);
assert.strictEqual(L.stored(sent, box({ cal: { zero: 81100, per_kg: 20100 } })), false);
assert.strictEqual(L.stored(sent, box({ boot: 8, gen: 0, saved: 0 })), true, 'it survived a restart');
assert.strictEqual(L.stored(sent, box({ boot: 8, gen: 0, cal: { zero: 0, per_kg: 1 }, known: false })), false);
assert.strictEqual(L.mine(null, box()), false);
assert.strictEqual(L.stored(null, box()), false);
assert.strictEqual(L.unstored(sent, box({ saved: 4 })), true, 'in use, not in flash');
assert.strictEqual(L.unstored(sent, box()), false);
assert.strictEqual(L.unstored(sent, box({ boot: 8, saved: 0 })), false, 'a restart lost or kept it');
assert.strictEqual(L.unstored(null, box()), false);

// The lid is the difference of two weighings, in grams.
assert.deepStrictEqual(L.lidFrom(4491, 4000), { g: 491 });
assert.deepStrictEqual(L.lidFrom(4020, 4000), { g: 20 });
assert.deepStrictEqual(L.lidFrom(6000, 4000), { g: 2000 });
assert.strictEqual(L.lidFrom(4019, 4000).error, 'No lid came off.');
assert.strictEqual(L.lidFrom(4000, 4100).error, 'No lid came off.');
assert.strictEqual(L.lidFrom(6001, 4000).error, 'That was more than a lid.');

// Typed weights, in grams: the box's limits.
assert.deepStrictEqual(L.typedBox('1690'), { g: 1690 });
assert.deepStrictEqual(L.typedBox('500'), { g: 500 });
assert.deepStrictEqual(L.typedBox('5000'), { g: 5000 });
for (const bad of ['2', '499', '5001', '', '1,7 kg']) assert(/500 to 5,000 g/.test(L.typedBox(bad).error), bad);
assert.deepStrictEqual(L.typedLid('0'), { g: 0 });
assert.deepStrictEqual(L.typedLid('20'), { g: 20 });
assert.deepStrictEqual(L.typedLid('490,5'), { g: 490.5 });
for (const bad of ['19', '2001', '', 'no']) assert(/20 to 2,000 g/.test(L.typedLid(bad).error), bad);

// Cats, in kilograms.
assert.strictEqual(L.holding(75.4, 70), 5.4);
assert.strictEqual(L.holding(80.25, 74.13), 6.12);
assert.deepStrictEqual(L.catWeight('5,4'), { kg: 5.4 });
assert.deepStrictEqual(L.catWeight('5.456'), { kg: 5.46 });
assert.deepStrictEqual(L.catWeight(''), { kg: 0 });
assert.deepStrictEqual(L.catWeight(' '), { kg: 0 });
assert.deepStrictEqual(L.catWeight('1'), { kg: 1 });
assert.deepStrictEqual(L.catWeight('20'), { kg: 20 });
for (const bad of ['0.9', '20.1', '0', 'x']) assert(L.catWeight(bad).error, bad);
assert(/in kilograms/.test(L.catWeight('5400').error));

const cats = (...kg) => kg.map((k, i) => ({ name: 'Cat ' + (i + 1), kg: k }));
const names = (list) => L.mixUps(list).map((p) => p.map((c) => c.name).join('+'));
assert.deepStrictEqual(names(cats(5.4, 5.9)), ['Cat 1+Cat 2'], 'within 10 % of the heavier one');
assert.deepStrictEqual(names(cats(5.9, 5.4)), ['Cat 1+Cat 2']);
assert.deepStrictEqual(names(cats(5.4, 7.2)), []);
assert.deepStrictEqual(names(cats(0, 0)), [], 'no weight, no mix-up');
assert.deepStrictEqual(names(cats(5, 7.2, 5.2)), ['Cat 1+Cat 3']);

// Typed weights not saved: a skipped step, or one opened again, shows what the box has.
const drafts = () => ({ w: '2000', box: '1700', lid: '30', cat0: '6', cat3: '7', with0: '75', without0: '70' });
const left = (step) => { const d = drafts(); L.dropDrafts(d, step); return Object.keys(d); };
assert.deepStrictEqual(left('box'), ['w', 'lid', 'cat0', 'cat3', 'with0', 'without0']);
assert.deepStrictEqual(left('lid'), ['w', 'box', 'cat0', 'cat3', 'with0', 'without0']);
assert.deepStrictEqual(left('cats'), ['w', 'box', 'lid']);
assert.deepStrictEqual(left(), ['w'], 'all of them');

// What was saved is carried to a later session only while box and calibration are the same.
const did = { cal: true, box: true };
assert.deepStrictEqual(L.carried(did, { boot: 7, gen: 2 }, { boot: 7, gen: 2 }), did);
assert.deepStrictEqual(L.carried(did, { boot: 7, gen: 2 }, { boot: 8, gen: 2 }), {}, 'the box restarted');
assert.deepStrictEqual(L.carried(did, { boot: 7, gen: 2 }, { boot: 7, gen: 3 }), {}, 'calibrated by someone else');
assert.deepStrictEqual(L.carried(did, undefined, { boot: 7, gen: 2 }), {});

// The progress bar never goes back, with and without the weights.
for (const [cal, all] of [[3, ['empty', 'weight', 'off', 'corners', 'box', 'lid', 'cats']], [3, ['empty', 'weight', 'off', 'corners']]]) {
  const order = ['empty', 'weight', 'off', 'save', ...all.slice(3), 'back', 'done'];
  const at = order.map((id) => L.progress(id, cal, all));
  for (let i = 1; i < at.length; i++) assert(at[i] >= at[i - 1], order[i] + ': ' + at);
  assert(L.progress('save', cal, all) > L.progress('off', cal, all));
  assert(L.progress('corners', cal, all) > L.progress('save', cal, all));
  assert.strictEqual(at[at.length - 1], 100);
  assert.strictEqual(L.progress('start', cal, all), 0);
}

// Start without an answer: the old "visit" may still be there, and says nothing.
assert(/cat may be/.test(L.startError(200, { answer: 'visit', held: false })));
assert(/didn’t start/.test(L.startError(0, { answer: 'visit', held: false })));
assert.strictEqual(L.startError(0, { answer: 'ok', held: true }), null);
assert.strictEqual(L.startError(200, { answer: 'ok', held: true }), null);
assert(/didn’t start/.test(L.startError(200, null)));
assert(/didn’t start/.test(L.startError(409, { answer: 'ok', held: false })));

// Readings taken and never sent.
assert.strictEqual(L.unsaved({ zero: {} }), true);
assert.strictEqual(L.unsaved({ cal: {} }), true);
assert.strictEqual(L.unsaved({ cal: {}, sent: {} }), false);
assert.strictEqual(L.unsaved({}), false);

// Only the page that started the hold may end it from the first screen.
assert.strictEqual(L.ownHold({ run: 7 }, { boot: 7, held: true }), true);
assert.strictEqual(L.ownHold({}, { boot: 7, held: true }), false);
assert.strictEqual(L.ownHold({ run: 6 }, { boot: 7, held: true }), false);
assert.strictEqual(L.ownHold({ run: 7 }, { boot: 7, held: false }), false);

// Much heavier than the stored empty box: ask before it is used.
assert.strictEqual(L.boxQuestion(1989, 1690), null);
assert.strictEqual(L.boxQuestion(1990, 1690), '1,990 g is much more than the 1,690 g stored. Is the box really empty?');
assert.strictEqual(L.boxQuestion(4120, 1690), '4,120 g is much more than the 1,690 g stored. Is the box really empty?');
assert.strictEqual(L.boxQuestion(1989.6, 1690), '1,990 g is much more than the 1,690 g stored. Is the box really empty?');
assert.strictEqual(L.boxQuestion(1000, 1690), null, 'lighter: no question');
for (const none of [0, undefined, null]) assert.strictEqual(L.boxQuestion(4120, none), null);

// Back: one step at a time, dropping only the reading that step makes invalid.
const back = (step, S = {}, state = { boot: 7, gen: 2, known: false }, lost = 0) => L.backFrom(step, S, state, lost);
assert.deepStrictEqual(back('empty'), { to: 'start' });
assert.deepStrictEqual(back('weight'), { to: 'empty' });
assert.deepStrictEqual(back('off'), { to: 'weight', drop: 'cal' });
assert.deepStrictEqual(back('save'), { to: 'off' });
assert.deepStrictEqual(back('lid'), { to: 'box' });
assert.deepStrictEqual(back('lidon'), { to: 'lid' });
assert.deepStrictEqual(back('lidoff'), { to: 'lidon' });
assert.deepStrictEqual(back('cats'), { to: 'lid' });
for (const none of ['start', 'corners', 'box', 'back', 'done', 'lost', 'stale']) assert.strictEqual(back(none), null, none);
assert(!Object.values({ a: back('lid'), b: back('cats') }).some((b) => b.drop), 'the weights drop nothing');
// A calibration the box has, or may have, is not stepped back from.
assert.strictEqual(back('save', { sent }, box()), null);
assert.strictEqual(back('save', { sent }, box({ saved: 4 })), null);
assert.strictEqual(back('save', { sent }, { boot: 7, gen: 2 }, 1), null, 'no contact: it may have it');
assert.deepStrictEqual(back('save', { sent }, { boot: 7, gen: 2, known: false }), { to: 'off' }, 'it never arrived');
assert.strictEqual(back('save', { sent }, null), null, 'nothing heard from the box yet');
assert.deepStrictEqual(back('empty', {}, null), { to: 'start' });

// Back to the typed weight keeps the empty reading, unless the box has moved on.
const taken = { zero: { mean: 1 }, boot: 7, gen: 2, cal: { zero: 1 } };
assert.deepStrictEqual(L.keptReading(taken, { boot: 7, gen: 2 }), { zero: { mean: 1 }, boot: 7, gen: 2 });
assert.deepStrictEqual(L.keptReading(taken, { boot: 8, gen: 2 }), {});
assert.deepStrictEqual(L.keptReading(taken, { boot: 7, gen: 3 }), {});
assert.deepStrictEqual(L.keptReading({}, { boot: 7, gen: 2 }), {});

// The guided corner check: front left, front right, back left, back right.
assert.deepStrictEqual(L.CORNERS, ['front left', 'front right', 'back left', 'back right']);
// Grams from the empty-plate reading, by the stored counts per kg.
assert.strictEqual(L.cornerGrams(cap(121010), 81000, 20000), 2001, 'to the whole gram');
assert.strictEqual(L.cornerGrams(cap(163400), 123400, 20000), 2000, 'the box on the plate is not in it');
assert.strictEqual(L.cornerGrams(cap(41000), 81000, -20000), 2000);
// The limit is 1 % of the average of the four, in whole grams, at least 10 g; at the limit they agree.
const res = (...g) => L.cornerResult(g);
assert.deepStrictEqual(res(2000, 2000, 2000, 2000), { kind: 'agree', diff: 0, limit: 20, lo: 0, hi: 0, odd: 0, alone: null });
assert.strictEqual(res(2005, 2000, 2000, 1986).kind, 'agree', '19 g');
assert.strictEqual(res(2005, 2000, 2000, 1985).kind, 'agree', '20 g, at the limit');
assert.strictEqual(res(2005, 2000, 2000, 1984).kind, 'off', '21 g');
assert.strictEqual(res(500, 500, 500, 500).limit, 10, 'below 10 g it is noise');
assert.strictEqual(res(500, 500, 500, 490).kind, 'agree');
assert.strictEqual(res(500, 500, 500, 489).kind, 'off');
assert.strictEqual(res(3000, 3000, 3000, 3000).limit, 30);
// The lightest is the one to look at, unless the heaviest is further from the rest.
assert.deepStrictEqual(res(2000, 2000, 2000, 1966), { kind: 'off', diff: 34, limit: 20, lo: 3, hi: 0, odd: 3, alone: -34 });
assert.deepStrictEqual(res(2000, 2034, 2000, 2000), { kind: 'off', diff: 34, limit: 20, lo: 0, hi: 1, odd: 1, alone: 34 });
assert.strictEqual(res(2030, 2030, 2000, 2000).odd, 2, 'even: the lightest');
// One corner out while the other three agree: it is compared with their average.
assert.strictEqual(res(2000, 2010, 2020, 1960).alone, -50, 'the others 20 g apart: still agreeing');
assert.strictEqual(res(2000, 2000, 2021, 1960).alone, null, 'the others 21 g apart');
assert.strictEqual(res(2030, 2030, 2000, 2000).alone, null, 'two and two');
assert.strictEqual(res(1980, 2000, 2000, 2001).alone, null, 'no further than the limit from the others');
assert.strictEqual(res(2000, 2000, 2000, 2000).alone, null);
// Over 20 % the weight was changed or taken off: no foot is blamed.
assert.strictEqual(res(2000, 2000, 2000, 1640).kind, 'off', '18 %');
assert.strictEqual(res(1900, 1900, 1900, 2310).kind, 'changed');
assert.deepStrictEqual([res(2000, 2000, 900, 2000).kind, res(2000, 2000, 900, 2000).odd], ['changed', 2]);
// Seen: at least half the typed weight, or 250 g when none was typed.
assert.strictEqual(L.noWeight(249, ''), true);
assert.strictEqual(L.noWeight(250, undefined), false);
assert.strictEqual(L.noWeight(-20, ''), true);
assert.strictEqual(L.noWeight(499, '500'), false);
assert.strictEqual(L.noWeight(999, '2000'), true);
assert.strictEqual(L.noWeight(1000, '2000'), false);
// Capped: a 2 kg object is seen, whatever was typed.
assert.strictEqual(L.noWeight(999, '10000'), true);
assert.strictEqual(L.noWeight(1000, '10000'), false);
assert.strictEqual(L.nextCorner([null, null, null, null]), 0);
assert.strictEqual(L.nextCorner([2000, 2000, null, null]), 2);
assert.strictEqual(L.nextCorner([2000, null, 2000, 2000]), 1);
assert.strictEqual(L.nextCorner([1, 2, 3, 4]), 4, 'the result');
// Readings survive a reload, but not another calibration, a restart or a lost hold.
const cn = { zero: 81000, g: [2000, null, null, null], i: 1, boot: 7, gen: 2 }, held = { boot: 7, gen: 2, held: true };
const reloaded = JSON.parse(JSON.stringify(cn));
assert.strictEqual(L.cornersHold(reloaded, held), true);
assert.strictEqual(L.nextCorner(reloaded.g), 1);
assert.strictEqual(L.cornersHold(cn, { ...held, gen: 3 }), false, 'calibrated in between');
assert.strictEqual(L.cornersHold(cn, { ...held, boot: 8 }), false);
assert.strictEqual(L.cornersHold(cn, { ...held, held: false }), false);
assert.strictEqual(L.cornersHold(undefined, held), false);
// Right after Save the last empty reading serves, if the box has that calibration.
assert.deepStrictEqual(L.emptyAfterSave(sent, 81003, box()), { zero: 81003, g: [null, null, null, null], i: 0, boot: 7, gen: 3 });
assert.strictEqual(L.emptyAfterSave(sent, 81003, box({ boot: 8, gen: 0 })), null, 'restarted since');
assert.strictEqual(L.emptyAfterSave(sent, undefined, box()), null);
assert.strictEqual(L.emptyAfterSave(null, 81003, box()), null);

// A new start keeps whose the hold is, and a calibration that isn't in flash.
assert.deepStrictEqual(L.keeps({ run: 7, fresh: true }), { run: 7, unstored: undefined, fresh: true });
assert.deepStrictEqual(L.keeps({ run: 7, unstored: sent, zero: {}, draft: { w: '1' }, step: 'save' }), { run: 7, unstored: sent });
assert.strictEqual(L.ownHold(L.keeps({ run: 7 }), { boot: 7, held: true }), true);

// F3: what "Yes, that's the box" does to the totals, as judge_hold_end has it.
const two = [{ kg: 5.4 }, { kg: 0 }, { kg: 7.2 }];
assert.strictEqual(L.afterYes(-300, false, two), 'If so, it counts as cleaned.');
assert.strictEqual(L.afterYes(-300, true, two), 'If so, the totals start again at the next clean.');
assert.strictEqual(L.afterYes(2700, false, two), 'If so, the totals start again at the next clean.');
assert.strictEqual(L.afterYes(2701, false, two), 'If so, visits, waste and litter count again once a cat has been.');
assert.strictEqual(L.afterYes(2701, true, two), 'If so, visits, waste and litter count again once a cat has been.');
assert.strictEqual(L.afterYes(9000, false, [{ kg: 0 }]), 'If so, the totals start again at the next clean.', 'no cat weights');
assert.strictEqual(L.afterYes(300, false, undefined), 'If so, the totals are unknown for now.', 'a build without the weights');
for (const small of [0, 20, -20]) assert.strictEqual(L.afterYes(small, false, two), null);
// F4: a hold that is gone counts as our finish only while it can't have timed out.
assert.strictEqual(L.endedByFinish(1000, 1000 + 599000), true);
assert.strictEqual(L.endedByFinish(1000, 1000 + 601000), false);
assert.strictEqual(L.endedByFinish(false, 1000), false);
// F6: the known weight still on the plate.
assert.strictEqual(L.weightLeft(2.0, '2000', 1690), true);
assert.strictEqual(L.weightLeft(2.2, '2000', 3500), true);
assert.strictEqual(L.weightLeft(2.21, '2000', 3500), false);
assert.strictEqual(L.weightLeft(1.8, '2000', 1690), false, 'within 10 % of the stored box');
assert.strictEqual(L.weightLeft(2.0, '', 1690), false);
assert.strictEqual(L.weightLeft(null, '2000', 1690), false);
assert.strictEqual(L.weightLeft(2.0, '2000', undefined), true);
// F5: a "lid" about as heavy as the whole box.
assert.strictEqual(L.lidQuestion(1351, 1690), null);
assert.strictEqual(L.lidQuestion(1352, 1690), 'The lid reads 1,352 g, about as much as the whole box (1,690 g). Did you take only the lid off?');
for (const none of [0, undefined]) assert.strictEqual(L.lidQuestion(1900, none), null);

console.log('ALL OK');
