// The browser build's release notes, laid out like the Saved Games screen
// (src/scr_load.cpp).

#include "release_notes.h"

#include "../../include/Pnl_scbr.h"
#include "../../include/basegame.h"
#include "../../include/pnl_btn.h"
#include "../../include/pnl_lst.h"
#include "../../include/resource_ids.h"
#include "../../include/rge_base_game_global.h"
#include "../../include/scr_main.h"

// Newest first. Long lines wrap; keep to ASCII, and end without a line break.
static char release_notes[] =
    "1 January 2027\n"
    "- Choose between several multiplayer relays. Each shows its ping, with the fastest first. "
    "All players must use the same one.\n"
    "\n"
    "30 December 2026\n"
    "- Choose HD or original graphics when you choose the game's files. Original uses the pictures of "
    "your own copy, at 1024x768 or 800x600.\n"
    "\n"
    "28 December 2026\n"
    "- Load the game from the Gold Edition disc: choose its ISO image or a folder with its files.\n"
    "- Music plays from the disc's own files.\n"
    "- Wide screen backgrounds are included, whichever copy of the game you use.\n"
    "- Full screen: use the button on the main menu or press Alt+Enter.\n"
    "- New defaults: 1920x1080, a population limit of 200 and the Very Fast game speed.\n"
    "\n"
    "27 December 2026\n"
    "- Rally points work in multiplayer without putting the game out of sync.\n"
    "- The computer players' build lists show their names.\n"
    "\n"
    "26 December 2026\n"
    "- Multiplayer in the browser.\n"
    "- The score list (F4) shows each player's ping.\n"
    "- An idle villager button beside the minimap.\n"
    "- Scores and messages stay visible when you zoom in.\n"
    "- A game keeps running while its tab is hidden.\n"
    "- The mouse pointer no longer trails behind your hand during a game.\n"
    "\n"
    "23 December 2026\n"
    "- Larger text in menus, dialogs and the game.\n"
    "\n"
    "23 November 2026\n"
    "- Wide screen sizes: 1280x720, 1600x900 and 1920x1080.\n"
    "- Rally points: select a building and right-click where its new units should go. "
    "Right-click the building itself to clear the point.\n"
    "- Press '.' to go to the next idle villager.\n"
    "- Zoom the map with the mouse wheel.\n"
    "- Units find their way around obstacles better.\n"
    "\n"
    "22 November 2026\n"
    "- First version that runs in the browser. Settings and saved games are kept in the browser.";

WebReleaseNotesScreen::WebReleaseNotesScreen() :
    TScreenPanel("Release Notes Screen"), title(0), notes(0), scrollbar(0), okButton(0) {
    // The Single Player Menu's background, which Saved Games also has.
    if (this->setup(rge_base_game->draw_area, "scr2", 0xC384, 1) == 0) {
        this->error_code = 1;
        return;
    }
    this->setup_shadow_area(0);
    this->set_ideal_size(640, 480);

    if (this->create_text(this, &this->title, "Release Notes", 20, 10, 600, 30, RGE_FONT_COPPERPLATE_21_BOLD, 1, 0, 0) == 0
        || this->create_text(this, &this->notes, "", 20, 65, 600, 352, RGE_FONT_STANDARD, 0, 0, 1) == 0
        || this->create_auto_scrollbar(&this->scrollbar, this->notes, 20) == 0
        || this->create_button(this, &this->okButton, STRING_ID_BUTTON_OK, 0, 230, 440, 180, 30, RGE_FONT_COPPERPLATE_12_BOLD, 0, 0)
            == 0)
        return;

    if (this->use_bevels != 0)
        this->notes->set_bevel_info(
            3, this->bevel_color1, this->bevel_color2, this->bevel_color3, this->bevel_color4, this->bevel_color5,
            this->bevel_color6
        );
    // After the scrollbar, so that lines wrap short of it.
    this->notes->set_text(release_notes);

    this->okButton->hotkey = VK_ESCAPE;
    this->okButton->hotkey_shift = 0;

    TPanel* tabs[2] = {this->okButton, this->notes};
    this->set_tab_order(tabs, 2);
    this->set_curr_child(this->okButton);
}

WebReleaseNotesScreen::~WebReleaseNotesScreen() {
    this->delete_panel((TPanel**) &this->title);
    this->delete_panel((TPanel**) &this->notes);
    this->delete_panel((TPanel**) &this->scrollbar);
    this->delete_panel((TPanel**) &this->okButton);
}

long WebReleaseNotesScreen::handle_idle() {
    if (rge_base_game->input_enabled == 0)
        rge_base_game->enable_input();
    return TPanel::handle_idle();
}

long WebReleaseNotesScreen::action(TPanel* fromPanel, long actionIn, uintptr_t a1, uintptr_t a2) {
    if (fromPanel != 0 && fromPanel == this->okButton && actionIn == 1) {
        rge_base_game->disable_input();
        new TRIBE_Screen_Main_Menu;
        panel_system.setCurrentPanel("Main Menu", 0);
        panel_system.destroyPanel("Release Notes Screen");
        return 1;
    }
    return TEasy_Panel::action(fromPanel, actionIn, a1, a2);
}
