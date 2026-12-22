// vblanklag ARM9: how soon a press shows, for core.frame_at_vblank (melonDS patch 0440). As a DS game does, it waits
// for VBlank's start each frame, reads the keys there, and answers in the next frame's picture: engine A's backdrop
// (the whole top screen, no layer on) red while A is held, black otherwise. With headless.input pressing A from
// frame N, the first dump that shows red says how many runs the press took to show (one fewer with
// core.frame_at_vblank: the keys set before a run are read at its start, not three quarters into it).
typedef unsigned int u32; typedef unsigned short u16;
#define R32(a) (*(volatile u32 *)(a))
#define R16(a) (*(volatile u16 *)(a))
#define VCOUNT R16(0x04000006)
#define KEYINPUT R16(0x04000130)
#define POWCNT1 R32(0x04000304)

int main(void) {
    POWCNT1 = 0x8203;               // the screens, both 2D engines, engine A on the top screen
    R32(0x04000000) = 0x00010000;   // engine A: graphics, no layer: the backdrop alone
    R32(0x04001000) = 0x00010000;   // engine B: the same
    R16(0x05000000) = 0;            // engine A's backdrop: black
    R16(0x05000400) = 0;            // engine B's
    for (;;) {
        while (VCOUNT != 192) ;
        R16(0x05000000) = (KEYINPUT & 1) ? 0 : 0x001F;  // A held (KEYINPUT is 0 for a held key): red
        while (VCOUNT == 192) ;
    }
}
