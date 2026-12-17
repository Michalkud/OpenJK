// Jedi Academy: the bug report window (coop_report, F8). JA's in-game menus come from ui/ingame.txt, which the co-op
// does not replace: the window's menu is written to the player's own folder (ui/coopreport_ja.menu) and loaded
// into the running UI the first time it is wanted after each UI load. Same cvars and commands as JK2's
// scripts/coop/ui/coopreport.menu (ui_bugKind 1..6, ui_bugText, coop_report_send / coop_report_cancel).
#ifndef JK2_MODE
#include "coop_local.h"
#include "../client/client.h"
#include "../ui/ui_shared.h"
#include <string>

extern menuDef_t *Menus_FindByName( const char *p );
extern void UI_ParseMenu( const char *menuFile );

#define COOP_REPORT_MENU_FILE	"ui/coopreport_ja.menu"

static const char *CoopReport_KindItem( int n, int y, const char *text ) {
	return va(
		"itemDef { name mark%d style WINDOW_STYLE_SHADER rect 135 %d 370 22 background \"gfx/menus/menu_blendbox\" "
		"forecolor 1 1 1 1 cvarTest \"ui_bugKind\" showCvar { \"%d\" } visible 1 decoration }\n"
		"itemDef { name kind%d type ITEM_TYPE_BUTTON style WINDOW_STYLE_EMPTY text \"%s\" rect 135 %d 370 22 font 2 "
		"textscale .9 textalign ITEM_ALIGN_LEFT textalignx 12 textaligny 0 forecolor .75 .8 1 1 visible 1 "
		"action { play \"sound/interface/button1.wav\" ; setcvar ui_bugKind \"%d\" } }\n",
		n, y, n, n, text, y, n );
}

static const char *CoopReport_Button( const char *name, int x, const char *text, const char *commands ) {
	return va(
		"itemDef { name %s_glow style WINDOW_STYLE_SHADER rect %d 345 120 26 background \"gfx/menus/menu_buttonback\" "
		"forecolor 1 1 1 1 visible 0 decoration }\n"
		"itemDef { name %s type ITEM_TYPE_BUTTON style WINDOW_STYLE_EMPTY text \"%s\" rect %d 345 120 26 font 3 "
		"textscale 1 textalign ITEM_ALIGN_CENTER textalignx 60 textstyle 3 forecolor 0.65 0.65 1 1 visible 1 "
		"mouseEnter { show %s_glow } mouseExit { hide %s_glow } action { %s } }\n",
		name, x, name, text, x, name, name, commands );
}

static void CoopReport_WriteMenu( void ) {
	static const char *const kinds[6] = {
		"Zasekl jsem se / nejde pokracovat", "Dvere nebo vytah", "Nepritel nebo postava",
		"Muj hrac je spatne", "Kazdy vidime neco jineho", "Neco jineho" };
	std::string m =
		"// co-op bug report window (written by the game, code/coop/coop_report_ja.cpp)\n"
		"{\nmenuDef {\n"
		"name \"coopReportMenu\" fullScreen 0 rect 0 0 640 480 visible 1 focusColor 1 1 1 1\n"
		"descX 320 descY 388 descScale .8 desccolor .235 .882 .847 1 descAlignment ITEM_ALIGN_CENTER ignoreescape 1\n"
		"onESC { play \"sound/interface/menuroam.wav\" ; exec \"coop_report_cancel\" ; uiScript closeingame }\n"
		"itemDef { name panel style WINDOW_STYLE_FILLED rect 110 70 420 345 backcolor 0 0 0.08 0.88 forecolor 1 1 1 1 "
		"border 1 bordersize 1 bordercolor .235 .5 .847 1 visible 1 decoration }\n"
		"itemDef { name title text \"NAHLASIT CHYBU\" style WINDOW_STYLE_EMPTY rect 110 82 420 30 font 3 textscale 1 "
		"textalign ITEM_ALIGN_CENTER textalignx 210 textstyle 3 forecolor 1 1 1 1 visible 1 decoration }\n";
	for ( int i = 0; i < 6; i++ ) {
		m += CoopReport_KindItem( i + 1, 125 + i * 26, kinds[i] );
	}
	m += "itemDef { name bugtext type ITEM_TYPE_EDITFIELD style WINDOW_STYLE_EMPTY text \"Co se stalo? \" "
		"desctext \"Napiste jednou vetou, co se stalo\" cvar \"ui_bugText\" maxChars 120 maxPaintChars 26 rect 147 296 360 20 "
		"font 2 textscale .8 textalign ITEM_ALIGN_LEFT textalignx 0 textaligny 0 forecolor 1 1 1 1 visible 1 }\n";
	m += CoopReport_Button( "send", 190, "ODESLAT",
		"play \"sound/interface/button1.wav\" ; exec \"coop_report_send\" ; uiScript closeingame" );
	m += CoopReport_Button( "cancel", 330, "ZRUSIT",
		"play \"sound/interface/menuroam.wav\" ; exec \"coop_report_cancel\" ; uiScript closeingame" );
	m += "}\n}\n";
	FS_WriteFile( COOP_REPORT_MENU_FILE, m.data(), (int)m.size() );
}

// the report window is in the UI (loaded now if it was not): qfalse = it cannot be shown
bool CoopReport_JAMenu( void ) {
	if ( Menus_FindByName( "coopReportMenu" ) ) {
		return true;
	}
	CoopReport_WriteMenu();
	UI_ParseMenu( COOP_REPORT_MENU_FILE );
	if ( !Menus_FindByName( "coopReportMenu" ) ) {
		Com_Printf( "COOP: the bug report window could not be loaded\n" );
		return false;
	}
	Com_Printf( "COOP: the bug report window was loaded\n" );
	return true;
}
#endif
