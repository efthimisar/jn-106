// JN-106 (Prisma Audio): VST3 around the KR-106 engine, with the seven-page panel.
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <BinaryData.h>
#include <atomic>
#include <map>
#include "Engine.h"

using namespace juce;

// Panel order: page by page, one column per control (so a host's pages of 8 match the panel).
static const char* const pages[7][8] = {
    { "bank", "patch", "master_vol", "tuning", "porta_mode", "porta_rate", "hold", "pitch" },
    { "octave", "pulse", "saw", "sub_sw", "dco_sub", "dco_noise", "dco_pwm", "pwm_mode" },
    { "hpf", "vcf_freq", "vcf_res", "vcf_env_inv", "vcf_env", "vcf_lfo", "vcf_kbd", "vca_level" },
    { "env_a", "env_d", "env_s", "env_r", "vca_mode", "chorus_off", "chorus_i", "chorus_ii" },
    { "lfo_rate", "lfo_delay", "lfo_mode", "dco_lfo", "bender_dco", "bender_vcf", "bender_lfo", "mod" },
    { "arpeggio", "arp_mode", "arp_range", "arp_rate", "arp_sync", "arp_div", "arp_limit_kbd", "transpose" },
    { "adsr_mode", "oversample", "osc_mode", "ignore_vel", "mono_retrig", nullptr, nullptr, nullptr } };
static const char* const pageNames[7] = { "PLAY", "DCO", "FILTER", "ENV", "LFO", "ARP", "SYSTEM" };

struct Spec
{
    String key, name;
    StringArray options;
    float lo = 0, hi = 1, def = 0;
    RangedAudioParameter* param = nullptr;
    int engine = -1;                       // engine parameter, -1 for bank / patch / pitch / mod
    float value() const { return param->convertFrom0to1 (param->getValue()); }
};

class Processor : public AudioProcessor, private AsyncUpdater
{
public:
    Processor() : AudioProcessor (BusesProperties().withOutput ("Output", AudioChannelSet::stereo(), true))
    {
        synth = jnsynth::create();
        presets = JSON::parse (String::fromUTF8 (BinaryData::presets_json, BinaryData::presets_jsonSize))["presets"];
        const auto table = JSON::parse (String::fromUTF8 (BinaryData::params_json, BinaryData::params_jsonSize))["params"];
        for (int pg = 0; pg < 7; ++pg)
            for (int c = 0; c < 8 && pages[pg][c] != nullptr; ++c)
                addSpec (pages[pg][c], table);
        jassert (specs.size() == 53);
        for (auto& s : specs) seen.push_back (s.value());
        pending.reset (new std::atomic<float>[specs.size()]);
        for (size_t i = 0; i < specs.size(); ++i) pending[i] = unset;
        bankI = find ("bank"); patchI = find ("patch");
        loadPreset (0);
        handleAsyncUpdate();
    }
    ~Processor() override { cancelPendingUpdate(); jnsynth::destroy (synth); }

    std::vector<Spec> specs;
    int find (const String& key) const
    {
        for (size_t i = 0; i < specs.size(); ++i) if (specs[i].key == key) return (int) i;
        return -1;
    }
    String patchName() const
    {
        const int n = roundToInt (specs[(size_t) bankI].value()) * 64 + roundToInt (specs[(size_t) patchI].value());
        return presets[n]["name"].toString().substring (4);
    }

    void prepareToPlay (double rate, int) override { jnsynth::prepare (synth, rate); }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override { return l.getMainOutputChannelSet() == AudioChannelSet::stereo(); }

    void processBlock (AudioBuffer<float>& audio, MidiBuffer& midi) override
    {
        if (restored.exchange (false))     // saved state: keep its values, do not reload the patch over them
            for (size_t i = 0; i < specs.size(); ++i) { seen[i] = specs[i].value(); apply ((int) i, seen[i]); }
        bool newPatch = false;
        for (size_t i = 0; i < specs.size(); ++i)
        {
            const float v = specs[i].value();
            if (approximatelyEqual (v, seen[i])) continue;
            seen[i] = v;
            if ((int) i == bankI || (int) i == patchI) newPatch = true; else apply ((int) i, v);
        }
        if (newPatch) loadPreset (roundToInt (seen[(size_t) bankI]) * 64 + roundToInt (seen[(size_t) patchI]));

        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition())
                jnsynth::song (synth, pos->getPpqPosition().orFallback (0.0), pos->getBpm().orFallback (0.0), pos->getIsPlaying());

        const int total = audio.getNumSamples();
        auto* l = audio.getWritePointer (0);
        auto* r = audio.getWritePointer (1);
        int at = 0;
        for (const auto m : midi)
        {
            const int t = jlimit (at, total, m.samplePosition);
            if (t > at) jnsynth::render (synth, l + at, r + at, t - at);
            at = t;
            if (m.numBytes <= 3) jnsynth::midi (synth, m.data, m.numBytes);
        }
        if (total > at) jnsynth::render (synth, l + at, r + at, total - at);

        for (int e = jnsynth::changed (synth); e >= 0; e = jnsynth::changed (synth))   // CC, sustain pedal, chorus off
            for (size_t i = 0; i < specs.size(); ++i)
                if (specs[i].engine == e) { pending[i] = jnsynth::get (synth, e); triggerAsyncUpdate(); }
    }

    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "JN-106"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 8.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const String getProgramName (int) override { return {}; }
    void changeProgramName (int, const String&) override {}

    void getStateInformation (MemoryBlock& out) override
    {
        XmlElement xml ("JN106");
        for (auto& s : specs) xml.setAttribute (s.key, (double) s.value());
        xml.setAttribute ("page", page.load());
        copyXmlToBinary (xml, out);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size))
        {
            for (auto& s : specs)
                if (xml->hasAttribute (s.key))
                    s.param->setValueNotifyingHost (s.param->convertTo0to1 ((float) xml->getDoubleAttribute (s.key)));
            page = jlimit (0, 6, xml->getIntAttribute ("page"));
            restored = true;
        }
    }

    std::atomic<int> page { 0 };

private:
    static constexpr float unset = -1000.0f;
    void* synth = nullptr;
    var presets;
    std::vector<float> seen;
    std::unique_ptr<std::atomic<float>[]> pending;   // values to show in the host, set from the audio thread
    std::atomic<bool> restored { false };
    int bankI = 0, patchI = 1;

    void addSpec (const String& key, const var& table)
    {
        Spec s; s.key = key;
        for (const auto& p : *table.getArray())
            if (p["key"].toString() == key)
            {
                s.name = p["name"].toString();
                if (auto* o = p["options"].getArray())
                {
                    for (const auto& x : *o) s.options.add (x.toString());
                    s.def = (float) jmax (0, s.options.indexOf (p["default"].toString()));
                }
                else { s.lo = (float) p["min"]; s.hi = (float) p["max"]; s.def = (float) p["default"]; }
            }
        if (key == "bank")  { s.name = "Bank"; s.options = { "60 A", "60 B", "106 A", "106 B" }; }
        if (key == "patch") { s.name = "Patch"; for (int n = 0; n < 64; ++n) s.options.add (String (n / 8 + 1) + String (n % 8 + 1)); }
        if (key == "pitch") { s.name = "Pitch Bend"; s.lo = -1; }
        if (key == "mod")   { s.name = "Mod Wheel"; }
        if (s.options.isEmpty())
        {
            auto* f = new AudioParameterFloat ({ key, 1 }, s.name, NormalisableRange<float> (s.lo, s.hi), s.def);
            s.param = f;
        }
        else
        {
            auto* c = new AudioParameterChoice ({ key, 1 }, s.name, s.options, (int) s.def);
            s.param = c;
        }
        s.engine = jnsynth::index (synth, key.toRawUTF8());
        addParameter (s.param);
        specs.push_back (s);
    }

    void apply (int i, float v)
    {
        auto& s = specs[(size_t) i];
        if (s.key == "pitch")
        {
            const int b = jlimit (0, 16383, roundToInt (v * 8192.0f) + 8192);
            const uint8_t m[3] = { 0xE0, (uint8_t) (b & 127), (uint8_t) (b >> 7) };
            jnsynth::midi (synth, m, 3);
        }
        else if (s.key == "mod")
        {
            const uint8_t m[3] = { 0xB0, 1, (uint8_t) roundToInt (v * 127.0f) };
            jnsynth::midi (synth, m, 3);
        }
        else if (s.engine >= 0)
        {
            jnsynth::set (synth, s.engine, v);
            if (s.key == "chorus_off" && v > 0.5f) { pending[(size_t) i] = 0.0f; triggerAsyncUpdate(); }   // a key, not a state
        }
    }

    void loadPreset (int n)
    {
        const auto values = presets[n]["values"];
        for (size_t i = 0; i < specs.size(); ++i)
        {
            const Identifier key (specs[i].key);
            if (! values.hasProperty (key)) continue;
            const var x = values[key];
            const float v = x.isString() ? (float) specs[i].options.indexOf (x.toString()) : (float) x;
            if (specs[i].engine >= 0) jnsynth::set (synth, specs[i].engine, v);
            pending[i] = v;
        }
        triggerAsyncUpdate();
    }

    void handleAsyncUpdate() override
    {
        for (size_t i = 0; i < specs.size(); ++i)
        {
            const float v = pending[i].exchange (unset);
            if (v != unset) specs[i].param->setValueNotifyingHost (specs[i].param->convertTo0to1 (v));
        }
    }
};

// The panel is drawn at its native 960 x 237 (two 480 px halves, as on a pair of hardware screens) under a row of page tabs.
class Panel : public Component, private Timer
{
public:
    static constexpr int W = 960, H = 271, top = 34;
    explicit Panel (Processor& p) : proc (p) { setSize (W, H); startTimerHz (30); }

    void paint (Graphics& g) override
    {
        const int pg = proc.page.load();
        g.fillAll (Colour (0xff101012));
        for (int i = 0; i < 7; ++i)
        {
            const Rectangle<int> tab (i * W / 7 + 3, 4, W / 7 - 6, top - 8);
            g.setColour (Colour (i == pg ? 0xffda423b : 0xff38383b)); g.fillRoundedRectangle (tab.toFloat(), 4.0f);
            g.setColour (Colour (0xfff4efdc)); g.setFont (FontOptions (14.0f, Font::bold));
            g.drawText (pageNames[i], tab, Justification::centred);
        }
        g.drawImageAt (image ("jn106p" + String (pg + 1) + "-left.png"), 0, top);
        g.drawImageAt (image ("jn106p" + String (pg + 1) + "-right.png"), 480, top);
        for (int c = 0; c < 8 && pages[pg][c] != nullptr; ++c)
        {
            const auto& s = proc.specs[(size_t) proc.find (pages[pg][c])];
            const int x = 60 + c * 120;
            const int frame = jlimit (0, 63, roundToInt (s.param->getValue() * 63.0f));
            g.drawImage (image (s.key + ".png"), x - 55, top + 66, 110, 124, 0, frame * 124, 110, 124);
            String text = s.options.isEmpty() ? String (s.value(), 2) : s.options[roundToInt (s.value())];
            if (s.key == "patch") text = proc.patchName();
            if (s.key == "chorus_off") text = {};
            g.setColour (Colour (0xfff4efdc)); g.setFont (FontOptions (15.0f, Font::bold));
            g.drawText (text, x - 58, top + 208, 116, 20, Justification::centred);
        }
    }

    void mouseDown (const MouseEvent& e) override
    {
        drag = -1;
        if (e.y < top) { proc.page = jlimit (0, 6, e.x * 7 / W); repaint(); return; }
        const int i = at (e);
        if (i < 0) return;
        auto& s = proc.specs[(size_t) i];
        const int col = jlimit (0, 7, e.x / 120), x = e.x - col * 120, y = e.y - top;
        if (s.key == "bank")          // two rows of buttons: 60 / 106, A / B
        {
            const int cur = roundToInt (s.value()), side = x < 60 ? 0 : 1;
            choose (s, y < 130 ? side * 2 + cur % 2 : (cur / 2) * 2 + side);
        }
        else if (s.key == "octave")   choose (s, jlimit (0, 2, (x - 6) / 36));
        else if (s.options.size() == 2 && s.key != "lfo_mode" && s.key != "adsr_mode" && s.key != "vca_mode"
                 && s.key != "vcf_env_inv" && s.key != "oversample" && s.key != "osc_mode" && s.key != "ignore_vel"
                 && s.key != "arp_limit_kbd" && s.key != "mono_retrig")
            choose (s, s.value() > 0.5f ? 0 : 1);            // push buttons
        else
        {
            drag = i; dragStart = s.param->getValue(); moved = false;
            s.param->beginChangeGesture();
        }
    }
    void mouseDrag (const MouseEvent& e) override
    {
        if (drag < 0 || std::abs (e.getDistanceFromDragStartY()) < 3) return;
        moved = true;
        auto& s = proc.specs[(size_t) drag];
        const float range = s.key == "patch" ? 640.0f : 180.0f;
        const float dir = s.options.isEmpty() || s.key == "patch" ? -1.0f : 1.0f;     // switches list downwards
        s.param->setValueNotifyingHost (jlimit (0.0f, 1.0f, dragStart + dir * (float) e.getDistanceFromDragStartY() / range));
        repaint();
    }
    void mouseUp (const MouseEvent&) override
    {
        if (drag < 0) return;
        auto& s = proc.specs[(size_t) drag];
        if (! moved && ! s.options.isEmpty() && s.key != "patch")   // a click steps a switch
            s.param->setValueNotifyingHost (s.param->convertTo0to1 ((float) ((roundToInt (s.value()) + 1) % s.options.size())));
        s.param->endChangeGesture();
        drag = -1; repaint();
    }
    void mouseDoubleClick (const MouseEvent& e) override
    {
        const int i = at (e);
        if (i >= 0 && proc.specs[(size_t) i].options.isEmpty())
            proc.specs[(size_t) i].param->setValueNotifyingHost (proc.specs[(size_t) i].param->getDefaultValue());
    }
    void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
    {
        const int i = at (e);
        if (i < 0 || w.deltaY == 0) return;
        auto& s = proc.specs[(size_t) i];
        const float step = s.options.isEmpty() ? 0.02f : 1.0f / (float) (s.options.size() - 1);
        s.param->setValueNotifyingHost (jlimit (0.0f, 1.0f, s.param->getValue() + (w.deltaY > 0 ? step : -step)));
        repaint();
    }

private:
    Processor& proc;
    std::map<String, Image> images;
    int drag = -1;
    float dragStart = 0;
    bool moved = false;

    void timerCallback() override { repaint(); }
    int at (const MouseEvent& e) const
    {
        const int c = e.x / 120, pg = proc.page.load();
        if (e.y < top || c < 0 || c > 7 || pages[pg][c] == nullptr) return -1;
        return proc.find (pages[pg][c]);
    }
    void choose (Spec& s, int v)
    {
        s.param->beginChangeGesture();
        s.param->setValueNotifyingHost (s.param->convertTo0to1 ((float) v));
        s.param->endChangeGesture();
        repaint();
    }
    Image image (const String& file)
    {
        auto& img = images[file];
        if (img.isNull())
            for (int i = 0; i < BinaryData::namedResourceListSize; ++i)
                if (file == BinaryData::originalFilenames[i])
                {
                    int n = 0;
                    const char* d = BinaryData::getNamedResource (BinaryData::namedResourceList[i], n);
                    img = ImageFileFormat::loadFrom (d, (size_t) n);
                }
        return img;
    }
};

class Editor : public AudioProcessorEditor
{
public:
    explicit Editor (Processor& p) : AudioProcessorEditor (p), panel (p)
    {
        addAndMakeVisible (panel);
        setResizable (true, true);
        getConstrainer()->setFixedAspectRatio ((double) Panel::W / Panel::H);
        setResizeLimits (Panel::W, Panel::H, Panel::W * 2, Panel::H * 2);
        setSize (Panel::W * 5 / 4, Panel::H * 5 / 4);
    }
    void resized() override { panel.setTransform (AffineTransform::scale ((float) getWidth() / Panel::W)); }
private:
    Panel panel;
};

AudioProcessorEditor* Processor::createEditor() { return new Editor (*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
