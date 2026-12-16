#!/usr/bin/env python3
"""Build zz_coop.pk3 for the Jedi Academy co-op: the COOP button in JA's main menu and the coop menu.

usage: make_zz_coop.py <JA base dir with assets1.pk3> <out.pk3> [<coop.menu>]

  coop.menu defaults to scripts/coop/ja/ui/coop.menu of this checkout.
  ui/menus.txt and ui/main.menu come from the player's assets1.pk3 (assets2/3 do not have them); the pk3 sorts
  after assets*.pk3, so its copies win.
  Bug reports: when ui/coopreport.menu lies next to coop.menu, it is packed too and loaded from menus.txt.

Install for testing/playing: copy the pk3 into GameData/base (next to assets0.pk3).
"""
import os
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_MENU = os.path.join(HERE, "..", "..", "scripts", "coop", "ja", "ui", "coop.menu")
STAMP = (2026, 12, 17, 0, 0, 0)

# The COOP button: bottom right of the main menu, the place JA gives NEXT on its other screens, styled as EXIT
# (bottom middle) with the same glow.
COOP_BUTTON = """
		// COOP (zz_coop.pk3): bottom right, styled as EXIT
		itemDef
		{
			name				coopbutton
			group				othermain
			text				"COOP"
			descText			"Kampan ve dvou pres sit"
			type				ITEM_TYPE_BUTTON
			style				WINDOW_STYLE_EMPTY
			rect				455 444 130 24
			font				3
			textscale			1.1
			textalign			ITEM_ALIGN_CENTER
			textstyle			3
			textalignx			65
			textaligny			-1
			forecolor			1 .682 0 1
			visible				1

			mouseEnter
			{
				show			button_glow
				setitemrect		button_glow	415 440 210 32
			}
			mouseExit
			{
				hide			button_glow
			}
			action
			{
				play			"sound/interface/button1.wav" ;
				close			all ;
				open			coopMenu
			}
		}
"""


def crlf(text):
    """CRLF line ends, as JA's own menus have them."""
    return text.replace("\r\n", "\n").replace("\n", "\r\n")


def add_loadmenu(menus, path):
    end = menus.rindex("}")
    return menus[:end] + '\tloadMenu { "%s" }\r\n' % path + menus[end:]


def add_main_button(main):
    end = main.rindex("}")              # the file's closing brace
    end = main.rindex("}", 0, end)      # the mainMenu menuDef's
    return main[:end] + crlf(COOP_BUTTON) + "\t" + main[end:]


def build(base, out, coopmenu):
    with zipfile.ZipFile(os.path.join(base, "assets1.pk3")) as z:
        names = {n.lower(): n for n in z.namelist()}
        menus = z.read(names["ui/menus.txt"]).decode("latin-1")
        main = z.read(names["ui/main.menu"]).decode("latin-1")
    if "coopMenu" in main or "ui/coop.menu" in menus:
        sys.exit("assets1.pk3 already has the coop menu?")
    files = []
    menus = add_loadmenu(menus, "ui/coop.menu")
    files.append(("ui/coop.menu", crlf(open(coopmenu, encoding="latin-1").read())))
    report = os.path.join(os.path.dirname(coopmenu), "coopreport.menu")
    if os.path.exists(report):
        menus = add_loadmenu(menus, "ui/coopreport.menu")
        files.append(("ui/coopreport.menu", crlf(open(report, encoding="latin-1").read())))
    files = [("ui/menus.txt", menus), ("ui/main.menu", add_main_button(main))] + files
    tmp = out + ".tmp"
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as z:
        for name, text in files:
            zi = zipfile.ZipInfo(name, STAMP)
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, text.encode("latin-1"))
    os.replace(tmp, out)
    print("wrote", out, "(" + ", ".join(n for n, _ in files) + ")")


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    build(sys.argv[1], sys.argv[2], sys.argv[3] if len(sys.argv) == 4 else os.path.normpath(DEFAULT_MENU))
