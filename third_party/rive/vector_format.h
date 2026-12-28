// Derived from Rive core_registry.hpp. See runtime-LICENSE.
#pragma once
#include <string_view>

namespace snowdesktop::widget::rive_format
{
inline constexpr std::string_view objects =
    ".++++++++.......+++++.+++++++.++..++.+..++++++++++++++..++++.+++++..+.++.+.++++."
    ".++++..+++..+..++.+...+...........++.++...+++.++++++......+...+....++..........."
    "...+.+..++.+..+................................................................."
    "................................................................................"
    "................................................................................"
    ".........+..........+.....+++++++++++++++++++++++++++..................+++++...+"
    ".+++++++.+++.+++++++++++++++++++++++++.+.++.++..+.++++++++++++++++..+..........+"
    "....+.+++.....................++++...+++.+....+......++.++.+.....+....+........."
    "...+++..+...+++...+++.++++.++++.+..............................................."
    "................................................................................"
    "................................................................................"
    "................................................................................"
    ".............++..............................................................+++"
    ".................++.......+++";
inline constexpr std::string_view fields =
    "....su.ffffffffffff.ff.ufff....fbfff.ccfubf...ffuubu.u.suufuuubffffuuuf........f"
    "ffffffffcfffuubuffffffuuffffffuuuufffu.uuuuffuffuu........s.fb.......u.uu..uufu."
    "ufffbufuu..ufubu.fuuubffffffbbbbbbbubuuffbfsu.uff...s..ff......suu.uuf......uubf"
    "u..f.bs.su..................s...u.f....usu..uffufu..f...ufuffuuffffff...uu..ufff"
    "uffffuuffffffbfufffff........uu.....uu.s..sfbbff..ffff..buu.ff.......uf.uu.....u"
    "u....uffu......................................................................."
    "..............u...ffffffffffffffffffffff...ff.....f.....uuu..b.......uu...uc.s.."
    "us....u.....s.uf.uss..su..uusuuufb..uuuu....uubuuuuuuuuuuuuuuuuuuuuuuuuuu.bsfucb"
    "ffffff.b..ucfusuu...u.sffuuuuu..uu.fb..u.fuu.uuu.ufbfb...ffff..b.uffuu.s.uuuffff"
    "..u.buuufffu..b........usuuuufffb...fuufffffuus...b....uufub.fbffff............."
    "u.....ffffff..u.usf....uu..........uc.........u.u.bb......uff...ffs.s.usuuuuu..."
    ".......uff.buufb...........ff..su.b.....sbu...s...uuu.uu................u...uu.."
    "..us.uu....uuuuffu.buuusssuuu.....................uu..bu..uuuuuffbu..f...u......"
    "ff...uuuuuu......ffu.uufufffu";
inline constexpr bool OwnsField(unsigned object, unsigned key)
{
    switch (key)
    {
    case 32: return object == 16 || object == 619;
    case 41: return object == 20 || object == 24;
    case 50: return object == 24;
    case 62: return object == 31;
    case 94: return object == 42;
    case 141: return object == 59;
    case 164: return object == 7;
    case 174: return object == 81;
    case 181: return object == 84;
    case 188: return object == 87 || object == 88 || object == 89;
    case 189: return object == 87 || object == 88 || object == 89;
    case 190: return object == 87 || object == 88 || object == 89;
    case 191: return object == 87 || object == 88 || object == 89;
    case 192: return object == 87 || object == 88;
    case 193: return object == 87 || object == 88;
    case 194: return object == 87 || object == 88;
    case 196: return object == 1 || object == 409;
    case 201: return object == 96;
    case 212: return false;
    case 223: return false;
    case 238: return object == 123;
    case 245: return object == 129;
    case 333: return false;
    case 359: return false;
    case 364: return object == 165 || object == 625;
    case 365: return object == 165 || object == 625;
    case 376: return object == 31;
    case 541: return object == 126;
    case 582: return object == 92 || object == 451 || object == 452;
    case 588: return object == 447;
    case 593: return object == 449;
    case 606: return object == 420;
    case 634: return object == 472;
    case 639: return object == 420;
    case 647: return object == 481;
    case 676: return object == 494 || object == 495;
    case 691: return object == 506;
    case 693: return object == 507;
    case 703: return false;
    case 711: return object == 517;
    case 724: return object == 521;
    case 734: return object == 522;
    case 752: return object == 533;
    case 770: return object == 4 || object == 7 || object == 8 || object == 16 || object == 51 || object == 52 || object == 619;
    case 779: return false;
    case 782: return false;
    case 850: return object == 521;
    case 851: return object == 521;
    case 866: return false;
    case 868: return object == 114;
    case 871: return object == 614;
    case 891: return object == 521;
    case 895: return object == 92 || object == 451 || object == 452;
    case 911: return false;
    case 914: return false;
    case 920: return object == 643;
    case 921: return object == 643;
    case 963: return object == 660;
    case 979: return false;
    case 1014: return object == 92 || object == 451 || object == 452;
    case 1025: return object == 521;
    case 1047: return object == 1068;
    case 1048: return object == 1068;
    case 1068: return object == 1067;
    default: return true;
    }
}
}
