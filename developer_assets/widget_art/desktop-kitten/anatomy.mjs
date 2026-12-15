import {node,bone,mesh,key} from './rive.mjs'
import {portrait,blend} from './portrait.mjs'

const facing=node('Facing')
const sit=node('Sitting',facing), curl=node('Curled'), carry=node('Lifted',facing)
const body=bone('Pelvis',sit,0), chest=bone('Chest',body,0), tail=bone('Tail',body,0)
const seat=(x,y)=>[91+(x-84)*.60,178+(y-450)*.59]
mesh(sit,0,[27,60,102,141,172,187,196,210,245],[283,317,347,381,406,435,459],
    seat,[[body],[chest,91,95],[tail,...seat(191,406)]],(x,y)=>{
        if (x>=187) return blend(2,Math.min((x-187)/13,(433-y)/54))
        return blend(1,Math.min((437-y)/105,(187-x)/90))
    })

// Low resting ribs move above the folded forepaws. The bed rim covers
// the lowest part of the belly and curled tail.
const paws=bone('Paws',curl,0), ribs=bone('Ribs',paws,0)
mesh(curl,0,[266,310,354,409,452,492],[309,354,387,407,425,454],
    (x,y)=>[123+(x-380)*.65,155+(y-445)*.58],[[paws],[ribs,123,103]],
    (x,y)=>blend(1,(411-y)/52))

const collar=bone('Neck',carry,0), hips=bone('Hips',collar,0)
const left=bone('Forepaws',collar,0), tip=bone('Tail end',collar,0)
const hang=(x,y)=>[(x-604)*.53,(y-300)*.53]
mesh(carry,0,[534,556,588,607,628,648,668,691,715,750],[282,321,351,382,402,419,445,484],
    hang,[[collar],[hips,9,46],[left,-8,20],[tip,32,63]],(x,y)=>{
        if(x>=668) return blend(3,(x-668)/34)
        if(x<=628 && y<419) return blend(2,Math.min((y-326)/45,(419-y)/22))
        return blend(1,(y-370)/65)
    })
const head=node('Head',facing)
const expression=portrait(head)
export function pose(ms,p,flip) {
    const k=(id,attrs)=>key(ms,id,attrs)
    const {nest,lift,hunt,lean=0,breath=0,wave=0,sway=0,face:[x,y,r,s]}=p
    k(facing,{13:flip?240:0,16:flip?-1:1})
    k(sit,{18:nest||lift||hunt?0:1})
    k(curl,{18:nest?1:0})
    k(carry,{18:lift?1:0})
    k(chest,{90:91-14*lean,91:95+breath+18*lean})
    const [tx,ty]=seat(191,406)
    k(tail,{90:tx,91:ty,15:.22*wave+.08*lean})
    k(ribs,{90:123,91:103+breath})
    k(collar,{90:111,91:87,15:-.20*sway})
    k(hips,{90:9,91:46,15:-.14*sway})
    k(left,{90:-8,91:20,15:.11*sway})
    k(tip,{90:32,91:63,15:.32*sway})
    k(head,{13:x,14:y,15:r,16:s,17:s})
    expression(k,p)
}
