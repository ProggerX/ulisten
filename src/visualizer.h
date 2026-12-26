#ifndef ULISTEN_VISUALIZER_H
#define ULISTEN_VISUALIZER_H

#include <stddef.h>

typedef struct Visualizer Visualizer;

#define VISUALIZER_BARS 48

Visualizer *visualizer_new(void);
void visualizer_free(Visualizer *v);

int visualizer_start(Visualizer *v);
void visualizer_stop(Visualizer *v);
int visualizer_fd(const Visualizer *v);
int visualizer_handle_fd(Visualizer *v);
int visualizer_tick(Visualizer *v, int playing);
const float *visualizer_bars(const Visualizer *v, int *count);

#endif
