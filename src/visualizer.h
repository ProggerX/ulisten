#ifndef ULISTEN_VISUALIZER_H
#define ULISTEN_VISUALIZER_H

#include <stddef.h>

typedef struct Visualizer Visualizer;

#define VISUALIZER_BARS 48
#define VISUALIZER_DEFAULT_FPS 30
#define VISUALIZER_MIN_FPS 5
#define VISUALIZER_MAX_FPS 120

Visualizer *visualizer_new(int fps);
void visualizer_free(Visualizer *v);
void visualizer_set_fps(Visualizer *v, int fps);

int visualizer_start(Visualizer *v);
void visualizer_stop(Visualizer *v);
int visualizer_fd(const Visualizer *v);
int visualizer_handle_fd(Visualizer *v);
int visualizer_tick(Visualizer *v, int playing);
const float *visualizer_bars(const Visualizer *v, int *count);

#endif
