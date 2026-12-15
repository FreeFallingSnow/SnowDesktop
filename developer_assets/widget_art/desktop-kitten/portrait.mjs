import {node, bone, path, oval} from './rive.mjs'
import {coat} from './coat.mjs'

const ink=0x523127, milk=0xfffbec

export function portrait(head,faceLayer) {
    const ears=[bone('Far ear',head,20), bone('Near ear',head,20)]
    const nose=bone('Muzzle',head,0), brow=bone('Forehead',head,0)
    const eyes=[-20,11].map(x=>{
        const orbit=node('Orbit',head,x,1)
        const eye=node('Eye',orbit), lid=node('Lid',orbit)
        return {orbit,eye,lid}
    })
    coat('face',{
        H:[head,0,0], L:[ears[0],-21,-16], R:[ears[1],20,-16],
        M:[nose,-5,9], B:[brow,0,-25],
        F:[eyes[0].eye,-20,1], N:[eyes[1].eye,11,1],
        X:[eyes[0].orbit,-20,1], Y:[eyes[1].orbit,11,1]
    },true,faceLayer)
    const fish=bone('Treat',nose,22)
    path(fish,[[0,0],[4,-6,13,-6,17,-2],[23,-6],[23,6],[17,2],[12,6,4,6,0,0]],
        0xffc75c,ink,1.55)
    path(fish,[[4,2],[10,5,14,3,16,1],[13,5,7,5,4,2]],0xe37835)
    path(fish,[[11,-2],[13,-1,13,1,11,2]],null,0xb26030,1.2)
    oval(fish,5,-1,1.1,1.1,ink)
    for (const {lid} of eyes) path(lid,[[-5.8,1],[-3,-2.5,3,-2.5,5.8,1]],null,ink,2)
    // Yaw moves the muzzle further than the brow. The far eye narrows as it
    // goes around the cheek. Keep the same ears and markings through the turn.
    return (k,{turn=0,ear=0,eyes:open=1,treat=0,bite=0})=>{
        k(fish,{90:0,91:5,15:.42+.23*bite,16:Math.max(.02,treat),17:Math.max(.02,Math.sqrt(treat)),18:treat>0 ? 1 : 0})
        k(ears[0],{90:-21+2*turn,91:-16+2*turn,15:-ear+.08*turn,16:1-.18*turn})
        k(ears[1],{90:20-5*turn,91:-16,15:ear-.13*turn})
        k(nose,{90:-5-12*turn,91:9-.6*turn})
        k(brow,{90:-7*turn,91:-25+turn})
        eyes.forEach(({orbit,eye,lid},i)=>{
            k(orbit,{13:i ? 11-12*turn : -20-6*turn,16:i ? 1 : 1-.26*turn})
            k(eye,{17:Math.max(.04,open),18:open>.36 ? 1 : 0})
            k(lid,{18:open>.36 ? 0 : 1})
        })
    }
}

export function collar(chest) {
    path(chest,[[-21,-14],[-7,-10,9,-13,17,-21],[20,-15],[12,-7,-8,-3,-22,-8]],0xc33b32,ink,1.8)
    path(chest,[[-17,-12],[-10,-10,-6,-11,-2,-11]],null,0xff7761,1.55)
    const bell=bone('Bell',chest,9)
    oval(bell,0,0,5.8,6.2,0xffb125,ink,1.6)
    oval(bell,-1,-1.4,4.2,3.6,0xffda67)
    oval(bell,-2,-2,1.6,1.3,milk)
    oval(bell,0,1.4,1.3,1.3,ink)
    path(bell,[[0,2],[0,5]],null,ink,1.2)
    return bell
}
