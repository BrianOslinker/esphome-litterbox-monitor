// The calibration steps of a box with one HX711; packed into page.html.

/*LOGIC*/
const CORNERS=['front left','front right','back left','back right'];
/** A capture in whole grams above the empty-plate reading `zero` */
const cornerGrams=(c,zero,perKg)=>Math.round((c.mean-zero)*1000/perKg);
/** Half the typed weight, or 250 g without one; 1 kg at most, as the object used here may be another one */
const noWeight=(g,typed)=>g<Math.min(knownWeight(typed||'').g/2||250,1000);
/** Readings belong to one calibration, one run of the box and one hold */
const cornersHold=(cn,state)=>!!cn&&state.held&&cn.boot===state.boot&&cn.gen===state.gen;
/** The first corner without a reading; 4 once all have one */
const nextCorner=g=>{const i=g.indexOf(null);return i<0?4:i};
/** What the check starts from right after Save, or null */
const emptyAfterSave=(sent,zero,state)=>mine(sent,state)&&zero!=null?{zero,g:[null,null,null,null],i:0,boot:state.boot,gen:state.gen}:null;
/** kind: 'agree' up to 1 % of the average (10 g at least), 'changed' over 20 % (not the same weight), else 'off' */
function cornerResult(g){
  const avg=(g[0]+g[1]+g[2]+g[3])/4,max=Math.max(...g),min=Math.min(...g),lo=g.indexOf(min),hi=g.indexOf(max);
  const diff=max-min,limit=Math.max(10,Math.round(avg/100));
  const kind=diff<=limit?'agree':diff>.2*avg?'changed':'off',odd=max-avg>avg-min?hi:lo;
  // alone: how far the odd one is from the average of the other three, when those agree among themselves
  const rest=g.filter((_,i)=>i!==odd),off=Math.round(g[odd]-(rest[0]+rest[1]+rest[2])/3);
  const alone=kind==='off'&&Math.max(...rest)-Math.min(...rest)<=limit&&Math.abs(off)>limit?off:null;
  return {kind,diff,limit,lo,hi,odd,alone};
}
/*END LOGIC*/

/** A step with a Measure button. */
function measureStep(say,extra,action){
  return [text(say),extra,live(),
    el('div',{class:'act'},button('Measure',()=>run(action),'go'),
      button('Start again',restart),stopButton())];
}

STEPS.push({id:'start',title:'Your weight',view(){
  const begin=()=>{
    const typed=val('w');
    run(async()=>{
      const w=knownWeight(typed);
      if(w.error)throw w.error;
      await start();
      const kept=keptReading(S,st);
      S=Object.assign(fresh_(typed),keeps(S),kept);
      go(kept.zero?'weight':'empty');
    });
  };
  return [text('You need one thing whose weight you know exactly. About 2 kg or more is best. A wrong number here makes every reading wrong.'),
    st&&st.known&&st.doubt?[text('The box isn’t sure what is on it, so scoops and refills don’t count yet. Put the box back as it should stand, or wait until a cat has been.','msg'),
      el('div',{class:'act'},button('The box is standing as it should',()=>run(async()=>{await start();go('back')})))]:null,
    st&&st.known?text('This scale is already calibrated. Nothing changes until you press Save.','msg'):null,
    field('w','What your weight weighs, in grams',S.g),
    text('Visits aren’t recorded while this page is in use.'),
    S.zero?text('The empty plate is measured already.'):null,
    el('div',{class:'act'},button(S.zero?'Continue':'Start',begin,'go'),st&&ownHold(S,st)&&stopButton())];
}});

STEPS.push({id:'empty',part:'cal',label:'Empty plate',title:'Take everything off the plate',
  done:()=>!!(S.zero||S.cal||S.did.cal),
  view:()=>measureStep('Box, lid and litter too. Then let go.',null,async()=>{
    // Judged with the weight on, by calibration(): the scale may have no grams yet, or wrong ones.
    const c=await measure(()=>false);
    S.zero=c;S.boot=c.boot;S.gen=c.gen;S.cal=null;
    go('weight');
  })});

STEPS.push({id:'weight',part:'cal',label:'Known weight',title:'Put the known weight on the plate',
  done:()=>!!(S.cal||S.did.cal),
  view:()=>measureStep('In the middle, then let go.',null,async()=>{
    const g=knownWeight(S.g).g;
    const c=await measure(c=>calibration(S.zero,c,g).error===MOVING&&calibration(S.zero,c,g).redo==='loaded');
    if(stale(S,c))return;
    const r=calibration(S.zero,c,g);
    if(r.redo==='zero'){S.zero=null;return go('empty',r.error+' Take the weight off and measure the empty plate again.')}
    if(r.error)throw r.error;
    S.cal=r;
    go('off');
  })});

STEPS.push({id:'off',part:'cal',label:'Off again',title:'Take the weight off again',
  done:()=>!!(S.did.cal||S.step==='save'),
  view:()=>measureStep('Leave the plate empty, then let go. This shows that nothing slipped.',null,async()=>{
    const c=await measure(c=>moving(c,S.cal.per_kg));
    if(stale(S,c))return;
    const z=zeroCheck(S.cal,c);
    if(z.ok)S.off=c.mean;
    if(!z.ok)throw 'With nothing on it, it should read 0 g, but it reads '+Math.round(z.g)+' g. Take everything off and measure again. If it stays, press Start again.';
    go('save');
  })});

STEPS.push({id:'save',title:'Save the calibration',view(){
  const ch=change(S.zero&&S.zero.was,S.cal.per_kg);
  return [text('Using '+inGrams(grams(S.g))+' as your weight.'),
    ch==null?text('The readings are good. This is the first calibration.'):
      ch>5?text('This differs from the old calibration by '+ch.toFixed(1)+' %. Check the weight you typed and the wiring. You can still save.','msg'):
      text('The readings are good. It differs from the old calibration by '+ch.toFixed(1)+' %.'),
    el('div',{class:'act'},button('Save',()=>run(saveCal),'go'),button('Start again',restart),stopButton())];
}});

// The guided corner check. S.cn: {zero: the empty plate, g: grams or null for each of CORNERS,
// i: the corner shown (4: the result), boot, gen}. Without it the empty plate is measured first.
const inGrams=g=>g.toLocaleString('en-US')+' g';
const Corner=i=>CORNERS[i][0].toUpperCase()+CORNERS[i].slice(1);
const noReadings=()=>[null,null,null,null];
const cornerAt=()=>S.cn?S.cn.i:-1;
const ANY_WEIGHT='Any steady object of about 2 kg will do.';
const HAVE_WEIGHT='Have a steady object of about 2 kg ready.';
const NEVER_SETTLES='It keeps moving. Check that nothing touches the plate. If it still never settles, the stored calibration may be wrong: press “Stop: put the box back”, then calibrate again.';
function showCorner(i){S.cn.i=i;S.info=note=null;save();draw()}

/** The plate from above. `at`: the corner with the weight. `end`, on the result: {bad: the corner to
 *  check, or null}, and each square can be measured again. While measuring, the text beside it says
 *  the same, so screen readers skip it. */
function plate(g,at,end){
  return el('div',{'aria-hidden':end?null:'true'},el('div',{class:'plate'},[2,3,0,1].map(i=>{
    const bad=end&&i===end.bad;
    return el('div',{class:i===at?'here':bad?'bad':null},el('span',null,(i+1)+'. '+Corner(i)),
      el('span',null,i===at?'● Weight here':g[i]!=null?(bad?'⚠\uFE0E ':'✓ ')+inGrams(g[i]):'○'),
      end&&el('button',{type:'button',id:'b-again-'+i,'aria-label':'Measure again: '+CORNERS[i]+', '+inGrams(g[i])+(bad?', check this one':''),
        onclick:()=>showCorner(i)},'Measure again'));
  })),el('p',{class:'front'},'FRONT (you stand here)'));
}
async function measureEmpty(){
  let c;
  try{c=await measure(c=>moving(c,st.cal.per_kg))}catch(e){throw e===MOVING?NEVER_SETTLES:e}
  S.cn={zero:c.mean,g:noReadings(),i:0,boot:c.boot,gen:c.gen};S.saved=false;S.info=null;save();
}
async function measureCorner(){
  const i=cornerAt(),c=await measure(c=>moving(c,st.cal.per_kg));
  // Calibrated meanwhile: check() drops the readings and says so.
  if(!cornersHold(S.cn,st))return;
  const g=cornerGrams(c,S.cn.zero,st.cal.per_kg);
  if(noWeight(g,S.g))throw 'No weight seen. Put the weight on the corner.';
  S.cn.g[i]=g;S.cn.i=nextCorner(S.cn.g);S.saved=false;S.info=null;save();
}
const savedNote=()=>S.saved?text('The calibration is saved.','msg'):null;
const cornerLeave=()=>[button('Skip',()=>go(after('corners'))),stopButton()];
function emptyScreen(){
  return [savedNote(),
    text((S.saved?'Optional: check the corners. ':'')+'Box, lid and litter too. Then let go.'),
    text(HAVE_WEIGHT),live(),
    el('div',{class:'act'},button('Measure',()=>run(measureEmpty),'go'),cornerLeave())];
}
function cornerScreen(i){
  const g=S.cn.g,sofar=CORNERS.map((n,k)=>g[k]==null?null:n+' '+inGrams(g[k])).filter(Boolean);
  return [savedNote(),
    text((S.saved?'Optional: check the corners. ':'')+'Use the same weight at every corner, with nothing else on the plate. Then let go.'),
    i?null:text(ANY_WEIGHT),
    plate(g,i),sofar.length?text('Measured so far: '+sofar.join(', ')+'.','sr'):null,
    live(),
    el('div',{class:'act'},button('Measure',()=>run(measureCorner),'go'),
      i?button('Back to the previous corner',()=>showCorner(i-1)):
        button('Measure the empty plate again',()=>{S.cn=null;note=null;save();draw()}),
      cornerLeave())];
}
function cornerEnd(){
  const g=S.cn.g,r=cornerResult(g),changed=r.kind==='changed';
  const check='check the foot and cell at the '+CORNERS[r.odd]+' first, and that nothing touches the plate.';
  const verdict=r.alone!=null?Corner(r.odd)+' reads '+inGrams(Math.abs(r.alone))+(r.alone<0?' less':' more')+' than the other corners. More than '+inGrams(r.limit)+' apart: '+check:
    r.kind==='agree'?'The corners agree: '+inGrams(r.diff)+' between the heaviest and the lightest (limit '+inGrams(r.limit)+').':
    changed?Corner(r.odd)+' reads '+inGrams(g[r.odd])+', very different from the others. Was the weight changed or moved off? Measure that corner again. If it reads the same again, check the foot and cell there.':
    Corner(r.lo)+' is the lightest and '+CORNERS[r.hi]+' the heaviest, '+inGrams(r.diff)+' apart (limit '+inGrams(r.limit)+'). C'+check.slice(1);
  return [text(verdict,'msg'),plate(g,null,{bad:r.kind==='agree'?null:r.odd}),live(),
    el('div',{class:'act'},button('Done',()=>{S.did.corners=true;go(after('corners'))},'go'),
      button('Check again',()=>{S.cn.g=noReadings();showCorner(0)}),stopButton())];
}
const cornerTitle=()=>{const i=cornerAt();return i<0?'Take everything off the plate':i<4?'Put the weight at the '+CORNERS[i]+' corner':'Corner check'};
optional('corners','Corners',cornerTitle,()=>{const i=cornerAt();return i<0?emptyScreen():i<4?cornerScreen(i):cornerEnd()});
// Each corner is a new screen: the heading takes the focus.
STEPS[STEPS.length-1].sub=cornerAt;
