// Thin float interface to the KR-106 engine (engine/engine.cpp, sd88me's port with 2x/4x oversampling and audible bender defaults).
#include "engine/engine.cpp"
#include "Engine.h"

namespace jnsynth
{
static Inst* I (void* p) { return static_cast<Inst*> (p); }
void* create()                        { return ::create (nullptr); }
void destroy (void* p)                { ::destroy (p); }
void prepare (void* p, double rate)   { I (p)->dsp.Reset (rate, 128); }
int index (void* p, const char* key)  { return I (p)->find (key); }
void set (void* p, int i, float v)    { I (p)->set (i, v); }
float get (void* p, int i)            { return I (p)->val[i]; }
void midi (void* p, const uint8_t* m, int n) { ::midi (p, m, n); }
void song (void* p, double ppq, double bpm, bool playing) { ::song_pos (p, ppq, bpm, playing ? 1 : 0, 0); }
int changed (void* p)                 { return I (p)->nchanged > 0 ? I (p)->changed[--I (p)->nchanged] : -1; }

void render (void* p, float* l, float* r, int n)
{
    NoDenormals nd;
    auto* e = I (p);
    for (int at = 0; at < n;)
    {
        const int len = n - at < 128 ? n - at : 128;
        float* ch[2] = { l + at, r + at };
        e->dsp.mMasterVol = e->master_vol;
        e->dsp.ProcessBlock (nullptr, ch, 2, len);
        at += len;
    }
}
}
