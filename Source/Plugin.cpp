// JN-106 (Prisma Audio): VST3 around the KR-106 engine, with a one-window panel and seven hardware-screen pages.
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
    { "adsr_mode", "oversample", "osc_mode", "ignore_vel", "mono_retrig", "init", nullptr, nullptr } };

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
        jassert (specs.size() == 54);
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
    std::atomic<bool> initPatch { false };    // ο καθαρός ήχος INIT, ώσπου να διαλεχτεί άλλο patch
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

        const uint32 w = scopePos.load (std::memory_order_relaxed);
        for (int n = 0; n < total; ++n) scope[(w + (uint32) n) % scopeSize].store (l[n], std::memory_order_relaxed);
        scopePos.store (w + (uint32) total, std::memory_order_release);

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
        xml.setAttribute ("initPatch", initPatch.load());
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
            initPatch = xml->getBoolAttribute ("initPatch");
            restored = true;
        }
    }

    std::atomic<int> page { 0 };
    static constexpr uint32 scopeSize = 4096;            // τελευταία δείγματα εξόδου για τον παλμογράφο
    std::array<std::atomic<float>, scopeSize> scope {};
    std::atomic<uint32> scopePos { 0 };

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
        if (key == "init")  { s.name = "Init"; s.options = { "Off", "On" }; }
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
        if (s.key == "init")          // πλήκτρο: φορτώνει τον καθαρό ήχο και επιστρέφει στο Off
        {
            if (v > 0.5f) { loadInit(); pending[(size_t) i] = 0.0f; triggerAsyncUpdate(); }
        }
        else if (s.key == "pitch")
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

    void loadInit()      // μόνο saw, ανοιχτό φίλτρο, χωρίς chorus και διαμόρφωση
    {
        loadValues (JSON::parse (R"({ "adsr_mode": "J106", "lfo_rate": 0.24, "lfo_delay": 0, "lfo_mode": "Auto", "octave": "8'",
            "dco_lfo": 0, "dco_pwm": 0.5, "pwm_mode": "Manual", "pulse": "Off", "saw": "On", "sub_sw": "Off", "dco_sub": 0, "dco_noise": 0,
            "hpf": "1", "vcf_freq": 1, "vcf_res": 0, "vcf_env_inv": "Normal", "vcf_env": 0, "vcf_lfo": 0, "vcf_kbd": 0,
            "vca_mode": "Env", "vca_level": 0.5, "env_a": 0, "env_d": 0.25, "env_s": 1, "env_r": 0.15, "chorus_i": "Off", "chorus_ii": "Off" })"));
        initPatch = true;
    }
    void loadPreset (int n)
    {
        initPatch = false;
        loadValues (presets[n]["values"]);
    }
    void loadValues (const var& values)
    {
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

// One window with every control, in the same artwork as the hardware-screen pages: a top strip (patch name, scope) over four rows.
class Panel : public Component, private Timer
{
public:
    static constexpr int W = 1680, H = 1056, top = 96, rowH = 240;
    explicit Panel (Processor& p) : proc (p)
    {
        setSize (W, H);
        setOpaque (true);
        layout();
        startTimerHz (30);
    }

    void paint (Graphics& g) override
    {
        if (back.isNull()) drawBack();
        g.drawImageAt (back, 0, 0);
        for (const auto& c : cells)
        {
            if (! g.clipRegionIntersects (c.area)) continue;
            const auto& s = proc.specs[(size_t) c.spec];
            const int frame = jlimit (0, 63, roundToInt (s.param->getValue() * 63.0f));
            g.drawImage (image (s.key + ".png"), c.area.getX() + 5, c.area.getY() + 26, 110, 124, 0, frame * 124, 110, 124);
            String text = s.options.isEmpty() ? String (s.value(), 2) : s.options[roundToInt (s.value())];
            if (s.key == "chorus_off") text = {};
            g.setColour (cream); g.setFont (FontOptions (15.0f, Font::bold));
            g.drawText (text, c.area.getX() + 2, c.area.getY() + 168, 116, 20, Justification::centred);
        }
        if (g.clipRegionIntersects (nameBox))
        {
            const auto bank = proc.specs[(size_t) proc.find ("bank")];
            const auto patch = proc.specs[(size_t) proc.find ("patch")];
            g.setColour (Colour (0xffff6046)); g.setFont (FontOptions (24.0f, Font::bold));
            g.drawText (proc.initPatch ? String ("INIT") : bank.options[roundToInt (bank.value())] + " " + patch.options[roundToInt (patch.value())] + "   " + proc.patchName(),
                        nameBox, Justification::centred);
        }
        if (g.clipRegionIntersects (scopeBox)) drawScope (g);
    }

    void mouseDown (const MouseEvent& e) override
    {
        drag = -1;
        if (prevBox.contains (e.getPosition())) { step (-1); return; }
        if (nextBox.contains (e.getPosition())) { step (1); return; }
        if (initBox.contains (e.getPosition())) { choose (proc.specs[(size_t) proc.find ("init")], 1); return; }
        const auto* c = at (e);
        if (c == nullptr) return;
        auto& s = proc.specs[(size_t) c->spec];
        const int x = e.x - c->area.getX(), y = e.y - c->area.getY() + 40;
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
            drag = c->spec; dragStart = s.param->getValue(); moved = false;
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
    }
    void mouseUp (const MouseEvent&) override
    {
        if (drag < 0) return;
        auto& s = proc.specs[(size_t) drag];
        if (! moved && ! s.options.isEmpty() && s.key != "patch")   // a click steps a switch
            s.param->setValueNotifyingHost (s.param->convertTo0to1 ((float) ((roundToInt (s.value()) + 1) % s.options.size())));
        s.param->endChangeGesture();
        drag = -1;
    }
    void mouseDoubleClick (const MouseEvent& e) override
    {
        const auto* c = at (e);
        if (c != nullptr && proc.specs[(size_t) c->spec].options.isEmpty())
            proc.specs[(size_t) c->spec].param->setValueNotifyingHost (proc.specs[(size_t) c->spec].param->getDefaultValue());
    }
    void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
    {
        const auto* c = at (e);
        if (c == nullptr || w.deltaY == 0) return;
        auto& s = proc.specs[(size_t) c->spec];
        const float step = s.options.isEmpty() ? 0.02f : 1.0f / (float) (s.options.size() - 1);
        s.param->setValueNotifyingHost (jlimit (0.0f, 1.0f, s.param->getValue() + (w.deltaY > 0 ? step : -step)));
    }

private:
    struct Cell { Rectangle<int> area; int spec = 0; float shown = -1.0f; };
    struct Group { const char* title; bool blue; int row, x, width; };
    Processor& proc;
    std::vector<Cell> cells;
    std::vector<Group> groups;
    std::map<String, Image> images;
    Image back;
    const Colour cream { 0xfff4efdc }, red { 0xffda423b }, blue { 0xff6faef0 };
    const Rectangle<int> prevBox { 196, 30, 44, 46 }, nameBox { 250, 26, 450, 54 }, nextBox { 710, 30, 44, 46 }, initBox { 770, 30, 92, 46 }, scopeBox { 880, 22, 780, 64 };
    int drag = -1;
    float dragStart = 0;
    bool moved = false, scopeQuiet = false, shownInit = false;

    void layout()
    {
        auto group = [this] (int row, const char* title, bool isBlue, std::initializer_list<const char*> keys)
        {
            int x = 0;
            for (const auto& g : groups) if (g.row == row) x = g.x + g.width;
            groups.push_back ({ title, isBlue, row, x, (int) keys.size() * 120 });
            for (auto* key : keys)
            {
                cells.push_back ({ { x, top + row * rowH + 40, 120, 190 }, proc.find (key), -1.0f });
                x += 120;
            }
        };
        group (0, "PATCH", true, { "bank", "patch" });
        group (0, "LFO", false, { "lfo_rate", "lfo_delay", "lfo_mode" });
        group (0, "DCO", false, { "octave", "dco_lfo", "dco_pwm", "pwm_mode", "pulse", "saw", "sub_sw", "dco_sub", "dco_noise" });
        group (1, "HPF", false, { "hpf" });
        group (1, "VCF", false, { "vcf_freq", "vcf_res", "vcf_env_inv", "vcf_env", "vcf_lfo", "vcf_kbd" });
        group (1, "VCA", false, { "vca_mode", "vca_level" });
        group (1, "ENV", false, { "env_a", "env_d", "env_s", "env_r" });
        group (1, "VOLUME", false, { "master_vol" });
        group (2, "CHORUS", true, { "chorus_off", "chorus_i", "chorus_ii" });
        group (2, "ARPEGGIO", true, { "arpeggio", "arp_mode", "arp_range", "arp_rate" });
        group (2, "CLOCK", true, { "arp_sync", "arp_div" });
        group (2, "KEYBOARD", false, { "arp_limit_kbd", "transpose", "hold" });
        group (2, "PORTAMENTO", false, { "porta_mode", "porta_rate" });
        group (3, "TUNE", false, { "tuning" });
        group (3, "BENDER", false, { "pitch", "bender_dco", "bender_vcf", "bender_lfo", "mod" });
        group (3, "SYSTEM", false, { "adsr_mode", "oversample", "osc_mode", "ignore_vel", "mono_retrig" });
        jassert (cells.size() == proc.specs.size() - 1);      // το INIT είναι το κουμπί στην πάνω λωρίδα
    }

    // Everything that never moves, drawn once: panel colour, printed labels (cut from the page art), bars, titles, boxes.
    void drawBack()
    {
        back = Image (Image::RGB, W, H, true);
        Graphics g (back);
        g.fillAll (Colour (0xff101012));
        const Image shade = image ("jn106p4-left.png");       // μια κάθετη λωρίδα του φόντου των σελίδων
        g.drawImage (shade, 0, 0, W, 90, 118, 40, 1, 90);
        for (int r = 0; r < 4; ++r) g.drawImage (shade, 0, top + r * rowH, W, 237, 118, 0, 1, 237);
        for (const auto& c : cells)
        {
            const auto& key = proc.specs[(size_t) c.spec].key;
            for (int pg = 0; pg < 7; ++pg)
                for (int i = 0; i < 8; ++i)
                    if (pages[pg][i] != nullptr && key == pages[pg][i])
                        g.drawImage (image ("jn106p" + String (pg + 1) + (i < 4 ? "-left.png" : "-right.png")),
                                     c.area.getX(), c.area.getY(), 120, 154, (i % 4) * 120, 40, 120, 154);
        }
        for (const auto& gr : groups)
        {
            const int y = top + gr.row * rowH;
            g.setColour (gr.blue ? blue : red);
            g.fillRect (gr.x + 6, y + 8, gr.width - 12, 9);
            g.fillRect (gr.x + 6, y + 196, gr.width - 12, 3);
            g.setColour (cream); g.setFont (FontOptions (13.0f, Font::bold));
            g.drawText (gr.title, gr.x, y + 21, gr.width, 18, Justification::centred);
            g.setColour (Colour (0xff848486));
            g.fillRect (gr.x + gr.width - 1, y + 12, 1, 182);
        }
        const int logoY = top + 3 * rowH;          // λογότυπο στις τρεις θέσεις που περισσεύουν
        g.drawImage (image ("jn106p7-right.png"), 1383, logoY + 40, 234, 154, 243, 40, 234, 154);
        g.setColour (blue);
        g.fillRect (1326, logoY + 8, W - 1332, 9);
        g.fillRect (1326, logoY + 196, W - 1332, 3);
        g.fillRect (6, 6, W - 12, 7);

        g.setColour (cream); g.setFont (FontOptions (40.0f, Font::bold));
        g.drawText ("JN-106", 28, 20, 160, 64, Justification::centredLeft);
        g.setColour (Colour (0xff280e0e)); g.fillRoundedRectangle (nameBox.toFloat(), 6.0f);
        g.setColour (Colour (0xffe8a03c)); g.fillRoundedRectangle (initBox.toFloat(), 5.0f);
        g.setColour (Colour (0xff1e1e20)); g.setFont (FontOptions (20.0f, Font::bold));
        g.drawText ("INIT", initBox, Justification::centred);
        for (const auto& b : { prevBox, nextBox })
        {
            g.setColour (Colour (0xffe8e2ce)); g.fillRoundedRectangle (b.toFloat(), 5.0f);
            Path arrow;
            const auto m = b.getCentre().toFloat();
            const float d = b == prevBox ? -1.0f : 1.0f;
            arrow.addTriangle (m.x + d * 9.0f, m.y, m.x - d * 7.0f, m.y - 11.0f, m.x - d * 7.0f, m.y + 11.0f);
            g.setColour (Colour (0xff1e1e20)); g.fillPath (arrow);
        }
    }

    void drawScope (Graphics& g)
    {
        g.setColour (Colour (0xff0e1012)); g.fillRoundedRectangle (scopeBox.toFloat(), 6.0f);
        constexpr int shown = 1024, window = 2048;
        std::array<float, (size_t) window> v {};
        const uint32 w = proc.scopePos.load (std::memory_order_acquire);
        float peak = 0.0f;
        for (int i = 0; i < window; ++i)
        {
            v[(size_t) i] = proc.scope[(w - (uint32) window + (uint32) i) % Processor::scopeSize].load (std::memory_order_relaxed);
            peak = jmax (peak, std::abs (v[(size_t) i]));
        }
        int start = window - shown;                 // σταθερή εικόνα: αρχίζουμε σε ανοδικό πέρασμα από το μηδέν
        for (int i = window - shown; i > 0; --i)
            if (v[(size_t) i - 1] <= 0.0f && v[(size_t) i] > 0.0f) { start = i; break; }
        const float gain = 26.0f / jmax (0.1f, peak);
        const auto box = scopeBox.toFloat().reduced (12.0f, 4.0f);
        Path p;
        for (int i = 0; i < shown; i += 2)
        {
            const float x = box.getX() + box.getWidth() * (float) i / (float) (shown - 1);
            const float y = box.getCentreY() - v[(size_t) (start + i)] * gain;
            if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
        }
        g.setColour (blue); g.strokePath (p, PathStrokeType (2.0f));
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

    // Ξαναζωγραφίζεται μόνο ό,τι άλλαξε.
    void timerCallback() override
    {
        bool patchChanged = false;
        for (auto& c : cells)
        {
            const auto& s = proc.specs[(size_t) c.spec];
            const float v = s.param->getValue();
            if (approximatelyEqual (v, c.shown)) continue;
            c.shown = v;
            patchChanged = patchChanged || s.key == "bank" || s.key == "patch";
            repaint (c.area);
        }
        if (patchChanged || shownInit != proc.initPatch) repaint (nameBox);
        shownInit = proc.initPatch;
        float peak = 0.0f;
        for (const auto& x : proc.scope) peak = jmax (peak, std::abs (x.load (std::memory_order_relaxed)));
        const bool quiet = peak < 1.0e-4f;
        if (! (quiet && scopeQuiet)) repaint (scopeBox);
        scopeQuiet = quiet;
    }

    const Cell* at (const MouseEvent& e) const
    {
        for (const auto& c : cells) if (c.area.contains (e.getPosition())) return &c;
        return nullptr;
    }
    void choose (Spec& s, int v)
    {
        s.param->beginChangeGesture();
        s.param->setValueNotifyingHost (s.param->convertTo0to1 ((float) v));
        s.param->endChangeGesture();
    }
    void step (int d)             // προηγούμενος / επόμενος ήχος, και στις τέσσερις ομάδες
    {
        auto& bank = proc.specs[(size_t) proc.find ("bank")];
        auto& patch = proc.specs[(size_t) proc.find ("patch")];
        const int n = (roundToInt (bank.value()) * 64 + roundToInt (patch.value()) + d + 256) % 256;
        if (roundToInt (bank.value()) != n / 64) choose (bank, n / 64);
        choose (patch, n % 64);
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
        setResizeLimits (Panel::W / 2, Panel::H / 2, Panel::W * 3 / 2, Panel::H * 3 / 2);
        setSize (Panel::W * 3 / 4, Panel::H * 3 / 4);
    }
    void resized() override { panel.setTransform (AffineTransform::scale ((float) getWidth() / Panel::W)); }
private:
    Panel panel;
};

AudioProcessorEditor* Processor::createEditor() { return new Editor (*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
