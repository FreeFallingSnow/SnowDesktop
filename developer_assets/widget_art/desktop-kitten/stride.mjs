import {bone,node,mesh,machine} from './rive.mjs'

// One full painting per view, all in a 1086 x 362 atlas. Branch the mesh
// below the belly so a bent wrist cannot drag the opposite leg across it.
// A matching copy of the hidden side is drawn behind the continuous skin.
export function stride(dir,skullWidth) {
    const controls=[]
    const bind=(name,id,prop,lo,hi,value)=>controls.push([name,id,prop,lo,hi,value])
    const root=node('Heading')
    bind('mirror',root,16,-1,1,1)
    bind('origin',root,13,0,240,0)
    const joints={}
    for(const name of ['head','neck','hip','tail','tip',...['f','F','h','H'].flatMap(
        leg=>[0,1,2,3].map(i=>leg+i))]) {
        const id=bone(name,root,0)
        joints[name]=id
        bind(name+'X',id,90,-32,272,120)
        bind(name+'Y',id,91,-32,232,100)
        bind(name+'A',id,15,-3.2,3.2,0)
    }
    function surface(name,visible=0) {
        const id=node(name,root)
        bind(name,id,18,0,1,visible)
        return id
    }
    const size=[1086,362]
    const layer=(parent,xs,ys,rest,weights,sx,sy,headWidth)=>{
        const names=Object.keys(rest)
        const guides=names.map(name=>[joints[name],rest[name][0]*sx,rest[name][1]*sy])
        // Measure the skull, not the sprite bounds (the tail changes both).
        // Fade the correction into the neck with the existing skin weights.
        const sample=(x,y)=>{
            if (headWidth) {
                const head=weights(x,y).find(([name])=>name==='head')
                if (head) {
                    const gain=(skullWidth/(headWidth*sx)-1)*head[1]/255
                    x+=(x-rest.head[0])*gain
                    y+=(y-rest.head[1])*gain
                }
            }
            return [x*sx,y*sy]
        }
        mesh(parent,0,xs,ys,sample,guides,(x,y)=>{
            const w=weights(x,y)
            return w.map(([name,k])=>[names.indexOf(name),k/255])
        },size)
    }
    const single=name=>[[name,255]]
    const mix=(a,b,t)=>{
        const v=Math.min(255,Math.max(0,Math.round(255*t)))
        return [[a,255-v],[b,v]]
    }
    const ramp=(value,stops,names)=>{
        const i=stops.findIndex(v=>value<v)
        if(i<0) return single(names.at(-1))
        if(!i) return single(names[0])
        return mix(names[i-1],names[i],(value-stops[i-1])/(stops[i]-stops[i-1]))
    }
    function limb(name,anchors) {
        return Object.fromEntries(anchors.map((p,i)=>[name+i,p]))
    }
    function flex(name,y,anchors) {
        // Spread the inside of a bend across adjacent bones, retaining
        // full weight at the foot so the supporting toes stay planted.
        const j=y<(anchors[1][1]+anchors[2][1])/2?1:2
        const distance=y-anchors[j][1]
        const radius=Math.min(18,(anchors[j+1][1]-anchors[j][1])*.44)
        if(Math.abs(distance)<radius) {
            const t=(distance+radius)/(2*radius)
            const a=Math.round(255*radius*(1-t)**2/(anchors[j][1]-anchors[j-1][1]))
            const b=Math.round(255*radius*t*t/(anchors[j+1][1]-anchors[j][1]))
            return [[name+(j-1),a],[name+j,255-a-b],[name+(j+1),b]]
        }
        return ramp(y,anchors.map(p=>p[1]),anchors.map((_,i)=>name+i))
    }
    const arm=[[180,201],[181,254],[174,301],[164,330]]
    const leg=[[339,199],[337,244],[358,281],[351,330]]
    const profile=surface('profile',1)
    const sx=.44,sy=.442
    const foreY=[223,238,251,262,278,293,306,319,332,353]
    const hindY=[221,239,251,262,272,284,300,318,330,352]
    for(const [name,anchors,xs,ys] of [
        ['f',arm,[124,148,169,192,207],foreY],
        ['h',leg,[318,338,355,375,392],hindY]]) {
        layer(profile,xs,ys,limb(name,anchors),(_,y)=>flex(name,y,anchors),sx,sy)
    }
    const side={head:[141,98],neck:[168,202],hip:[335,198],
        tail:[399,128],tip:[390,55],...limb('F',arm),...limb('H',leg)}
    function sideWeights(x,y) {
        if(x>=353 && y<=176) {
            const t=(x-353)/35+(150-y)/54
            if(t<1) return mix('hip','tail',t)
            return mix('tail','tip',(138-y)/65)
        }
        if(x>=306 && y<=104) return single('tip')
        if(y<=165 && x<226) return mix('head','neck',(y-137)/36)
        if(x<=216 && y>=190 && (x>=146 || y>222)) return flex('F',y,arm)
        if(x>=302 && y>=190) return flex('H',y,leg)
        return mix('neck','hip',(x-190)/123)
    }
    const xFore=[48,106,124,146,165,181,201,216]
    const xHind=[302,322,337,357,375,388,410,446]
    const top=[3,42,75,104,128,146,165,176,190,205,221,239,251,262]
    layer(profile,[...xFore,237,264,283,...xHind],top,side,sideWeights,sx,sy,148)
    layer(profile,xFore,foreY.slice(3),side,sideWeights,sx,sy)
    layer(profile,xHind,hindY.slice(3),side,sideWeights,sx,sy)

    function endView(rear) {
        const parent=surface(rear?'away':'toward')
        const center=rear?883:604
        const ground=rear?331:330
        const widths=rear?[40,33,28,29]:[44,32,26,25]
        const rows=rear?[195,246,287,ground]:[198,249,300,ground]
        const left=rear?'h':'F',right=rear?'H':'f'
        const anchors=sign=>rows.map((v,i)=>[center+sign*widths[i],v])
        const l=anchors(-1),r=anchors(1)
        const rest={head:[center,94],neck:[center,179],hip:[center,205],
            tail:[912,130],tip:[936,81],...limb(left,l),...limb(right,r)}
        const weights=(x,y)=>{
            if(rear && x>=895 && y<=166)
                return ramp(y,[78,127,183],['tip','tail','hip'])
            if(y<=185) return mix('head',rear?'hip':'neck',(y-111)/74)
            if(x===center) return single(rear?'hip':'neck')
            return flex(x<center?left:right,y,l)
        }
        // The far paws are narrower in perspective. Leave them behind the
        // belly instead of exposing them by shifting the near pair sideways.
        for(const [name,x] of [[rear?'f':'h',center-widths[3]],[rear?'F':'H',center+widths[3]]]){
            const base=x<center?l:r
            const behind=rear?surface(name+'Behind'):parent
            layer(behind,[x-27,x,x+27],[238,262,285,303,319,332,353],
                limb(name,base),(_,y)=>flex(name,y,base),.355,.39)
        }
        const L=[-87,-62,-44,-29,-13,-5].map(x=>center+x)
        const R=[5,13,29,44,62,87,101].map(x=>center+x)
        const draw=(xs,ys)=>layer(parent,xs,ys,rest,weights,.46,.422,rear?135:157)
        draw([...L,center,...R],[6,46,78,103,125,144,166,185,197,220,240,255,267])
        draw(L,[267,279,293,305,317,329,354])
        draw(R,[267,279,293,305,317,329,354])
    }
    endView(false)
    endView(true)
    // The sole is on the back of the raised foot, never on its planted edge.
    for(const leg of ['h','H']) {
        const pad=surface(leg+'Pad')
        mesh(pad,1,[60,87,115],[305,320,336],
            (x,y)=>[(x-87)*.385,(y-317)*.43],[[joints[leg+'3']]],()=>[[0,1]],[352,352])
    }
    machine(new URL('assets/stride.riv',dir),controls)
}
