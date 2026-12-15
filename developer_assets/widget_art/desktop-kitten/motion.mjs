import {writeFileSync, mkdirSync} from 'node:fs'
import {pose} from './anatomy.mjs'
import {save} from './rive.mjs'

const {cos,sin,PI}=Math
const curl=[1.14,1,.7,.3,.03,-.18,-.39,-.57,-.82,-1.34]
const low=[.55,.36,.08,-.27,-.71,-1.02,-1.3,-1.46,-1.78,-2.08]
const sit={shoulder:[95,98],hip:[136,143],face:[83,60,-.07,1.06],
    feet:[[74,170],[99,174],[124,167],[133,173]],tail:curl}
const loaf={shoulder:[81,145],hip:[143,143],face:[65,117,-.09,1.1],
    feet:[[53,164],[72,168],[132,161],[129,168]],tail:low}
const ready={shoulder:[89,128],hip:[148,116],face:[57,107,-.08,.99],
    feet:[[54,169],[78,174],[139,167],[158,174]],tail:low,turn:1}
const hang={shoulder:[99,99],hip:[138,126],face:[85,63,-.08,1.04],
    feet:[[77,166],[106,169],[134,171],[156,178]],tail:[.88,1,1.13,1.21,1.16,.35,-.55,-1.14,-1.64,-2]}
function transition(a,b,t) {
    const u=t*t*(3-2*t)
    const mix=(x,y)=>Array.isArray(x) ? x.map((v,i)=>mix(v,y[i])) : x+(y-x)*u
    const defaults={turn:0}
    const value={}
    for (const name of Object.keys({...defaults,...a,...b}))
        value[name]=mix(a[name]??defaults[name],b[name]??defaults[name])
    // Replant one diagonal pair at a time instead of dragging four planted feet.
    const shift=(index)=>smooth((t-(index===1 || index===2 ? .43 : .06))/.50)
    value.feet=a.feet.map((p,i)=>{
        const w=shift(i), end=b.feet[i]
        return [p[0]+(end[0]-p[0])*w,p[1]+(end[1]-p[1])*w-7*sin(PI*w)]
    })
    return value
}
function breathe(base,t) {
    const a=sin(2*PI*t)
    const [x,y,r,s]=base.face
    return {...base,shoulder:[base.shoulder[0],base.shoulder[1]-a*1.2],
        face:[x+.6*a,y-1.9*a,r+.018*a,s],ear:a*.046,
        tail:base.tail.map((v,i)=>v+.20*(i/8)**2*sin(2*PI*t-i*.4))}
}
function chew(base,t) {
    const [x,y,r,s]=base.face
    const bite=sin(PI*t)**2
    return {...base,face:[x-4*bite,y+8*bite,r+.1*bite,s],eyes:1-bite,ear:.07*bite}
}
function smooth(x) {
    const t=Math.min(1,Math.max(0,x))
    return t*t*(3-2*t)
}
function pulse(t,a,b,c,d) { return smooth((t-a)/(b-a))*(1-smooth((t-c)/(d-c))) }
function bat(t,high=false) {
    const far=t>=.54
    const u=far?(t-.54)/.46:t/.54
    // Settle on the supporting foot before sweeping the other paw forward.
    // The head tracks the prey while the scapula reaches, then the wrist folds.
    const load=pulse(u,0,.18,.19,.38)
    const push=pulse(u,.2,.45,.54,.89)
    const shift=pulse(u,.12,.4,.55,.94)
    const lift=pulse(u,.16,.37,.49,.82)
    const recover=pulse(u,.53,.71,.77,.97)
    const feet=ready.feet.map(p=>[...p,0])
    const foot=feet[far?0:1]
    foot[0]+=(far?-35:-50)*push-6*recover
    foot[1]-=(high?61:25)*lift+10*recover
    foot[2]=.38*load-.08*push+.22*recover
    return {...ready,feet,
        shoulder:[89+3*load-10*shift,128+5*load-(high?17:3)*shift],
        hip:[148+3*load-5*shift,116-2*load+(high?12:1)*shift],
        face:[57+3*load-5*shift,107+4*load-(high?28:4)*shift,
            -.08-.08*load+(high?.34:0)*shift,.99],
        tail:low.map((v,i)=>v+.25*(i/9)*sin(t*4*PI-.18*i)*sin(t*PI))}
}
// One stride spans 92 design units. The paw moves at exactly the opposite
// velocity to the window throughout stance, then folds up during swing.
function trot(t) {
    function foot(x,y,phase,lift) {
        const u=(t+phase)%1
        if (u<=.5) return [x+92*(u-.25),y]
        const swing=(u-.5)*2
        return [x+23*cos(PI*swing),y-lift*sin(PI*swing)**2]
    }
    const wave=cos(4*PI*t), arch=sin(4*PI*t)
    return {shoulder:[82+arch,116+2.2*wave],hip:[151-arch,112+2.6*cos(4*PI*t+.72)],
        face:[53+arch,92+1.6*wave,-.06+.02*arch,.96],turn:1,
        feet:[foot(69,169,.5,15),foot(79,174,0,19),foot(140,168,.07,18),foot(151,174,.57,19)],
        tail:[-.14,-.22,-.38,-.56,-.77,-.92,-1.08,-1.25,-1.47,-1.84].map((v,i)=>v+.13*sin(4*PI*t-.32*i))}
}

const dir=new URL('../../workshop_widgets/desktop-kitten/',import.meta.url)
const clips={}
let start=0
function clip(name,duration,steps,fn,mirror=true) {
    clips[name]={start,duration}
    for (const flip of mirror?[false,true]:[false]) {
        if (flip) clips[name].right=start
        for (let j=0;j<=steps;j++) pose(start+Math.round(j*duration/steps),fn(j/steps),flip)
        start+=duration+10
    }
}
clip('loaf',3400,8,t=>breathe(loaf,t),false)
clip('doze',200,2,t=>({...loaf,eyes:1-t}),false)
clip('nibble',340,6,t=>chew(loaf,t),false)
clip('sit',3600,8,t=>breathe(sit,t))
clip('blink',180,2,t=>({...sit,eyes:1-t}))
clip('eat',340,6,t=>chew(sit,t))
clip('pat',940,8,t=>{
    const lean=sin(t*PI)
    return {...sit,shoulder:[95-3*lean,98-1.5*lean],
        face:[83-5*lean,60-3*lean,-.07-.11*lean,1.06],
        ear:.14*lean,eyes:Math.max(0,1-3*lean),
        tail:curl.map((v,i)=>v-.35*lean*(i/9)**2)}
})
clip('rise',470,8,t=>transition(loaf,sit,t))
clip('land',360,8,t=>transition(hang,sit,t))
clip('crouch',380,10,t=>transition(sit,ready,t))
clip('held',800,4,t=>breathe(hang,t))
clip('ready',420,4,t=>breathe(ready,t))
clip('bat',1060,28,bat)
clip('reach',1060,28,t=>bat(t,true))
clip('trot',800,24,trot)
clip('wake',320,6,t=>transition(loaf,ready,t))
clip('brakeNear',180,4,t=>transition(trot(.25),ready,t))
clip('brakeFar',180,4,t=>transition(trot(.75),ready,t))
mkdirSync(new URL('assets/',dir),{recursive:true})
save(new URL('assets/marmalade.riv',dir),start)
const rows=Object.entries(clips).map(([name,c])=>'    '+name+' = {start = '+c.start+
    ', duration = '+c.duration+(c.right?', right = '+c.right:'')+'},')
writeFileSync(new URL('modules/clips.lua',dir),'-- Generated by developer_assets/widget_art/desktop-kitten/motion.mjs\nreturn {\n'+rows.join('\n')+'\n}\n')
