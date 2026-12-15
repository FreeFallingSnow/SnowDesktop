import {bone, node, key} from './rive.mjs'
import {portrait, collar} from './portrait.mjs'

import {coat,plume} from './coat.mjs'

const {hypot,atan2,acos,PI}=Math
const standing=node('Standing'), facing=node('Facing',standing)
const nest=node('Curled')
coat('nest',{B:[nest,0,0]})
const carry=node('Lift')
const swing=node('Suspension',carry,114,80)
const joints={T:[146,145],H:[119,141],J:[145,132],N:[124,98],F:[99,90]}
const anchors={B:[swing,114,80]}
for (const [name,[x,y]] of Object.entries(joints))
    anchors[name]=[node(name,swing,x-114,y-80),x,y]
coat('lift',anchors)
const spine=bone('Spine',facing,76), rump=bone('Rump',spine,0,true)
const pelvis=bone('Pelvis',spine,0,true), chest=bone('Shoulder',spine,0)
const faceLayer=node('Expression'), turn=node('Yaw',faceLayer)
const head=bone('Head',turn,0), nape=node('Nape')
coat('nape',{B:[nape,0,0]})
const profile=node('Profile')
coat('profile',{B:[profile,0,0]})
const tail=[]
for (let i=0;i<10;i++) tail.push(bone('Tail '+i, i ? tail[i-1] : pelvis,9,i>0))
plume(tail,standing)

function foreleg(near) {
    const label=near?'Near fore':'Far fore'
    const arm=bone(label,chest,25), elbow=bone(label+' elbow',arm,34,true)
    const wrist=bone(label+' wrist',elbow,0,true)
    const guide=bone(label+' elbow tangent',elbow,0)
    coat('fore',{U:[arm,87,112,Math.PI/2],E:[guide,87,143,Math.PI/2],W:[wrist,87,174]},near,standing)
    return {arm,elbow,wrist,guide,near}
}

function hindleg(near) {
    const label=near?'Near hind':'Far hind'
    const femur=bone(label,pelvis,23)
    const knee=bone(label+' knee',femur,26,true), hock=bone(label+' hock',knee,18,true)
    const foot=bone(label+' foot',hock,0,true)
    const guide=bone(label+' thigh tangent',knee,0)
    coat(near?'body':'hind',{
        C:[chest,80,106],S:[spine,80,106],R:[rump,150,106],H:[pelvis,150,109],
        K:[guide,141,132],A:[hock,166,154,2.18],P:[foot,152,174]
    },near,standing)
    return {femur,knee,hock,foot,guide,near}
}
const farHind=hindleg(false), farFore=foreleg(false)
const nearHind=hindleg(true), nearFore=foreleg(true)
const bell=collar(chest)
const expression=portrait(head,faceLayer)

// Bones retain their lengths throughout a clip. The elbow folds backwards
// and the stifle forwards. Feet are measured at the pad centre, not the toe.
function limbs(k,leg,x,y,target) {
    const front=leg.arm!==undefined
    const [proximal,distal,a,b]=front ? [leg.arm,leg.elbow,25,34] : [leg.femur,leg.knee,23,26]
    const ox=front ? leg.near?5:-10 : leg.near?4:-10
    const oy=front?6:3
    // The hind paw folds under the haunch as the cat sits.
    const heel=front ? 0 : 2.23+.38*Math.min(1,Math.max(0,(50-(target[1]-y))/22))
    const dx=target[0]-x-ox-(front?0:18*Math.cos(heel))
    const dy=target[1]-y-oy-(front?0:18*Math.sin(heel))
    const d=hypot(dx,dy)
    if (d>a+b+.01 || d<Math.abs(a-b)) throw Error('Unreachable paw '+d)
    const dir=atan2(dy,dx)
    const sign=front ? -1 : 1
    const upper=dir+sign*acos(Math.min(1,(d*d+a*a-b*b)/(2*d*a)))
    const lower=dir-sign*acos(Math.min(1,(d*d+b*b-a*a)/(2*d*b)))
    k(proximal,{90:ox,91:oy,15:upper})
    k(distal,{15:lower-upper})
    k(leg.guide,{15:front ? dir-lower : -lower})
    if (front) k(leg.wrist,{15:-lower})
    else {
        k(leg.hock,{15:heel-lower})
        k(leg.foot,{15:-heel})
    }
}

export function pose(ms,p,flip) {
    const k=(id,attrs)=>key(ms,id,attrs)
    const [fx,fy,tilt,size]=p.face
    const mirror={13:flip?240:0,16:flip?-1:1}
    k(standing,{18:p.nest || p.hunt || p.lift ? 0 : 1})
    k(carry,{...mirror,18:p.lift ? 1 : 0})
    if (p.lift) {
        const a=p.sway
        k(swing,{15:a*.10})
        for (const [name,factor] of Object.entries({T:.26,H:.09,J:.06,N:.12,F:.17}))
            k(anchors[name][0],{15:factor*a})
    }
    k(nest,{18:p.nest ? 1 : 0,14:p.breath??0})
    k(faceLayer,{18:p.back || p.profile ? 0 : 1})
    k(profile,{13:fx,14:fy,15:flip?-tilt:tilt,16:flip?-1:1,18:p.profile ? 1 : 0})
    k(nape,{13:fx,14:fy,15:tilt,18:p.back ? 1 : 0})
    k(turn,mirror)
    k(head,{90:fx,91:fy,15:tilt,16:size,17:size})
    expression(k,p)
    if (p.nest || p.hunt || p.lift) return

    const {shoulder:[x,y],hip:[hx,hy],feet}=p
    k(facing,mirror)
    const angle=atan2(hy-y,hx-x)
    k(spine,{90:x,91:y,15:angle,89:hypot(hx-x,hy-y)})
    k(pelvis,{15:-angle})
    k(chest,{15:-angle})
    k(bell,{90:-12,91:-4,15:tilt*.8})
    limbs(k,farFore,x,y,feet[0])
    limbs(k,nearFore,x,y,feet[1])
    limbs(k,farHind,hx,hy,feet[2])
    limbs(k,nearHind,hx,hy,feet[3])
    tail.forEach((id,i)=>{
        const d=p.tail[i]-(i?p.tail[i-1]:0)
        k(id,i?{15:d}:{90:14,91:3,15:d})
    })
}
