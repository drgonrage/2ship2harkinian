#ifndef NAMETAG_H
#define NAMETAG_H

#ifdef __cplusplus
extern "C" {
#endif
#include "color.h"
#ifdef __cplusplus
}
#endif

typedef struct {
    const char* tag;       // Tag identifier to filter/remove multiple tags
    int16_t yOffset;       // Additional Y offset to apply for the name tag
    Color_RGBA8 textColor; // Text color override. Global color is used if alpha is 0
    uint8_t noZBuffer;     // Allow rendering over geometry
} NameTagOptions;

// Symbols before the text of a name tag. More than one can be on.
typedef enum NameTagIcon {
    NAME_TAG_ICON_CROWN = 1 << 0,
    NAME_TAG_ICON_STAR = 1 << 1,
} NameTagIcon;

// Register required hooks for nametags on startup
void NameTag_RegisterHooks();

#ifdef __cplusplus
extern "C" {
#endif

struct Actor;

// Registers a name tag to an actor with additional options applied
void NameTag_RegisterForActorWithOptions(Actor* actor, const char* text, NameTagOptions options);
// Registers a name tag to an actor. Multiple name tags can exist for the same actor
void NameTag_RegisterForActor(Actor* actor, const char* text);
// Changes the text color of all name tags of an actor
void NameTag_SetTextColorForActor(Actor* actor, Color_RGBA8 textColor);
// Shows only these symbols (NameTagIcon) before the text of all name tags of an actor
void NameTag_SetIconsForActor(Actor* actor, uint8_t icons);
// Puts all name tags of an actor at a height above its position, for example the top of its head
void NameTag_SetHeightForActor(Actor* actor, float height);
// Remove all name tags registered to a specific actor
void NameTag_RemoveAllForActor(Actor* actor);
// Remove all name tags that share the same tag identifier
void NameTag_RemoveAllByTag(const char* tag);

#ifdef __cplusplus
}

#include <array>
#include <vector>

// The outline of a symbol, in a square with a side of 1 and y down. For other places that show it, too.
const std::vector<std::array<float, 2>>& NameTag_GetIconShape(NameTagIcon icon);
#endif

#endif // NAMETAG_H
