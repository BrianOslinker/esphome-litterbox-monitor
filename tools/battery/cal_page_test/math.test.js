// The page's own maths against made-up scales: node tools/battery/cal_page_test/math.test.js
const fs=require('fs'),path=require('path'),assert=require('assert');
const html=fs.readFileSync(path.join(__dirname,'../../../components/cal_page/index.html'),'utf8');
const src=html.split('/*MATH*/')[1].split('/*END MATH*/')[0];
const M=new Function(src+';return {STEPS,parseLine,judge,fit,zeroAt}')();
const step=n=>{const i=M.STEPS.findIndex(s=>s.n===n);assert(i>=0,n);return i},CENTRE=step('Centre'),EMPTY=step('Empty again'),BACK_LEFT=step('Back left corner');
let seed=7;const u=()=>(seed=(seed*16807)%2147483647)/2147483647,gauss=()=>Math.sqrt(-2*Math.log(u()))*Math.cos(6.283185*u());
const Z=[81000,-12000,50000,23000],G=[.0102,.0094,-.0099,.0105];
function frac(x,y,twist){return [[1,1],[-1,1],[1,-1],[-1,-1]].map(([a,b])=>.25+.5*(a*(x-.5)+b*(y-.5))+twist*a*b*(x-.5)*(y-.5))}
function counts(s,w,o,n){const f=s.k?[0,0,0,0]:frac(.08+.84*s.x,.08+.84*s.y,o.twist);
  const drift=n*(o.drift||0);let c=Z.map((z,k)=>z+drift+(k===o.dead?0:w*f[k]/G[k])+gauss()*(o.noise||4));if(o.swap)[c[1],c[2]]=[c[2],c[1]];return c}
function run(o){const res={};const said=[];M.STEPS.forEach((s,i)=>{const w=s.k?0:2000,r={c:counts(s,w,o,i),sd:[4,4,4,4],w,t:1e6+i*2e4};const j=M.judge(i,r,res,2000);if(j)said.push([i,j]);res[i]=r});return {res,said,f:M.fit(res)}}
function weigh(f,x,y,w,twist){const c=frac(x,y,twist).map((v,k)=>Z[k]+w*v/G[k]);return (c.reduce((s,v,k)=>s+v*f.trim[k],0)-f.tare)/f.coef*1000}
const mean=G.reduce((s,v)=>s+Math.abs(v),0)/4;
for(const twist of [1,.3,.1]){const {f,said}=run({twist});assert.deepStrictEqual(said,[]);
  const worst=Math.max(...f.trim.map((t,k)=>Math.abs(t-G[k]/mean)));
  console.log('twist',twist,'trims',f.trim.join(' '),'worst trim error',worst.toFixed(4),'worst spot',f.worst.g.toFixed(2),'g loose',f.loose);
  assert(worst<.01)}
{const {f,said}=run({twist:0});console.log('stiff: trims',f.trim.join(' '),'loose',f.loose);assert(f.loose);assert.deepStrictEqual(said,[]);assert(f.odd.length===0);
  for(const [x,y] of [[.2,.3],[.8,.7],[.5,.5]])assert(Math.abs(weigh(f,x,y,5000,0)-5000)<5)}
{const {f}=run({twist:.5,drift:20});const e=weigh(f,.3,.6,5000,.5)-5000;console.log('5 kg elsewhere, with drift: off by',e.toFixed(2),'g (tare moves with the drift)')}
{const {said}=run({twist:1,swap:true});console.log('swapped:',said[0][1]);assert(/^Cell 3 \(back right\) .*cell 2 \(front left\)/.test(said[0][1]))}
{const {said,f}=run({twist:1,dead:3});assert(said.some(s=>s[0]===BACK_LEFT));assert(f===null||f.dead.includes(3));console.log('dead cell caught')}
{const {res}=run({twist:1});const j=(i,s,w,sd=[4,4,4,4])=>M.judge(i,{c:counts(s,w,{twist:1},0),sd,w:M.STEPS[i].k?0:2000,t:2e6},res,2000);
  assert(/no weight/.test(j(CENTRE,{k:1},0)));assert(/not look empty/.test(j(EMPTY,{x:.5,y:.5},2000)));assert(/too much/.test(j(CENTRE,{x:.5,y:.5},5000)));assert(/moved/.test(j(CENTRE,{x:.5,y:.5},2000,[900,4,4,4])));assert.strictEqual(j(CENTRE,{x:.5,y:.5},2000),null)}
{const r={0:{c:counts({k:1},0,{},0),sd:[4,4,4,4],w:0,t:1}};assert(/no weight/.test(M.judge(1,{c:counts({k:1},0,{},0),sd:[4,4,4,4],w:2000,t:2},r,2000)))}
assert(M.parseLine('QUADCAL w=2000.0 n=50 c=1.0,-2.0,3.0,4.0 sd=1.0,1.0,1.0,1.0'));assert.strictEqual(M.parseLine('running...'),null);
console.log('ALL OK');
