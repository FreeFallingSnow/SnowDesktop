import {bone, node, key} from './rive.mjs'
import {portrait, collar} from './portrait.mjs'

import {coat,plume} from './coat.mjs'

const {hypot,atan2,acos,PI}=Math
const facing=node('Facing')
const spine=bone('Spine',facing,76), rump=bone('Rump',spine,0,true)
const pelvis=bone('Pelvis',spine,0,true), chest=bone('Shoulder',spine,0)
const neck=bone('Neck',chest,37), head=bone('Head',neck,0,true)
const tail=[]
for (let i=0;i<10;i++) tail.push(bone('Tail '+i, i ? tail[i-1] : pelvis,9,i>0))
plume(tail)

function foreleg(near) {
    const label=near?'Near fore':'Far fore'
    const arm=bone(label,chest,32), elbow=bone(label+' elbow',arm,34,true)
    const wrist=bone(label+' wrist',elbow,0,true)
    const guide=bone(label+' elbow tangent',elbow,0)
    coat('fore',{U:[arm,87,112,Math.PI/2],E:[guide,87,143,Math.PI/2],W:[wrist,87,174]},near)
    return {arm,elbow,wrist,guide,near}
}

function hindleg(near) {
    const label=near?'Near hind':'Far hind'
    const femur=bone(label,pelvis,25)
    const knee=bone(label+' knee',femur,27,true), hock=bone(label+' hock',knee,18,true)
    const foot=bone(label+' foot',hock,0,true)
    const guide=bone(label+' thigh tangent',knee,0)
    coat(near?'body':'hind',{
        C:[chest,80,106],S:[spine,80,106],R:[rump,150,106],H:[pelvis,150,109],
        K:[guide,141,132],A:[hock,166,154,2.18],P:[foot,152,174]
    },near)
    return {femur,knee,hock,foot,guide,near}
}
const farHind=hindleg(false), farFore=foreleg(false)
const nearHind=hindleg(true), nearFore=foreleg(true)
const bell=collar(chest)
const expression=portrait(head)

// Two-link inverse kinematics. Flex the elbow behind the wrist. A small amount
// of foreshortening accounts for shoulder depth when viewed from the front.
function fore(k,leg,x,y,target) {
    const {arm,elbow,wrist,guide,near}=leg
    const ox=near?7:-10, oy=6
    const [px,py,roll=0]=target
    const vx=px-x-ox, vy=py-y-oy
    const d=hypot(vx,vy)
    const theta=atan2(vy,vx)+(vy<0&&vx<0?PI*2:0)
    const l=Math.max(d/2,Math.min(34,Math.max(11,d*.54)))
    const bend=acos(Math.min(1,d/(2*l)))
    k(arm,{90:ox,91:oy,15:theta-bend,89:l})
    k(elbow,{15:2*bend,89:l})
    const lift=Math.min(1,Math.max(0,(167-py)/17))
    const curl=lift*(theta+bend-PI/2)*.57
    k(wrist,{15:roll+curl-theta-bend})
    k(guide,{15:-bend})
}
function hind(k,leg,x,y,target) {
    const {femur,knee,hock,foot,guide,near}=leg
    const [px,py]=target
    const ox=near?5:-9, oy=3
    const vx=px-x-ox, vy=py-y-oy
    const heelX=vx+14+Math.max(0,45-vy)*.29, heelY=vy-Math.min(20,vy*.42)
    const kneeX=-16+.34*heelX, kneeY=Math.max(0,heelY*.56-3)
    const a=atan2(kneeY,kneeX), b=atan2(heelY-kneeY,heelX-kneeX)
    const c=atan2(vy-heelY,vx-heelX)
    const l1=hypot(kneeX,kneeY), l2=hypot(heelX-kneeX,heelY-kneeY), l3=hypot(vx-heelX,vy-heelY)
    k(femur,{90:ox,91:oy,15:a,89:l1})
    k(knee,{15:b-a,89:l2})
    k(hock,{15:c-b,89:l3})
    k(foot,{15:-c})
    k(guide,{15:-b})
}

export function pose(ms,p,flip) {
    const {shoulder:[x,y],hip:[hx,hy],face:[fx,fy,tilt,size],feet}=p
    const k=(id,attrs)=>key(ms,id,attrs)
    k(facing,{13:flip?240:0,16:flip?-1:1})
    const angle=atan2(hy-y,hx-x), span=hypot(hx-x,hy-y)
    k(spine,{90:x,91:y,15:angle,89:span})
    k(pelvis,{15:-angle})
    k(chest,{15:-angle})
    const aim=atan2(fy-y,fx-x)
    k(neck,{15:aim,89:hypot(fy-y,fx-x)})
    k(head,{15:tilt-aim,16:size,17:size})
    expression(k,p)
    k(bell,{90:-12,91:-4,15:tilt*.8})
    fore(k,farFore,x,y,feet[0])
    fore(k,nearFore,x,y,feet[1])
    hind(k,farHind,hx,hy,feet[2])
    hind(k,nearHind,hx,hy,feet[3])
    tail.forEach((id,i)=>{
        const d=p.tail[i]-(i?p.tail[i-1]:0)
        k(id,i?{15:d}:{90:14,91:3,15:d})
    })
}
