import {bone,node,mesh,machine} from './rive.mjs'

// Leg joints are projected in Lua. A ring of vertices follows the orientation
// of each joint, with overlapping weights either side of the bend.
export function stride(dir) {
    const controls=[]
    const bind=(name,id,prop,low,high,initial)=>controls.push([name,id,prop,low,high,initial])
    const pivot=(name,parent)=>{
        const id=bone(name,parent,0)
        bind(name+'X',id,90,-32,272,120)
        bind(name+'Y',id,91,-32,232,100)
        bind(name+'A',id,15,-3.2,3.2,0)
        return id
    }
    const facing=node('Direction')
    bind('mirror',facing,16,-1,1,1)
    bind('origin',facing,13,0,240,0)
    const bindings=new Map()
    function leg(name,front,repeat=false) {
        const xs=front?[346,397,470]:[571,658,735]
        const rows=front?[83,144,224]:[81,127,171,225]
        const axis=front?[415,406,393]:[659,643,659,617]
        const rest=front?[0,25,59]:[0,23,49,67]
        const layer=node(name+' depth',facing)
        bind(name+(repeat?'Near':'Far'),layer,18,0,1,0)
        // Give the ring centre to the joint chain. Retain a short rest
        // offset for rounding the elbow without folding the inner contour.
        const rounding=front ? .23 : .45
        const parts=repeat?bindings.get(name):rows.map((_,i)=>[pivot(name+i,facing),0,rest[i]*rounding])
        bindings.set(name,parts)
        const bands=front?[28,80,106,128,144,161,185,206,225,253]:
            [28,73,99,114,127,142,155,171,187,204,225,253]
        function at(y) {
            const i=Math.max(0,rows.findLastIndex((v,j)=>v<=y && j<rows.length-1))
            return [i,(y-rows[i])/(rows[i+1]-rows[i])]
        }
        mesh(layer,0,xs,bands,(x,y)=>{
            const [i,t]=at(y)
            const v=Math.min(1,Math.max(0,t))
            const mid=axis[i]*(1-v)+axis[i+1]*v
            const offset=(rest[i+1]-rest[i])*(t-v)
            return [(x-mid)*(front ? .35 : .32),
                (rest[i]+(rest[i+1]-rest[i])*v)*rounding+offset]
        },parts,(_,y)=>{
            const [i,t]=at(y)
            // A quadratic blend through the elbow rounds both edges of
            // the forearm, even when the wrist comes back toward the chest.
            if (front && Math.abs(i+t-1)<.52) {
                const u=(i+t-.48)/1.04
                const a=Math.round(.52*(1-u)**2*255), b=Math.round(.52*u*u*255)
                return [[0,a/255],[1,(255-a-b)/255],[2,b/255]]
            }
            const w=Math.round(Math.max(0,Math.min(1,t))*255)/255
            return [[i,1-w],[i+1,w]]
        })
    }
    function torso(name,x1,y1,x2,y2,w,h) {
        const id=pivot(name,facing)
        bind(name+'W',id,16,.4,1.6,1)
        bind(name+'V',id,18,0,1,0)
        mesh(id,0,[x1,x2],[y1,y2],(x,y)=>[(x===x1?-1:1)*w/2,
            (y===y1?-1:1)*h/2],[[id]],()=>[[0,1]])
    }
    const tail=node('Tail',facing)
    bind('tailVisible',tail,18,0,1,1)
    const chain=[]
    for(let i=0;i<7;i++){
        const id=bone('Tail'+i,i?chain[i-1][0]:tail,12,i>0)
        chain.push([id,12*i,0])
        bind('t'+i,id,15,-2,2,0)
        if(!i) {
            bind('tailX',id,90,0,240,120)
            bind('tailY',id,91,0,200,110)
        }
    }
    mesh(tail,0,Array.from({length:15},(_,i)=>16+19*i),[348,432],
        (x,y)=>[(x-35)*12/38,(y-390)*.33],chain,(x)=>{
            const u=(x-35)/38,i=Math.floor(u)
            return i<0?[[0,1]]:i>=6?[[6,1]]:i===u?[[i,1]]:[[i,128/255],[i+1,127/255]]
        })
    leg('h',false)
    leg('f',true)
    torso('body',20,49,284,241,120,73)
    leg('f',true,true)
    leg('H',false)
    leg('F',true)
    torso('bib',309,279,490,475,68,69)
    torso('back',521,282,754,477,85,71)
    machine(new URL('assets/stride.riv',dir),controls)
}
