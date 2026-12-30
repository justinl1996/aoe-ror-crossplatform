#ifndef AOE1_HD_RESOLUTIONS_H
#define AOE1_HD_RESOLUTIONS_H

struct AOE_ResolutionPreset {
    long width;
    long height;
    long menu_bina_base; // UPatch HD BINA base: screen_id = base + (info_id - 50050)
    long hud_slp_base;   // UPatch HD HUD SLP base: slp_id = base + culture (0..4)
    const char* label;
};

static const int AOE_HD_RESOLUTION_COUNT = 3;
static const AOE_ResolutionPreset AOE_HD_RESOLUTIONS[AOE_HD_RESOLUTION_COUNT] = {
    { 1280, 720,  52140, 54250, "1280 x 720"  },
    { 1600, 900,  52260, 54850, "1600 x 900"  },
    { 1920, 1080, 52300, 55050, "1920 x 1080" },
};

// Without UPatch HD's inter_up.drs there is only the retail art, which covers
// the original 4:3 sizes: 1024x768 is the default then. Set in TRIBE_Game::setup.
extern int aoe_original_art;

static const int AOE_ORIGINAL_RESOLUTION_COUNT = 2;
static const AOE_ResolutionPreset AOE_ORIGINAL_RESOLUTIONS[AOE_ORIGINAL_RESOLUTION_COUNT] = {
    { 800,  600, 50050, 0xC631, "800 x 600"  },
    { 1024, 768, 50050, 0xC635, "1024 x 768" },
};

// The screen sizes the loaded art covers.
static inline const AOE_ResolutionPreset* aoe_resolutions() {
    if (aoe_original_art != 0)
        return AOE_ORIGINAL_RESOLUTIONS;
    return AOE_HD_RESOLUTIONS;
}

static inline int aoe_resolution_count() {
    if (aoe_original_art != 0)
        return AOE_ORIGINAL_RESOLUTION_COUNT;
    return AOE_HD_RESOLUTION_COUNT;
}

static inline const AOE_ResolutionPreset* aoe_find_resolution(long wid, long hgt) {
    const AOE_ResolutionPreset* presets = aoe_resolutions();
    for (int i = 0; i < aoe_resolution_count(); ++i) {
        if (presets[i].width == wid && (hgt == 0 || presets[i].height == hgt))
            return &presets[i];
    }
    return 0;
}

static inline const AOE_ResolutionPreset& aoe_resolution_or_default(long wid, long hgt) {
    const AOE_ResolutionPreset* preset = aoe_find_resolution(wid, hgt);
    if (preset != 0)
        return *preset;
    if (aoe_original_art != 0)
        return AOE_ORIGINAL_RESOLUTIONS[wid >= 1024 ? 1 : 0];
    if (wid >= 1920)
        return AOE_HD_RESOLUTIONS[2];
    if (wid >= 1600)
        return AOE_HD_RESOLUTIONS[1];
    return AOE_HD_RESOLUTIONS[0];
}

#endif // AOE1_HD_RESOLUTIONS_H
