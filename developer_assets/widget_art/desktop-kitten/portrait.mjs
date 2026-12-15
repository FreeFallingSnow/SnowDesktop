import {node,bone,mesh,path,oval} from './rive.mjs'

const ink=0x65341f
export function blend(i,t) {
    const w=Math.round(Math.max(0,Math.min(1,t))*255)/255
    return [[0,1-w],[i,w]]
}

export function portrait(root) {
    const faces=['Face','Profile','Nape'].map(name=>node(name,root))
    const head=bone('Skull',faces[0],0)
    const eye=[bone('Left eye',head,0),bone('Right eye',head,0)]
    const ears=[bone('Left ear',head,0),bone('Right ear',head,0)]
    const local=(x,y)=>[(x-134)*.48,(y-128)*.48]
    mesh(faces[0],0,[34,57,73,78,96,114,123,134,145,154,172,190,195,211,232],
        [35,66,86,107,120,125,144,164,169,187,218],local,
        [[head],[eye[0],...local(96,144)],[eye[1],...local(172,144)],
            [ears[0],...local(81,92)],[ears[1],...local(187,92)]],(x,y)=>{
            if (y<=107) return blend(x<134?3:4,Math.min((107-y)/30,(Math.abs(x-134)-14)/34))
            if (y>=125 && y<=164 && Math.abs(Math.abs(x-134)-38)<=18)
                return [[x<134?1:2,1]]
            return [[0,1]]
        })
    // The far eye and whiskers disappear around the cheek in profile.
    for (const [i,x] of [[1,384],[2,638]]) {
        const anchor=bone('Pivot',faces[i],0)
        mesh(faces[i],0,[x-99,x+99],[33,218],(u,v)=>[(u-x)*.48,(v-128)*.48],[[anchor]],()=>[[0,1]])
    }
    const fish=bone('Treat',head,22)
    path(fish,[[0,0],[4,-6,13,-6,17,-2],[23,-6],[23,6],[17,2],[12,6,4,6,0,0]],
        0xffc75c,ink,1.55)
    path(fish,[[4,2],[10,5,14,3,16,1],[13,5,7,5,4,2]],0xe37835)
    path(fish,[[11,-2],[13,-1,13,1,11,2]],null,0xb26030,1.2)
    oval(fish,5,-1,1.1,1.1,ink)

    const lids=eye.map((_,i)=>{
        const lid=node('Eyelid',head,(i?38:-38)*.48,16*.48)
        path(lid,[[-7,1],[-2.8,-2.7,3,-2.7,7,1]],null,ink,1.7)
        return lid
    })
    return (k,{ear=0,eyes:open=1,treat=0,bite=0,profile,back,turn=0})=>{
        const view=back?2:profile?1:0
        faces.forEach((f,i)=>k(f,{18:i===view?1:0}))
        k(fish,{90:1,91:21+1.3*bite,15:.39+.24*bite,16:Math.max(.02,treat),
            17:Math.max(.02,Math.sqrt(treat)),18:treat>0?1:0})
        for (const [i,s] of [[0,-1],[1,1]]) {
            k(ears[i],{90:s*53*.48,91:-36*.48,15:s*ear})
            k(eye[i],{90:s*38*.48,91:16*.48,17:Math.max(.015,open)})
            k(lids[i],{18:open<.2?1:0})
        }
        k(head,{90:-1.3*turn})
    }
}
