#ifndef MODES_H
#define MODES_H

#include "canvas.h"
#include "config.h"

typedef struct {
    void *state;
    ModeId id;
    int width;
    int height;
} ModeInstance;

int mode_init(ModeInstance *inst, ModeId id, int width, int height, const Config *cfg);
void mode_resize(ModeInstance *inst, int width, int height, const Config *cfg);
void mode_clear(ModeInstance *inst, const Config *cfg);
void mode_randomize(ModeInstance *inst, const Config *cfg);
void mode_on_mouse(ModeInstance *inst, int x, int y, int btn, int drag, int release, const Config *cfg);
void mode_update(ModeInstance *inst, double dt, const Config *cfg);
void mode_render(const ModeInstance *inst, Canvas *c, int view_h, const Config *cfg);
void mode_free(ModeInstance *inst);

#endif
