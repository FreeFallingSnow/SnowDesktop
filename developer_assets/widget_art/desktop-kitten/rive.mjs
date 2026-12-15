// Small Rive v7 writer for this rig's shapes, bone hierarchy and timeline.
// The numeric tags are the wire keys from Rive's generated CoreRegistry.
import { writeFileSync } from 'node:fs'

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
        if (tag === 4 || tag === 55) {
            const text = Buffer.from(value)
            uint(text.length)
            chunks.push(...text)
        } else if (tag === 37) {
            chunks.push(value & 255, value >> 8 & 255, value >> 16 & 255, 255)
        } else if ([5, 32, 48, 49, 51, 53, 56, 57, 67, 68, 95, 102, 103, 110, 111, 112, 113].includes(tag)) uint(value)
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
export function path(parent, points, color, edge, thickness, skin) {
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
        if (skin) bindPath(path, verts, points, skin)
        else for (const v of verts) component(6, path, v)
        paint(shape, color, edge, thickness)
    })
}
// Bind each anchor and its two Bezier handles independently. Skin coordinates
// are in the SVG's rest space. Rive inverts the pose of each bone on import.
function bindPath(path, verts, points, {bindings, weights}) {
    const skin = component(43, path, {104:1, 107:1})
    const indices = new Map()
    function pack(mix, tag) {
        let sum=0, slots=0
        if (!mix || mix.length>2) throw Error('Invalid coat weights')
        for (const [i,name] of mix.entries()) {
            if (!indices.has(name)) {
                const [id,x,y,r=0] = bindings[name]
                const c=Math.cos(r), s=Math.sin(r)
                component(44,skin,{95:id,96:c,97:-s,98:s,99:c,100:x,101:y})
                indices.set(name,indices.size+1)
            }
            slots += indices.get(name) << (8*i)
            sum += (mix.length===1 ? 255 : i===0 ? 128 : 127) << (8*i)
        }
        return {[tag]:sum,[tag+1]:slots}
    }
    let cursor=0
    for (const [i,v] of verts.entries()) {
        const anchor=weights[cursor]
        const left=points[i].length===6 ? weights[cursor-1] : anchor
        const cubic=points[i+1]?.length===6
        const right=cubic ? weights[cursor+1] : anchor
        component(46,component(6,path,v),{
            ...pack(anchor,102),...pack(left,110),...pack(right,112)
        })
        cursor+=cubic ? 3 : 1
    }
    if (cursor!==weights.length) throw Error('Unmatched skin points '+cursor+' vs '+weights.length)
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
                // Visibility keys switch the open eye and lid on the same frame.
                record(30,{67:f,68:Number(prop)===18 ? 0 : 1,70:v})
            }
        }
    }
    if (count > 16384) throw Error('Rive object limit exceeded: ' + count)
    writeFileSync(file,Buffer.from(chunks))
    console.log(count + ' Rive objects, ' + chunks.length + ' bytes')
}
