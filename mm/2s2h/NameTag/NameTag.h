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
// Puts all name tags of an actor at a height above its position, for example the top of its head
void NameTag_SetHeightForActor(Actor* actor, float height);
// Remove all name tags registered to a specific actor
void NameTag_RemoveAllForActor(Actor* actor);
// Remove all name tags that share the same tag identifier
void NameTag_RemoveAllByTag(const char* tag);

#ifdef __cplusplus
}
#endif

#endif // NAMETAG_H
