// Keep upstream CPU/PPU timing and choose whether to draw independently of audio.
#include <nes.c>

void fc_core_step(bool draw)
{
    nes_renderframe(draw);
    system_video(draw);
}

void fc_core_begin(void)
{
    osd_setsound(nes_context->apu->process);
    nes_context->scanline_cycles = 0;
    nes_setfiq(nes_context->fiq_state);
}
