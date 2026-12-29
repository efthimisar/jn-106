#pragma once
#include <stdint.h>
namespace jnsynth
{
void* create();
void destroy (void*);
void prepare (void*, double rate);
int index (void*, const char* key);
void set (void*, int i, float v);
float get (void*, int i);
void midi (void*, const uint8_t*, int);
void song (void*, double ppq, double bpm, bool playing);
int changed (void*);                 // a parameter the engine moved itself, or -1
void render (void*, float* l, float* r, int n);
}
