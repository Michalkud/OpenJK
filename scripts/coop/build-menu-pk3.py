#!/usr/bin/env python3
"""Build the co-op UI override PK3 from the user's local Jedi Outcast assets."""

import argparse
import shutil
import zipfile
from pathlib import Path
from typing import Optional


ENCODING = "latin-1"
COOP_BUTTON = """
\t\t// coop (design 28): next to EXIT
\t\titemDef
\t\t{
\t\t\tname\t\t\t\tcoopbutton
\t\t\tgroup\t\t\t\tothermain
\t\t\ttext\t\t\t\t"COOP"
\t\t\tdescText\t\t\t"Kampan ve dvou pres sit"
\t\t\ttype\t\t\t\tITEM_TYPE_BUTTON
\t\t\tstyle\t\t\t\tWINDOW_STYLE_EMPTY
\t\t\trect\t\t\t\t245 444 130 24
\t\t\tfont\t\t\t\t3
\t\t\ttextscale\t\t\t1
\t\t\ttextalign\t\t\tITEM_ALIGN_CENTER
\t\t\ttextstyle\t\t\t3
\t\t\ttextalignx\t\t\t65
\t\t\ttextaligny\t\t\t-1
\t\t\tforecolor\t\t\t0.65 0.65 1 1
\t\t\tvisible\t\t\t1
\t\t\taction
\t\t\t{
\t\t\t\tplay\t\t\t"sound/interface/button1.wav" ;
\t\t\t\tclose\t\t\tall ;
\t\t\t\topen\t\t\tcoopMenu
\t\t\t}
\t\t}
"""


def read_pk3_text(archive: zipfile.ZipFile, name: str) -> str:
    entry = next((item for item in archive.namelist() if item.lower() == name.lower()), None)
    if entry is None:
        raise ValueError(f"{name} not found in {archive.filename}")
    return archive.read(entry).decode(ENCODING)


def add_menu_item(menu: str, item: str, source: str) -> str:
    outer_close = menu.rfind("}")
    if outer_close < 0:
        raise ValueError(f"No closing brace in {source}")
    menu_close = menu.rfind("}", 0, outer_close)
    if menu_close < 0:
        raise ValueError(f"No menuDef closing brace in {source}")
    return menu[:menu_close] + item + "\t" + menu[menu_close:]


def read_ui_file(ui_dir: Path, name: str) -> str:
    return (ui_dir / name).read_text(encoding="utf-8").replace("\r\n", "\n").replace("\n", "\r\n")


def build_menu_pk3(
    game_data: Path,
    output: Path,
    ui_dir: Path,
    game_module: Optional[Path] = None,
    renderer: Optional[Path] = None,
) -> None:
    assets1_path = game_data / "base" / "assets1.pk3"
    assets2_path = game_data / "base" / "assets2.pk3"
    with zipfile.ZipFile(assets1_path) as assets1, zipfile.ZipFile(assets2_path) as assets2:
        menus = read_pk3_text(assets1, "ui/menus.txt")
        menus_close = menus.rfind("}")
        if menus_close < 0:
            raise ValueError(f"No closing brace in ui/menus.txt from {assets1_path}")
        menus = (
            menus[:menus_close]
            + '\tloadMenu { "ui/coop.menu" }\r\n'
            + '\tloadMenu { "ui/coopreport.menu" }\r\n'
            + menus[menus_close:]
        )
        main_menu = add_menu_item(read_pk3_text(assets1, "ui/main.menu"), COOP_BUTTON, "ui/main.menu")
        track_option = "\r\n" + read_ui_file(ui_dir, "track_option.item")
        track_option += "\r\n" + read_ui_file(ui_dir, "navmesh_option.item")  # (the same options panel)
        report_button = "\r\n" + read_ui_file(ui_dir, "report_button.item")
        setup = add_menu_item(read_pk3_text(assets2, "ui/setup.menu"), track_option, "ui/setup.menu")
        ingame_setup = add_menu_item(
            read_pk3_text(assets2, "ui/ingamesetup.menu"),
            track_option,
            "ui/ingamesetup.menu",
        )
        ingame = add_menu_item(read_pk3_text(assets1, "ui/ingame.menu"), report_button, "ui/ingame.menu")

    output.parent.mkdir(parents=True, exist_ok=True)
    entries = {
        "ui/menus.txt": menus,
        "ui/main.menu": main_menu,
        "ui/coop.menu": read_ui_file(ui_dir, "coop.menu"),
        "ui/setup.menu": setup,
        "ui/ingamesetup.menu": ingame_setup,
        "ui/ingame.menu": ingame,
        "ui/coopreport.menu": read_ui_file(ui_dir, "coopreport.menu"),
    }
    with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED) as package:
        for name, content in entries.items():
            package.writestr(name, content.encode(ENCODING))

    if game_module is not None:
        module_dir = game_data / "base"
        module_dir.mkdir(parents=True, exist_ok=True)
        shutil.copy2(game_module, module_dir / game_module.name)
    if renderer is not None:
        shutil.copy2(renderer, game_data / renderer.name)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-data", type=Path, required=True, help="Jedi Outcast GameData directory")
    parser.add_argument("--output", type=Path, help="Output PK3 (defaults to GameData/base/zz_coop.pk3)")
    parser.add_argument("--game-module", type=Path, help="Built game module to install into GameData/base")
    parser.add_argument("--renderer", type=Path, help="Built renderer to install into GameData")
    args = parser.parse_args()
    game_data = args.game_data.expanduser().resolve()
    output = (args.output or game_data / "base" / "zz_coop.pk3").expanduser().resolve()
    ui_dir = Path(__file__).resolve().parent / "ui"
    game_module = args.game_module.expanduser().resolve() if args.game_module else None
    renderer = args.renderer.expanduser().resolve() if args.renderer else None
    build_menu_pk3(game_data, output, ui_dir, game_module, renderer)
    print(f"Co-op menu package ready: {output}")


if __name__ == "__main__":
    main()
