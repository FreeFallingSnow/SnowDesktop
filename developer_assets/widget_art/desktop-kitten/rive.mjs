// Small Rive v7 writer for this rig's textured meshes, bones and timeline.
// The numeric tags are the wire keys from Rive's generated CoreRegistry.
import { readFileSync, writeFileSync } from 'node:fs'

const chunks = []
function uint(n) {
    if (!Number.isSafeInteger(n) || n < 0) throw Error('Bad integer ' + n)
    while (n > 127) { chunks.push(n % 128 + 128); n = Math.floor(n / 128) }
    chunks.push(n)
}
// Omit collinear samples in a track, with a bounded error in artboard units
// or radians. Keep discrete visibility changes at the authored instants.
function simplify(prop, keys) {
    const epsilon=[13,14,89,90,91].includes(+prop) ? .09 : .0013
    const reduced=[]
    function visit(first,last) {
        const [t0,a]=keys[first], [t1,b]=keys[last]
        let split=first, worst=epsilon
        for (let i=first+1;i<last;i++) {
            const [t,y]=keys[i]
            const error=Math.abs(a+(b-a)*(t-t0)/(t1-t0)-y)
            if (error>worst) { split=i; worst=error }
        }
        if (split===first) reduced.push(keys[first])
        else { visit(first,split); visit(split,last) }
    }
    visit(0,keys.length-1)
    reduced.push(keys.at(-1))
    return reduced
}
let count = 0
function record(type, fields = {}) {
    count++
    uint(type)
    for (const [key, value] of Object.entries(fields)) {
        if (value === undefined) continue
        const tag = Number(key)
        uint(tag)
        if ([4,55,138,203,212,223].includes(tag)) {
            const text = Buffer.from(value)
            uint(text.length)
            for (const b of text) chunks.push(b)
        } else if (tag === 37) {
            chunks.push(value & 255, value >> 8 & 255, value >> 16 & 255, 255)
        } else if ([5, 32, 48, 49, 51, 53, 56, 57, 67, 68, 95, 102, 103, 151, 165, 167, 204, 206, 536].includes(tag)) uint(value)
        else {
            if (!Number.isFinite(value)) throw Error('Invalid key ' + key)
            const b = Buffer.alloc(4)
            b.writeFloatLE(value)
            chunks.push(...b)
        }
    }
    uint(0)
}

const components = [], layers = []
function component(type, parent, attrs) {
    const id = components.length + 1
    components.push({ type, attrs: { 5:parent, ...attrs } })
    return id
}
export const node = (name, parent = 0, x = 0, y = 0) =>
    component(2, parent, { 4:name, 13:x, 14:y })
export const bone = (name, parent, length, child = false) =>
    component(child ? 40 : 41, parent, { 4:name, 89:length })

function vertex(x, y) { return { 24:x, 25:y } }
function tangent(v, x, y, side) {
    x -= v[24]; y -= v[25]
    v[side] = Math.atan2(y,x)
    v[side+1] = Math.hypot(x,y)
}
// Start point, then lines or absolute cubic Beziers. An unfilled contour is open.
export function path(parent, points, color, edge, thickness) {
    layers.push(() => {
        const shape = component(3, parent)
        const path = component(16, shape, { 32:color == null ? 0 : 1 })
        const verts = [vertex(...points[0])]
        for (const p of points.slice(1)) {
            const v = vertex(...p.slice(-2))
            if (p.length === 6) {
                tangent(verts.at(-1),p[0],p[1],86)
                tangent(v,p[2],p[3],84)
            }
            verts.push(v)
        }
        for (const v of verts) component(6, path, v)
        paint(shape, color, edge, thickness)
    })
}
// Coordinates are relative to the unposed part. Each guide supplies its
// rest-space origin and a Rive transform component. Rive computes the
// inverse bind and deforms the painted surface at runtime.
export function mesh(parent, atlas, xs, ys, sample, guides, weights, size=[768,512]) {
    layers.push(()=>{
        const image=component(100,parent,{206:atlas,380:0,381:0})
        const bytes=[]
        function index(i) {
            while (i>127) { bytes.push(i%128+128); i>>=7 }
            bytes.push(i)
        }
        const n=xs.length
        for (let j=1;j<ys.length;j++) for (let i=1;i<n;i++) {
            const a=(j-1)*n+i-1
            for (const k of [a,a+1,a+n,a+1,a+n+1,a+n]) index(k)
        }
        const grid=component(109,image,{223:bytes})
        const skin=component(43,grid,{104:1,107:1})
        for (const [id,x=0,y=0] of guides)
            component(44,skin,{95:id,96:1,99:1,100:x,101:y})
        for (const v of ys) for (const u of xs) {
            const [x,y]=sample(u,v)
            const point=component(108,grid,{24:x,25:y,215:u/size[0],216:v/size[1]})
            const parts=weights(u,v)
            let values=0, slots=0, total=0, i=0
            for (const [slot,w] of parts) {
                const weight=Math.round(w*255)
                if (weight===0) continue
                if (i>=4 || slot<0 || slot>=guides.length || weight<0) throw Error('Bad skin weight')
                values+=weight*256**i
                slots+=(slot+1)*256**i++
                total+=weight
            }
            if (total!==255) throw Error('Incomplete skin at '+u+','+v)
            component(45,point,{102:values,103:slots})
        }
    })
}

export function oval(parent,x,y,rx,ry,color,edge,thickness) {
    layers.push(() => {
        const shape = component(3, parent)
        component(4, shape, {13:x,14:y,20:rx*2,21:ry*2})
        paint(shape, color, edge, thickness)
    })
}
function paint(shape, color, edge, thickness = 2) {
    if (color != null) component(18,component(20,shape),{37:color})
    if (edge != null) component(18,component(24,shape,{47:thickness,48:1,49:1}),{37:edge})
}
const tracks = new Map()
export function key(frame, id, attrs) {
    if (!tracks.has(id)) tracks.set(id, new Map())
    const obj = tracks.get(id)
    for (const [prop,v] of Object.entries(attrs)) {
        if (!obj.has(prop)) obj.set(prop, [])
        obj.get(prop).push([frame,Math.fround(v)])
    }
}
export function save(file, duration) {
    chunks.push(...Buffer.from('RIVE'),7,0,0,0)
    record(23)
    record(105,{203:'Marmalade',204:1})
    record(106,{212:readFileSync(new URL('marmalade.png',import.meta.url))})
    record(1,{4:'Marmalade',7:240,8:200})
    for (const make of layers.reverse()) make()
    for (const {type,attrs} of components) record(type,attrs)
    record(31,{55:'Movement',56:1000,57:duration})
    for (const [id,obj] of tracks) {
        record(25,{51:id})
        for (const [prop,track] of obj) {
            const keys=+prop===18 ? track : simplify(prop,track)
            record(26,{53:Number(prop)})
            for (let i=0; i<keys.length; i++) {
                const [f,v] = keys[i]
                if (i && i+1<keys.length && keys[i-1][1]===v && keys[i+1][1]===v) continue
                // Never crossfade between different silhouettes.
                record(30,{67:f,68:Number(prop)===18 ? 0 : 1,70:v})
            }
        }
    }
    finish(file)
}
function finish(file) {
    if (count > 16384) throw Error('Rive object limit exceeded: ' + count)
    writeFileSync(file,Buffer.from(chunks))
    console.log(count + ' Rive objects, ' + chunks.length + ' bytes')
    components.length=layers.length=chunks.length=count=0
    tracks.clear()
}

// One 1D blend per physical parameter. The two endpoints are numbers, not
// drawings. The state machine interpolates the transforms before skinning.
export function machine(file, controls) {
    chunks.push(...Buffer.from('RIVE'),7,0,0,0)
    record(23)
    record(105,{203:'Stride',204:1})
    record(106,{212:readFileSync(new URL('stride.png',import.meta.url))})
    record(105,{203:'Pads',204:2})
    record(106,{212:readFileSync(new URL('paws.png',import.meta.url))})
    record(105,{203:'Diagonal',204:3})
    record(106,{212:readFileSync(new URL('diagonal.png',import.meta.url))})
    // Reset every blend to its low endpoint, so a new input is independent
    // of the preceding pose, even when frames were skipped.
    for (const [,id,prop,low] of controls) components[id-1].attrs[prop]=low
    record(1,{4:'Stride',7:240,8:200})
    for (const make of layers.reverse()) make()
    for (const {type,attrs} of components) record(type,attrs)
    for (const [name,id,prop,low,high] of controls) {
        for (const endpoint of [low,high]) {
            record(31,{55:name+endpoint,56:60,57:60})
            record(25,{51:id})
            record(26,{53:prop})
            record(30,{67:0,68:1,70:endpoint})
        }
    }
    record(53,{55:'Follow'})
    for (const [name,,,,,initial] of controls) record(56,{138:name,140:initial})
    controls.forEach(([name,,,low,high],i)=>{
        record(57,{138:name})
        record(63) // entry
        record(65,{151:3})
        record(62) // any
        record(64) // exit
        record(76,{167:i,536:2})
        record(75,{165:2*i,166:low})
        record(75,{165:2*i+1,166:high})
    })
    finish(file)
}
