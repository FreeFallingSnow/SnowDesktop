import {readFileSync} from 'node:fs'
import {path} from './rive.mjs'
const ink=0x523127, fur=0xee984c, stripe=0xbc572a, cream=0xfff1d6

// The coat master uses only absolute M, L and C with a single subpath.
// Each entry in data-bind describes one point, including cubic handles.
// A pair of letters shares that point equally between adjacent bones.
const svg=readFileSync(new URL('coat.svg',import.meta.url),'utf8')
const pieces=new Map()
for (const [,name,group] of svg.matchAll(/<g id="(\w+)">([\s\S]*?)<\/g>/g)) {
    const parts=[]
    for (const [,attrs] of group.matchAll(/<path\s+([^>]+)\/>/g)) {
        const attr=Object.fromEntries([...attrs.matchAll(/([\w-]+)="([^"]*)"/g)].map(m=>[m[1],m[2]]))
        const points=attr.d.trim().replace(/Z$/,'').trim().split(/(?=[MLC])/).map((command,i)=>{
            const nums=command.slice(1).trim().split(/[\s,]+/).map(Number)
            if (!(i ? /^[LC]/ : /^M/).test(command) || nums.some(v=>!Number.isFinite(v)) ||
                nums.length!==(command[0]==='C' ? 6 : 2)) throw Error('Unsupported SVG path '+attr.d)
            return nums
        })
        const color=s=>s && s!=='none' ? parseInt(s.slice(1),16) : null
        parts.push({points,fill:color(attr.fill),edge:color(attr.stroke),width:+attr['stroke-width'],
            weights:attr['data-bind'].trim().split(/\s+/).map(w=>[...w])})
    }
    pieces.set(name,parts)
}

export function coat(name,bindings,near=true,layer=0) {
    for (const {points,fill,edge,width,weights} of pieces.get(name)) {
        const pigment=near || fill==null ? fill : fill===fur ? 0xce793f : 0xf3d6ad
        if (!near && (fill===stripe || (edge && edge!==ink))) continue
        if (weights.length===1 && weights[0].length===1) {
            const [parent,x,y]=bindings[weights[0][0]]
            const local=points.map(p=>p.map((v,i)=>v-(i%2 ? y : x)))
            path(parent,local,pigment,edge,width)
        } else path(layer,points,pigment,edge,width,{bindings,weights})
    }
}

// Tail rings share the same deforming edge as the coat. Blend across each
// pivot to keep the tangent smooth on both sides, including a tight curl.
export function plume(tail,layer) {
    const bindings=tail.map((id,i)=>[id,9*i,0])
    const radius=i=>6.1+Math.min(5,i)*.38
    const at=i=>i<=0 ? [0] : i>=10 ? [9] : [i-1,i]
    function segment(lo,hi,fill,outline) {
        const r=radius(hi), x=9*hi
        const points=[[lo*9,-radius(lo)]], weights=[at(lo)]
        function side(i,j,sign) {
            const len=(j-i)*3
            points.push([i*9+len,sign*radius(i),j*9-len,sign*radius(j),j*9,sign*radius(j)])
            weights.push(at(i),at(j),at(j))
        }
        for (let i=lo;i<hi;i++) side(i,i+1,-1)
        if (hi===10) {
            points.push([x+r*1.32,-r,x+r*1.32,r,x,r])
            weights.push([9],[9],[9])
        } else {
            points.push([x-3,-r*.4,x-3,r*.5,x,r])
            weights.push(at(hi),at(hi),at(hi))
        }
        for (let i=hi;i>lo;i--) side(i,i-1,1)
        points.push([lo*9-3,r*.4,lo*9-3,-r*.5,lo*9,-radius(lo)])
        weights.push(at(lo),at(lo),at(lo))
        path(layer,points,fill,outline,2.1,{bindings,weights})
    }
    segment(0,10,fur)
    for (const i of [1,3,5,7]) segment(i,i+1,stripe)
    segment(8,10,cream)
    segment(0,10,null,ink)
}
