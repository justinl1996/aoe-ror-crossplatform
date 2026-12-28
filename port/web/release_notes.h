#ifndef AOE1_WEB_RELEASE_NOTES_H
#define AOE1_WEB_RELEASE_NOTES_H

#include "../../include/Pnl_scr.h"

class TTextPanel;
class TScrollBarPanel;
class TButtonPanel;

// Opened from the main menu, where the original has Help.
class WebReleaseNotesScreen : public TScreenPanel {
  public:
    WebReleaseNotesScreen();
    virtual ~WebReleaseNotesScreen();
    virtual long handle_idle();
    virtual long action(TPanel* fromPanel, long actionIn, uintptr_t a1, uintptr_t a2);

  private:
    TTextPanel* title;
    TTextPanel* notes;
    TScrollBarPanel* scrollbar;
    TButtonPanel* okButton;
};

#endif // AOE1_WEB_RELEASE_NOTES_H
