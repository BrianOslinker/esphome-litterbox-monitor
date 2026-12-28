// What /status says about the box: node tools/box_page_test/logic.test.js
const fs=require('fs'),path=require('path'),assert=require('assert');
const html=fs.readFileSync(path.join(__dirname,'../../components/box_page/status.html'),'utf8');
const src=html.split('/*LOGIC*/')[1].split('/*END LOGIC*/')[0];
const P=new Function(src+';return {problems,now,sections,restartNote,away}')();
const mains={name:'Mains Litter Box',kg:4.12,calibrated:true,cat:false,box_state:'normal',lid_off:false,visit:false,held:0,problem:false,unstable:false,
  cal_at:1794200000,drift:-3,wobble:42,wobble_max:100,rssi:-61,broker:true,pending:0,clock:true,fw:'0123abcd',uptime:518400,reset:'Software Reset'};
const batt={...mains,name:'Battery Litter Box',miss:0,batt:{pct:82,v:4.05,rate:-.2,charging:'no',age:120,sleep:'Awake: maintenance, 4 min left',left:4}};
const probs=x=>P.problems({...mains,...x}),row=(g,s,k)=>(P.sections(g).find(x=>x.title===s)||{rows:[]}).rows.find(r=>r[0]===k);

assert.deepStrictEqual(P.problems(mains),[]);assert.deepStrictEqual(P.problems(batt),[]);
assert.match(probs({problem:true})[0],/no usable readings/);
assert.match(probs({unstable:true})[0],/wobbled/);
assert.match(probs({calibrated:false,problem:false})[0],/Not calibrated/);
assert.match(probs({broker:false,pending:2})[0],/2 visits are waiting/);
assert.match(probs({broker:false,pending:1})[0],/1 visit is waiting/);
assert.deepStrictEqual(probs({broker:false}),['It can\u2019t reach the broker.']);
assert.deepStrictEqual(probs({pending:1}),[]);  // on its way
assert.match(probs({clock:false})[0],/time/);
assert.deepStrictEqual(probs({clock:false,broker:false,uptime:59}),[]);  // still starting
assert.match(P.problems({...batt,miss:4})[0],/^Cell 3 is not answering/);
assert.match(P.problems({...batt,miss:5})[0],/^Cells 1 and 3 are not answering/);
assert.match(P.problems({...batt,batt:{...batt.batt,pct:11}})[0],/Battery low/);
assert.deepStrictEqual(P.problems({...batt,batt:{...batt.batt,pct:11,charging:'yes'}}),[]);

const now=x=>P.now({...mains,...x});
assert.strictEqual(now({}),'Box in place, nobody inside');
assert.strictEqual(now({cat:true}),'Cat inside');
assert.strictEqual(now({kg:null}),'No reading');
assert.strictEqual(now({kg:null,calibrated:false}),'Not calibrated');
assert.strictEqual(now({lid_off:true}),'Lid off');
assert.strictEqual(now({box_state:'lifted'}),'Box lifted');
assert.strictEqual(now({box_state:'off'}),'Box taken off');
assert.strictEqual(now({box_state:'empty'}),'Empty box, no litter yet');
assert.strictEqual(now({box_state:null}),'Settling');

// The same sections in the same order; a box leaves out what it doesn't have.
assert.deepStrictEqual(P.sections(mains).map(s=>s.title),['Scale','Connection','Box']);
assert.deepStrictEqual(P.sections(batt).map(s=>s.title),['Scale','Power','Connection','Box']);
assert.strictEqual(row(mains,'Scale','Cells'),undefined);
assert.strictEqual(row(batt,'Scale','Cells')[1],'All 4 answering');
assert.strictEqual(row(mains,'Scale','Zero drift')[1],'\u22123 g');
assert.strictEqual(row({...mains,drift:null},'Scale','Zero drift')[1],'Not known yet');
assert.strictEqual(row({...mains,drift:-0.2},'Scale','Zero drift')[1],'0 g');
assert.strictEqual(row({...mains,cal_at:null},'Scale','Calibrated')[1],'Date not known');
assert.strictEqual(row({...mains,cal_at:null,calibrated:false},'Scale','Calibrated')[1],'Not yet');
assert.strictEqual(row({...mains,wobble:null},'Scale','Last wobble')[1],'None since it started');
assert.match(row({...mains,wobble:100},'Scale','Last wobble')[2],/Normal/);  // the box counts more than this
assert.match(row({...mains,wobble:164},'Scale','Last wobble')[2],/High/);
for(const [rssi,w] of [[-61,'Good'],[-72,'Fair'],[-85,'Weak']])assert.strictEqual(row({...mains,rssi},'Connection','Wi-Fi')[1],w);
assert.strictEqual(row({...mains,rssi:null},'Connection','Wi-Fi')[1],'Not connected');
for(const [s,t] of [[40,'Under a minute'],[60,'1 min'],[3599,'59 min'],[7300,'2 h'],[172800,'2 days'],[100000,'27 h']])assert.strictEqual(row({...mains,uptime:s},'Box','Running for')[1],t);
assert.strictEqual(row(batt,'Power','Battery')[1],'82%');
assert.strictEqual(row({...batt,batt:{pct:null,age:null,charging:'unsure',left:0,sleep:''}},'Power','Battery')[1],'Not read yet');
assert.strictEqual(row(batt,'Power','Sleep')[1],'Awake for 4 more min');

assert.strictEqual(P.restartNote(mains),'');
assert.match(P.restartNote({...mains,visit:true}),/visit/);
assert.match(P.restartNote({...mains,held:2}),/2 visits/);
assert.match(P.away(batt),/asleep/);assert.doesNotMatch(P.away(mains),/asleep/);
assert.doesNotMatch(P.away(null),/asleep/);
console.log('ALL OK');
