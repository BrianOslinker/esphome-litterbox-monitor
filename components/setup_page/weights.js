// The first weights: empty box, lid and cats. Packed into page.html unless `weights: false`.

/*LOGIC*/
function lidFrom(on,off){
  const g=Math.round((on-off)*10)/10;
  return g<20?{error:'No lid came off.'}:g>2000?{error:'That was more than a lid.'}:{g};
}
function typedBox(text){
  const g=grams(text);
  return g>=500&&g<=5000?{g}:{error:'Type the empty box’s weight in grams, from 500 to 5,000 g.'};
}
function typedLid(text){
  const g=grams(text);
  return g===0||(g>=20&&g<=2000)?{g}:{error:'Type the lid’s weight in grams, from 20 to 2,000 g, or 0 for no lid.'};
}
/** What to ask before `g` replaces the stored empty box weight, or null */
function boxQuestion(g,stored){
  const n=v=>Math.round(v).toLocaleString('en-US');
  return stored>0&&Math.round(g)-Math.round(stored)>=300?n(g)+' g is much more than the '+n(stored)+' g stored. Is the box really empty?':null;
}
/** What to ask when the lid weighs about as much as the whole box, or null */
function lidQuestion(g,boxG){
  const n=v=>Math.round(v).toLocaleString('en-US');
  return boxG>0&&g>=.8*boxG?'The lid reads '+n(g)+' g, about as much as the whole box ('+n(boxG)+' g). Did you take only the lid off?':null;
}
/** Kilograms */
const holding=(withCat,without)=>Math.round((withCat-without)*100)/100;
/** {kg}, 0 for an empty field, or {error} */
function catWeight(text){
  if(!String(text).trim())return {kg:0};
  const kg=Math.round(grams(text)*100)/100;
  if(kg>=1&&kg<=20)return {kg};
  return {error:kg>100?'Type the weight in kilograms, 1 to 20. This looks like grams.':'A cat’s weight is 1 to 20, in kilograms.'};
}
/** Pairs within 10 % of each other, which the box may take for one another */
const mixUps=cats=>cats.flatMap((a,i)=>cats.slice(i+1).filter(b=>a.kg>0&&b.kg>0&&Math.abs(a.kg-b.kg)<=.1*Math.max(a.kg,b.kg)).map(b=>[a,b]));
/** Forgets what was typed and not saved on one step ('box', 'lid', 'cats'), or on all three */
function dropDrafts(draft,step){
  const keys={box:/^box$/,lid:/^lid$/,cats:/^(cat|with|without)\d/}[step]||/^(box|lid)$|^(cat|with|without)\d/;
  for(const k of Object.keys(draft))if(keys.test(k))delete draft[k];
}
/*END LOGIC*/

const NO_CAT_WEIGHT='Visits by this cat won’t be counted until it has a weight.';

/** POSTs a weight; false if the box didn't say in time that it is in flash. */
async function store(name,q){
  setBusy('Saving…');
  const a=await read();
  const code=await post(name,q);
  if(code===409){
    if(!(await read()).held)throw 'Nothing was saved.';
    throw 'The box didn’t take it: it is busy, or the weight on the plate moved. It wasn’t saved. Try again.';
  }
  if(code&&code!==200)throw 'The box refused that. It wasn’t saved.';
  const b=await waitFor(x=>x.boot!==a.boot||x.saved>a.saved,15000);
  if(b&&b.boot!==a.boot)throw 'The box restarted, so take it as not saved.';
  return !!b;
}
async function storeSure(name,q){
  if(!await store(name,q))throw 'The box didn’t confirm it, so take it as not saved. Try again.';
}
/** What is on the plate, measured, in g */
async function weigh(){
  const c=await measure(c=>moving(c,st.cal.per_kg));
  return (c.mean-st.cal.zero)*1000/st.cal.per_kg;
}
/** measured: 1 weighed here, 0 typed. Asks first about one as heavy as the box. */
async function saveLid(g,measured,sure){
  const ask=!sure&&lidQuestion(g,st.box_g);
  S.askLid=ask?{g,measured,text:ask}:null;
  if(ask){go('lid');return say(ask)}
  await storeSure('lid',{g});
  S.did.lid=true;delete S.draft.lid;
  go(after('lid'),null,g?'Lid: '+inGrams(Math.round(g))+' saved.':'No lid saved.');
}
const skip=id=>{dropDrafts(S.draft,id);S.askBox=S.askLid=null;go(after(id))};

optional('box','Empty box','Weigh the empty box',()=>{
  /** measured: 1 weighed here, 0 typed. Asks first; nothing is sent until "Yes". */
  const use=async(g,measured,sure)=>{
    const ask=!sure&&boxQuestion(g,st.box_g);
    S.askBox=ask?{g,measured,text:ask}:null;save();
    if(ask)return say(ask);
    await storeSure('box',{g,measured});
    S.did.box=true;delete S.draft.box;
    if(measured)S.deep=S.fresh=true;
    S.askLid=null;
    go('lid',null,'Empty box: '+inGrams(Math.round(g))+' saved.');
  };
  const measured=()=>run(async()=>{
    S.askBox=null;
    const g=Math.round(await weigh()*10)/10;
    if(!(g>=500&&g<=5000))throw 'It reads '+Math.round(g)+' g, and an empty box weighs 500 to 5,000 g. Is it on the plate, and empty? Nothing was saved.';
    await use(g,1);
  });
  const typed=()=>{
    const r=typedBox(val('box'));
    run(async()=>{
      if(r.error)throw r.error;
      await use(r.g,0);
    });
  };
  const ask=S.askBox;
  if(ask)return [text(ask.text,'msg'),live(),
    el('div',{class:'act'},button('Yes, use it',()=>run(()=>use(ask.g,ask.measured,true)),'go'),
      ask.measured?button('Measure again',measured):button('Type it again',()=>{S.askBox=null;go('box')}),
      button('No, skip this',()=>skip('box')))];
  return [text('Put the clean, empty box on, with its lid.'),
    text('Litter already in it? Type the weight, or skip this until the next deep clean.'),
    st&&st.box_g?text('Stored now: '+Math.round(st.box_g)+' g','dim'):null,
    live(),
    el('div',{class:'act'},button('Measure',measured,'go')),
    el('div',{class:'row'},field('box','Or type its weight, in grams',''),button('Use this',typed)),
    el('div',{class:'act'},button('Skip',()=>skip('box')))];
});

optional('lid','Lid','Do you take a lid off to scoop?',()=>{
  const typed=()=>{
    const r=typedLid(val('lid'));
    run(async()=>{if(r.error)throw r.error;await saveLid(r.g,0)});
  };
  const ask=S.askLid;
  if(ask)return [text(ask.text,'msg'),
    el('div',{class:'act'},button('Yes, use it',()=>run(()=>saveLid(ask.g,ask.measured,true)),'go'),
      button(ask.measured?'Measure again':'Type it again',()=>{S.askLid=null;go(ask.measured?'lidon':'lid')}),
      button('No, skip this',()=>skip('lid')))];
  return [S.deep?text('If this was a deep clean, note it in the app: this page doesn’t.','msg'):null,
    st&&st.lid_g!=null?text('Stored now: '+Math.round(st.lid_g)+' g','dim'):null,
    el('div',{class:'act'},button('Yes, weigh the lid',()=>go('lidon'),'go'),button('No lid',()=>run(()=>saveLid(0)))),
    el('div',{class:'row'},field('lid','Or type the lid’s weight, in grams',''),button('Use this',typed)),
    el('div',{class:'act'},button('Skip',()=>skip('lid')))];
});

optional('cats','Cats','Your cats’ weights',()=>{
  const cats=st&&st.cats||[],hints={},warning=el('p',{class:'msg',role:'status',hidden:''});
  const typed=c=>S.draft['cat'+c.slot]??(c.kg?String(c.kg):'');
  const warn=()=>{
    const now=cats.map(c=>({name:c.name,kg:catWeight(typed(c)).kg||0}));
    cats.forEach(c=>{hints[c.slot].hidden=!!typed(c).trim()});
    const t=mixUps(now).map(([a,b])=>a.name+' and '+b.name+' weigh nearly the same: the box may mix them up.').join(' ');
    warning.hidden=!t;
    if(warning.textContent!==t)warning.textContent=t;
  };
  const rows=cats.map(c=>{
    const id='cat'+c.slot,weight=field(id,c.name+', in kilograms',c.kg?String(c.kg):'');
    const result=el('p',{class:'dim',role:'status'});
    const subtract=()=>{
      const r=catWeight(String(holding(grams(val('with'+c.slot)),grams(val('without'+c.slot)))));
      result.textContent=r.kg?c.name+': '+r.kg+' kg':'Type both weights in kilograms. The difference has to be 1 to 20.';
      if(!r.kg)return;
      $('#'+id).value=S.draft[id]=String(r.kg);save();warn();
    };
    weight.addEventListener('input',warn);
    hints[c.slot]=text(NO_CAT_WEIGHT,'dim');
    return el('div',{class:'cat'},weight,hints[c.slot],
      el('details',null,el('summary',null,'Weigh yourself holding '+c.name+', then without'),
        el('div',{class:'row'},field('with'+c.slot,'Holding the cat, kg',''),field('without'+c.slot,'Without, kg',''),button('Subtract',subtract,null,'sub'+c.slot)),
        result));
  });
  const saveAll=()=>{
    const all=cats.map(c=>Object.assign({cat:c},catWeight(typed(c))));
    run(async()=>{
      const bad=all.find(r=>r.error);
      if(bad)throw bad.cat.name+': '+bad.error;
      let waiting=false,sent=false;
      S.unkept=S.unkept||{};
      for(const {cat,kg} of all){
        if(Math.round(kg*100)===Math.round(cat.kg*100)&&!S.unkept[cat.slot])continue;
        const q={slot:cat.slot,kg};
        // Behind one that waits for a visit to end, saved can't rise for the next.
        if(!waiting&&!await store('cat',q)){
          // In use but not in flash, or waiting for a visit to end.
          const now=st.cats.find(c=>c.slot===cat.slot);
          if(Math.round(now.kg*100)===Math.round(kg*100)){S.unkept[cat.slot]=true;save();throw cat.name+': the box is using it, but couldn’t store it, so a restart would lose it.'}
          waiting=true;
        }
        else if(waiting&&await post('cat',q)!==200)throw cat.name+': the box didn’t take it. It wasn’t saved.';
        delete S.unkept[cat.slot];sent=true;
      }
      for(const c of cats)delete S.draft['cat'+c.slot];
      if(sent){S.did.cats=true;S.waiting=waiting}
      go(after('cats'),waiting?'The cats’ weights aren’t stored yet. If a cat is in the box, they are stored when it has left.':null);
    });
  };
  warn();
  return [text('Type each weight, from 1 to 20 kg.'),...rows,warning,
    el('div',{class:'act'},button('Save the weights',saveAll,'go'),button('Skip',()=>skip('cats')))];
});

/** The lid is weighed on its own two screens. */
function lidStep(id,title,say,action){
  STEPS.push({id,as:'lid',title,view:()=>[text(say),live(),
    el('div',{class:'act'},button('Measure',()=>run(action),'go'))]});
}
lidStep('lidon','Put the box on with its lid','Then let go.',async()=>{
  S.lidOn=await weigh();
  go('lidoff');
});
lidStep('lidoff','Take only the lid off','Leave the box where it is, then let go.',async()=>{
  const r=lidFrom(S.lidOn,await weigh());
  if(r.error)return go('lidon',r.error+' Put the lid back on and measure both again.');
  await saveLid(r.g,1);
});
