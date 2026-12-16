#ifndef MM_ONLINE_REMOTE_TEXT_H
#define MM_ONLINE_REMOTE_TEXT_H

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MMONLINE_TEXT_SIZE 200

// What a textbox shows at one moment. It is plain data, so it goes over the
// network as it is, between clients that run the same build.
typedef struct {
    char text[MMONLINE_TEXT_SIZE]; // decoded: names, prices and times are filled in
    f32 charScale;
    u16 drawPos;
    u16 length;
    u16 itemId;
    s16 textX;
    s16 textY;
    s16 lineIndent[3];
    s16 lineHeight;
    s16 lineCount;
    s16 choiceY[3];
    s16 boxX;
    s16 boxY;
    s16 wideBoxWidth;
    s16 wideBoxScale;
    s16 iconX;
    s16 iconY;
    s16 iconSize;
    s16 color[3];
    s16 alpha;
    s16 codeBufOffset;
    u8 boxType;
    u8 endType;
    u8 choiceIndex;
    u8 choiceNum;
    u8 hasText;  // the box is open and not only growing
    u8 endIcon;  // number of the icon below the text
    u8 showIcon; // the text waits for a button
} MMOnlineTextState;

// Reads the textbox that is open now. Returns false when there is none that
// another player can see.
s32 Message_CaptureText(PlayState* play, MMOnlineTextState* text);

// Draws a textbox of another player. The message system of this machine must be
// idle, and it stays so: there is no sound, no input and no event.
// `frame` counts up from 0 since the box opened.
void Message_DrawCapturedText(PlayState* play, Gfx** gfxP, const MMOnlineTextState* text, s32 frame);

#ifdef __cplusplus
}
#endif

#endif // MM_ONLINE_REMOTE_TEXT_H
