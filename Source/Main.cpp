#include <juce_audio_utils/juce_audio_utils.h>
#include <complex>
using namespace juce;

static constexpr int numInputs = 8, numStrips = 11, maxBlock = 8192, numSlots = 8, stripWidth = 130;
static const Colour bg (0xff0f1116), panel (0xff1a1e26), accent (0xff19c3b1), empty (0xff232833);

struct Look : LookAndFeel_V4
{
    Look()
    {
        setColour (ResizableWindow::backgroundColourId, bg);
        setColour (TextButton::buttonColourId, empty);
        setColour (ComboBox::backgroundColourId, bg);
        setColour (ComboBox::outlineColourId, empty);
        setColour (PopupMenu::backgroundColourId, panel);
        setColour (PopupMenu::highlightedBackgroundColourId, accent.darker());
        setColour (Slider::trackColourId, accent);
        setColour (Slider::thumbColourId, Colours::whitesmoke);
        setColour (Slider::textBoxOutlineColourId, Colours::transparentBlack);
    }
    void drawLinearSlider (Graphics& g, int x, int y, int w, int h, float pos, float lo, float hi,
                           Slider::SliderStyle style, Slider& sl) override
    {
        if (style != Slider::LinearVertical) { LookAndFeel_V4::drawLinearSlider (g, x, y, w, h, pos, lo, hi, style, sl); return; }
        const float cx = (float) x + (float) w * 0.5f;
        g.setColour (Colour (0xff3a4250));
        g.fillRoundedRectangle (cx - 3.0f, (float) y, 6.0f, (float) h, 3.0f);
        g.setColour (Colours::whitesmoke);
        g.fillRoundedRectangle (cx - 16.0f, pos - 8.0f, 32.0f, 16.0f, 3.0f);
    }
};

struct Slot : TextButton
{
    std::function<void (bool)> onSlot;
    void clicked (const ModifierKeys& m) override { if (onSlot) onSlot (m.isPopupMenu()); }
};

struct PluginWindow : DocumentWindow
{
    PluginWindow (AudioPluginInstance& p)
        : DocumentWindow (p.getName(), Colours::darkgrey, DocumentWindow::closeButton)
    {
        setUsingNativeTitleBar (true);
        if (p.hasEditor()) setContentOwned (p.createEditorIfNeeded(), true);
        else               setContentOwned (new GenericAudioProcessorEditor (p), true);
        centreWithSize (getWidth(), getHeight());
        setVisible (true);
    }
    void closeButtonPressed() override { setVisible (false); }
};

struct Buses { AudioBuffer<float> mix[3]; };   // Bus 1, Bus 2, Main

struct Strip : Component
{
    std::function<void()> onSelect;
    const int bus;                               // -1 = canal de entrada
    Strip (int n, AudioPluginFormatManager& f, KnownPluginList& l, AudioDeviceManager& d)
        : bus (n < numInputs ? -1 : n - numInputs), formats (f), list (l), devices (d)
    {
        name.setButtonText (bus < 0 ? "Canal " + String (n + 1) : String (bus == 2 ? "Main" : bus == 1 ? "Bus 2" : "Bus 1"));
        name.onSlot = [this] (bool right) { if (right) showNameMenu(); else if (onSelect) onSelect(); };
        const uint32 colours[] { 0xff19c3b1, 0xff19c3b1, 0xff8b7cf6, 0xff8b7cf6, 0xfff2a93b, 0xfff2a93b,
                                 0xffe86a92, 0xffe86a92, 0xff4aa8ff, 0xff4aa8ff, 0xffe8ebf0 };
        colour = Colour (colours[n]);
        outCh = bus == 2 ? 0 : bus == 0 ? 2 : -1;
        fader.setSliderStyle (Slider::LinearVertical);
        fader.setRange (-60.0, 10.0, 0.1);
        fader.setTextValueSuffix (" dB");
        fader.setTextBoxStyle (Slider::TextBoxBelow, false, 70, 20);
        fader.setValue (0.0);
        fader.onValueChange = [this]
        {
            db[view] = fader.getValue();
            const float g = Decibels::decibelsToGain ((float) db[view], -60.0f);
            if (view == 0) gain = g; else send[view - 1] = g;
        };
        mute.setClickingTogglesState (true);
        solo.setClickingTogglesState (true);
        mute.setColour (TextButton::buttonOnColourId, Colours::red);
        solo.setColour (TextButton::buttonOnColourId, Colours::orange);
        mute.onClick = [this] { muted = mute.getToggleState(); };
        solo.onClick = [this] { soloed = solo.getToggleState(); };
        input.onChange  = [this] { pick (input.getSelectedId(), inCh, isStereo); };
        output.onChange = [this] { pick (output.getSelectedId(), outCh, outStereo); };
        for (int i = 0; i < numSlots; ++i)
        {
            slots[i].onSlot = [this, i] (bool right) { slotClicked (i, right); };
            addAndMakeVisible (slots[i]);
        }
        updateSlots();

        TextButton* routes[] { &toMain, &toB1, &toB2, &preButton };
        for (auto* b : routes) { b->setClickingTogglesState (true); b->setColour (TextButton::buttonOnColourId, accent.darker()); addChildComponent (b); }
        toMain.setToggleState (true, dontSendNotification);
        preButton.setToggleState (true, dontSendNotification);
        toMain.onClick = [this] { mainOn = toMain.getToggleState(); };
        toB1.onClick = [this] { busOn[0] = toB1.getToggleState(); };
        toB2.onClick = [this] { busOn[1] = toB2.getToggleState(); };
        preButton.onClick = [this]
        {
            pre[view - 1] = preButton.getToggleState();
            preButton.setButtonText (pre[view - 1] ? "PRE" : "POST");
        };

        for (auto* c : std::initializer_list<Component*> { &name, &input, &fader, &mute, &solo, &output })
            addAndMakeVisible (c);
        pan.setSliderStyle (Slider::LinearHorizontal);
        pan.setTextBoxStyle (Slider::TextBoxBelow, true, 60, 16);
        pan.textFromValueFunction = [] (double v)
        {
            const int amount = roundToInt (v * 100.0);
            return amount == 0 ? String ("C") : String (amount < 0 ? "L " : "R ") + String (std::abs (amount));
        };
        pan.setRange (-1.0, 1.0, 0.01);
        pan.setDoubleClickReturnValue (true, 0.0);
        pan.onValueChange = [this] { panPos = (float) pan.getValue(); };
        addChildComponent (pan);
        pan.setVisible (bus < 0 || bus == 2);
        for (auto* c : std::initializer_list<Component*> { &input, &solo }) c->setVisible (bus < 0);
        output.setVisible (bus >= 0);
        setView (0);
    }

    void setView (int v)
    {
        view = bus < 0 ? v : 0;
        fader.setValue (db[view], dontSendNotification);
        for (auto* b : { &toMain, &toB1, &toB2 }) b->setVisible (bus < 0 && view == 0);
        preButton.setVisible (view > 0);
        if (view > 0)
        {
            preButton.setToggleState (pre[view - 1], dontSendNotification);
            preButton.setButtonText (pre[view - 1] ? "PRE" : "POST");
        }
    }

    void updateEq()
    {
        for (int b = 0; b < 8; ++b)
        {
            const double f = jmin ((double) freq[b], rate * 0.45);
            const float g = Decibels::decibelsToGain (boost[b]);
            IIRCoefficients c (1, 0, 0, 1, 0, 0);
            if (b == 0)                { if (lowCut)  c = IIRCoefficients::makeHighPass (rate, f); }
            else if (b == 7)           { if (highCut) c = IIRCoefficients::makeLowPass (rate, f); }
            else if (b == 1 && lShelf) c = IIRCoefficients::makeLowShelf (rate, f, 0.707, g);
            else if (b == 6 && hShelf) c = IIRCoefficients::makeHighShelf (rate, f, 0.707, g);
            else                       c = IIRCoefficients::makePeakFilter (rate, f, q[b], g);
            coef[b] = c;
            for (auto& ch : filters) ch[b].setCoefficients (c);
        }
    }
    void resetEq()
    {
        const float f[] { 100, 80, 200, 600, 1500, 4000, 12000, 10000 };
        for (int b = 0; b < 8; ++b) { freq[b] = f[b]; boost[b] = 0.0f; q[b] = 1.0f; }
        lowCut = highCut = false;
        lShelf = hShelf = true;
        mix = 1.0f;
        updateEq();
    }
    double sampleRate() const { return rate; }
    String title() const { return name.getButtonText(); }
    float freq[8] { 100, 80, 200, 600, 1500, 4000, 12000, 10000 }, boost[8] {}, q[8] { 1, 1, 1, 1, 1, 1, 1, 1 };
    bool lowCut = false, highCut = false, lShelf = true, hShelf = true;
    std::atomic<float> mix { 1.0f };
    IIRCoefficients coef[8];
    std::atomic<bool> eqOn { true };

    // ids: 1 = ninguno, 2+i = mono, 1000+i = par estereo
    static void pick (int id, std::atomic<int>& ch, std::atomic<bool>& st)
    {
        st = id >= 1000;
        ch = id >= 1000 ? id - 1000 : id - 2;
    }

    static void fill (ComboBox& box, const StringArray& names, const BigInteger& activeBits, int ch, bool st)
    {
        StringArray active;
        for (int i = 0; i < names.size(); ++i)
            if (activeBits[i]) active.add (names[i]);
        box.clear (dontSendNotification);
        box.addItem ("Ninguna", 1);
        box.addSectionHeading ("Mono");
        for (int i = 0; i < active.size(); ++i) box.addItem (active[i], 2 + i);
        if (active.size() > 1) box.addSectionHeading ("Estereo");
        for (int i = 0; i + 1 < active.size(); i += 2)
            box.addItem (active[i] + " + " + active[i + 1], 1000 + i);
        const int wanted = ch < 0 ? 1 : st ? 1000 + ch : 2 + ch;
        box.setSelectedId (box.indexOfItemId (wanted) >= 0 ? wanted : 1, dontSendNotification);
    }

    // La eleccion guardada se conserva aunque falte la interfaz
    void refreshIO()
    {
        auto* dev = devices.getCurrentAudioDevice();
        if (dev == nullptr) return;
        fill (input, dev->getInputChannelNames(), dev->getActiveInputChannels(), inCh, isStereo);
        fill (output, dev->getOutputChannelNames(), dev->getActiveOutputChannels(), outCh, outStereo);
    }

    void showNameMenu()
    {
        const StringArray names { "Turquesa", "Morado", "Naranjo", "Rosado", "Azul", "Verde", "Rojo", "Amarillo", "Blanco" };
        const uint32 values[] { 0xff19c3b1, 0xff8b7cf6, 0xfff2a93b, 0xffe86a92, 0xff4aa8ff,
                                0xff4cd66b, 0xffe5484d, 0xfff5d90a, 0xffe8ebf0 };
        PopupMenu m, cm;
        for (int i = 0; i < names.size(); ++i) cm.addColouredItem (10 + i, names[i], Colour (values[i]));
        m.addItem (1, "Cambiar nombre...");
        m.addSubMenu ("Color", cm);
        std::vector<uint32> v (std::begin (values), std::end (values));
        m.showMenuAsync (PopupMenu::Options().withTargetComponent (name), [this, v] (int r)
        {
            if (r >= 10) { colour = Colour (v[(size_t) (r - 10)]); repaint(); return; }
            if (r != 1) return;
            auto* w = new AlertWindow ("Nombre del canal", "", MessageBoxIconType::NoIcon);
            w->addTextEditor ("n", title());
            w->addButton ("Aceptar", 1, KeyPress (KeyPress::returnKey));
            w->addButton ("Cancelar", 0, KeyPress (KeyPress::escapeKey));
            w->enterModalState (true, ModalCallbackFunction::create ([this, w] (int ok)
            {
                const auto text = w->getTextEditorContents ("n").trim();
                if (ok == 1 && text.isNotEmpty()) { name.setButtonText (text); if (onSelect) onSelect(); }
            }), true);
        });
    }

    std::unique_ptr<XmlElement> save()
    {
        auto x = std::make_unique<XmlElement> ("C");
        x->setAttribute ("name", title());
        x->setAttribute ("colour", colour.toString());
        x->setAttribute ("in", inCh.load());      x->setAttribute ("inSt", (int) isStereo.load());
        x->setAttribute ("out", outCh.load());    x->setAttribute ("outSt", (int) outStereo.load());
        for (int i = 0; i < 3; ++i) x->setAttribute ("db" + String (i), db[i]);
        x->setAttribute ("mute", (int) muted.load());  x->setAttribute ("solo", (int) soloed.load());
        x->setAttribute ("main", (int) mainOn.load()); x->setAttribute ("pan", pan.getValue());
        for (int i = 0; i < 2; ++i)
        {
            x->setAttribute ("bus" + String (i), (int) busOn[i].load());
            x->setAttribute ("pre" + String (i), (int) pre[i].load());
        }
        x->setAttribute ("eqOn", (int) eqOn.load());  x->setAttribute ("mix", mix.load());
        x->setAttribute ("lc", (int) lowCut);         x->setAttribute ("hc", (int) highCut);
        x->setAttribute ("ls", (int) lShelf);         x->setAttribute ("hs", (int) hShelf);
        StringArray eqValues;
        for (int b = 0; b < 8; ++b) eqValues.add (String (freq[b]) + " " + String (boost[b]) + " " + String (q[b]));
        x->setAttribute ("eq", eqValues.joinIntoString (" "));

        for (auto& p : plugins)
        {
            auto* e = x->createNewChildElement ("P");
            MemoryBlock state;
            p->getStateInformation (state);
            e->setAttribute ("state", state.toBase64Encoding());
            e->setAttribute ("bypass", (int) p->isSuspended());
            e->addChildElement (p->getPluginDescription().createXml().release());
        }
        return x;
    }

    // Devuelve los plugins que no se pudieron cargar
    StringArray load (const XmlElement& x)
    {
        name.setButtonText (x.getStringAttribute ("name", title()));
        colour = Colour::fromString (x.getStringAttribute ("colour", colour.toString()));
        inCh = x.getIntAttribute ("in", -1);    isStereo = x.getBoolAttribute ("inSt");
        outCh = x.getIntAttribute ("out", -1);  outStereo = x.getBoolAttribute ("outSt");
        for (int i = 0; i < 3; ++i) db[i] = x.getDoubleAttribute ("db" + String (i));
        gain = Decibels::decibelsToGain ((float) db[0], -60.0f);
        for (int i = 0; i < 2; ++i)
        {
            send[i] = Decibels::decibelsToGain ((float) db[i + 1], -60.0f);
            busOn[i] = x.getBoolAttribute ("bus" + String (i));
            pre[i] = x.getBoolAttribute ("pre" + String (i), true);
        }
        muted = x.getBoolAttribute ("mute");    soloed = x.getBoolAttribute ("solo");
        mainOn = x.getBoolAttribute ("main", true);
        pan.setValue (x.getDoubleAttribute ("pan"), sendNotificationSync);
        mute.setToggleState (muted, dontSendNotification);
        solo.setToggleState (soloed, dontSendNotification);
        toMain.setToggleState (mainOn, dontSendNotification);
        toB1.setToggleState (busOn[0], dontSendNotification);
        toB2.setToggleState (busOn[1], dontSendNotification);

        eqOn = x.getBoolAttribute ("eqOn", true);
        mix = (float) x.getDoubleAttribute ("mix", 1.0);
        lowCut = x.getBoolAttribute ("lc");     highCut = x.getBoolAttribute ("hc");
        lShelf = x.getBoolAttribute ("ls", true); hShelf = x.getBoolAttribute ("hs", true);
        auto v = StringArray::fromTokens (x.getStringAttribute ("eq"), " ", "");
        if (v.size() == 24)
            for (int b = 0; b < 8; ++b)
            {
                freq[b] = v[b * 3].getFloatValue();
                boost[b] = v[b * 3 + 1].getFloatValue();
                q[b] = v[b * 3 + 2].getFloatValue();
            }
        updateEq();

        windows.clear();
        std::vector<std::unique_ptr<AudioPluginInstance>> fresh, old;
        StringArray missing;
        for (auto* e : x.getChildWithTagNameIterator ("P"))
        {
            PluginDescription d;
            auto* dx = e->getFirstChildElement();
            if (dx == nullptr || ! d.loadFromXml (*dx)) continue;
            String error;
            auto p = formats.createPluginInstance (d, rate, block, error);
            if (p == nullptr) { missing.add (title() + ": " + d.name); continue; }
            MemoryBlock state;
            if (state.fromBase64Encoding (e->getStringAttribute ("state")))
                p->setStateInformation (state.getData(), (int) state.getSize());
            p->prepareToPlay (rate, block);
            p->suspendProcessing (e->getBoolAttribute ("bypass"));
            fresh.push_back (std::move (p));
        }
        {
            const ScopedLock sl (lock);
            old.swap (plugins);
            plugins.swap (fresh);
        }
        windows.resize (plugins.size());
        updateSlots();
        refreshIO();
        setView (view);
        repaint();
        return missing;
    }

    void prepare (double sr, int bs)
    {
        const ScopedLock sl (lock);
        rate = sr; block = jmax (bs, maxBlock);
        updateEq();
        for (auto& p : plugins) p->prepareToPlay (rate, block);
    }

    // Hilo de audio
    void process (const float* const* in, int numIn, float* const* out, int numOut, int n, bool anySolo, Buses& buses)
    {
        const ScopedTryLock sl (lock);
        if (! sl.isLocked()) return;

        scratch.clear();
        const int i = inCh;
        for (int c = 0; c < 2; ++c)
        {
            if (bus >= 0)                      scratch.copyFrom (c, 0, buses.mix[bus], c, 0, n);
            else if (isPositiveAndBelow (i, numIn))
                scratch.copyFrom (c, 0, in[isStereo && i + c < numIn ? i + c : i], n);
            if (eqOn)
            {
                dry.copyFrom (c, 0, scratch, c, 0, n);
                for (auto& f : filters[c]) f.processSamples (scratch.getWritePointer (c), n);
                const float wet = mix;
                scratch.applyGain (c, 0, n, wet);
                scratch.addFrom (c, 0, dry, c, 0, n, 1.0f - wet);
            }
        }

        for (auto& p : plugins)
        {
            if (p->isSuspended()) continue;
            const int chans = jlimit (2, scratch.getNumChannels(),
                                      jmax (p->getTotalNumInputChannels(), p->getTotalNumOutputChannels()));
            AudioBuffer<float> view_ (scratch.getArrayOfWritePointers(), chans, n);
            midi.clear();
            p->processBlock (view_, midi);
        }

        const float m = muted ? 0.0f : 1.0f;
        const float peak = scratch.getMagnitude (0, n);
        const float position = panPos;
        const float side[2] { jmin (1.0f, 1.0f - position), jmin (1.0f, 1.0f + position) };
        auto sendTo = [&] (int dest, float target, bool panned)
        {
            for (int c = 0; c < 2; ++c)
            {
                const float t = target * (panned ? side[c] : 1.0f);
                buses.mix[dest].addFromWithRamp (c, 0, scratch.getReadPointer (c), n, lastSend[dest][c], t);
                lastSend[dest][c] = t;
            }
        };

        if (bus < 0)
        {
            for (int b = 0; b < 2; ++b)
                sendTo (b, busOn[b] ? m * send[b] * (pre[b] ? 1.0f : gain.load()) : 0.0f, ! pre[b]);
            const float toMix = mainOn && (! anySolo || soloed) ? m * gain : 0.0f;
            sendTo (2, toMix, true);
            level = peak * toMix;
        }
        else
        {
            const float g = m * gain;
            for (int c = 0; c < 2; ++c)
            {
                const float t = g * side[c];
                scratch.applyGainRamp (c, 0, n, lastSend[0][c], t);
                lastSend[0][c] = t;
            }
            level = peak * g;
            const int o = outCh;
            for (int c = 0; c < 2; ++c)
            {
                const int dest = outStereo ? o + c : o;   // mono suma L y R
                if (o >= 0 && dest < numOut)
                    FloatVectorOperations::addWithMultiply (out[dest], scratch.getReadPointer (c),
                                                            outStereo ? 1.0f : 0.5f, n);
            }
        }
    }

    void updateSlots()
    {
        for (int i = 0; i < numSlots; ++i)
        {
            const bool used = i < (int) plugins.size();
            slots[i].setButtonText (used ? plugins[(size_t) i]->getName() : String ("+"));
            slots[i].setColour (TextButton::buttonColourId,
                                ! used ? empty : plugins[(size_t) i]->isSuspended() ? Colour (0xff6b5520) : accent.darker (0.7f));
        }
    }

    void slotClicked (int index, bool right)
    {
        const auto i = (size_t) index;
        if (i >= plugins.size()) { showAddMenu (index); return; }
        if (! right) { openPlugin (i); return; }

        PopupMenu m;
        m.addItem (1, "Abrir");
        m.addItem (2, "Bypass / activar");
        m.addItem (3, "Quitar");
        m.showMenuAsync (PopupMenu::Options().withTargetComponent (slots[index]), [this, i] (int r)
        {
            if (r <= 0 || i >= plugins.size()) return;
            if (r == 1) { openPlugin (i); return; }
            if (r == 2)
            {
                const ScopedLock sl (lock);
                plugins[i]->suspendProcessing (! plugins[i]->isSuspended());
            }
            else
            {
                windows.erase (windows.begin() + (long) i);
                std::unique_ptr<AudioPluginInstance> old;
                const ScopedLock sl (lock);
                old = std::move (plugins[i]);
                plugins.erase (plugins.begin() + (long) i);
            }
            updateSlots();
        });
    }

    void openPlugin (size_t i)
    {
        if (windows[i] == nullptr) windows[i] = std::make_unique<PluginWindow> (*plugins[i]);
        windows[i]->setVisible (true);
        windows[i]->toFront (true);
    }

    void showAddMenu (int slot)
    {
        auto types = list.getTypes();
        PopupMenu m;
        KnownPluginList::addToMenu (m, types, KnownPluginList::sortByManufacturer);
        if (types.isEmpty()) m.addItem (1, "Primero escanea tus VST3", false);

        m.showMenuAsync (PopupMenu::Options().withTargetComponent (slots[slot]), [this, types] (int r)
        {
            const int index = KnownPluginList::getIndexChosenByMenu (types, r);
            if (index < 0 || (int) plugins.size() >= numSlots) return;
            String error;
            auto p = formats.createPluginInstance (types[index], rate, block, error);
            if (p == nullptr)
            {
                AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "No se pudo cargar", error);
                return;
            }
            p->prepareToPlay (rate, block);
            {
                const ScopedLock sl (lock);
                windows.push_back (nullptr);
                plugins.push_back (std::move (p));
            }
            updateSlots();
        });
    }

    void paint (Graphics& g) override
    {
        auto r = getLocalBounds().reduced (3).toFloat();
        g.setColour (panel);
        g.fillRoundedRectangle (r, 8.0f);
        g.setColour (colour);
        g.fillRect (r.getX() + 8.0f, r.getY(), r.getWidth() - 16.0f, 4.0f);
        if (bus >= 0)
        {
            g.setColour (Colours::grey);
            g.drawText ("Mezcla", input.getBounds(), Justification::centred);
        }

        auto m = Rectangle<float> ((float) getWidth() - 26.0f, (float) fader.getY(), 10.0f, (float) fader.getHeight() - 20.0f);
        g.setColour (bg);
        g.fillRect (m);
        const float db = Decibels::gainToDecibels (level.load());
        g.setColour (db > -3.0f ? Colours::red : db > -12.0f ? Colours::yellow : Colours::limegreen);
        g.fillRect (m.removeFromBottom (m.getHeight() * jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f)));
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (10);
        name.setBounds (r.removeFromTop (24));
        input.setBounds (r.removeFromTop (28).reduced (0, 2));
        for (auto& s : slots) s.setBounds (r.removeFromTop (30).reduced (0, 2));
        auto route = r.removeFromBottom (30);
        output.setBounds (route.reduced (0, 2));
        preButton.setBounds (route.reduced (2));
        const int third = route.getWidth() / 3;
        toMain.setBounds (route.removeFromLeft (third).reduced (1));
        toB1.setBounds (route.removeFromLeft (third).reduced (1));
        toB2.setBounds (route.reduced (1));
        auto b = r.removeFromBottom (30);
        mute.setBounds (b.removeFromLeft (b.getWidth() / 2).reduced (2));
        solo.setBounds (b.reduced (2));
        pan.setBounds (r.removeFromTop (38));
        r.removeFromRight (22);
        fader.setBounds (r);
    }

    std::atomic<bool> soloed { false };

private:
    AudioPluginFormatManager& formats;
    KnownPluginList& list;
    AudioDeviceManager& devices;
    CriticalSection lock;
    std::vector<std::unique_ptr<AudioPluginInstance>> plugins;
    std::vector<std::unique_ptr<PluginWindow>> windows;   // se destruyen antes que los plugins
    AudioBuffer<float> scratch { 32, maxBlock };
    MidiBuffer midi;
    std::atomic<float> gain { 1.0f }, level { 0.0f };
    std::atomic<int> inCh { -1 }, outCh { 0 };
    std::atomic<bool> muted { false };
    double rate = 48000.0;
    int block = maxBlock;
    Slot name;
    Colour colour;
    std::atomic<bool> outStereo { true };
    TextButton toMain { "M" }, toB1 { "B1" }, toB2 { "B2" }, preButton { "PRE" };
    IIRFilter filters[2][8];
    AudioBuffer<float> dry { 2, maxBlock };
    double db[3] {};
    int view = 0;
    std::atomic<float> send[2] { 1.0f, 1.0f };
    std::atomic<bool> mainOn { true }, busOn[2] { false, false }, pre[2] { true, true };
    float lastSend[3][2] {};
    Slider pan;
    std::atomic<float> panPos { 0.0f };
    ComboBox input, output;
    Slider fader;
    Slot slots[numSlots];
    std::atomic<bool> isStereo { false };
    TextButton mute { "Mute" }, solo { "Solo" };
};

struct EqPanel : Component
{
    EqPanel()
    {
        const char* ids[] { "LC", "L", "1", "2", "3", "4", "H", "HC" };
        for (int b = 1; b < 7; ++b)
        {
            band[b].setButtonText (ids[b]);
            band[b].setColour (TextButton::buttonOnColourId, accent.darker());
            band[b].onClick = [this, b] { selected = b; refresh(); };
            addAndMakeVisible (band[b]);
        }
        setup (gain, -15.0, 15.0, 0.1, " dB", "Ganancia");
        setup (width, 0.3, 10.0, 0.01, "", "Q");
        setup (freq, 20.0, 20000.0, 1.0, " Hz", "Frecuencia");
        setup (lcFreq, 20.0, 1000.0, 1.0, " Hz", "");
        setup (hcFreq, 1000.0, 20000.0, 1.0, " Hz", "");
        setup (mix, 0.0, 100.0, 1.0, " %", "Mix");
        gain.onValueChange   = [this] { change ([this] { target->boost[selected] = (float) gain.getValue(); }); };
        width.onValueChange  = [this] { change ([this] { target->q[selected] = (float) width.getValue(); }); };
        freq.onValueChange   = [this] { change ([this] { target->freq[selected] = (float) freq.getValue(); }); };
        lcFreq.onValueChange = [this] { change ([this] { target->freq[0] = (float) lcFreq.getValue(); }); };
        hcFreq.onValueChange = [this] { change ([this] { target->freq[7] = (float) hcFreq.getValue(); }); };
        mix.onValueChange    = [this] { change ([this] { target->mix = (float) mix.getValue() / 100.0f; }); };

        on.onClick    = [this] { change ([this] { target->eqOn = on.getToggleState(); }); };
        lc.onClick    = [this] { change ([this] { target->lowCut = lc.getToggleState(); }); };
        hc.onClick    = [this] { change ([this] { target->highCut = hc.getToggleState(); }); };
        shelf.onClick = [this] { change ([this] { (selected == 1 ? target->lShelf : target->hShelf) = shelf.getToggleState(); }); refresh(); };
        reset.onClick = [this] { if (target != nullptr) { target->resetEq(); refresh(); } };
        for (auto* c : std::initializer_list<Component*> { &on, &lc, &hc, &shelf, &reset, &heading })
            addAndMakeVisible (c);
    }

    void setup (Slider& s, double lo, double hi, double step, const String& suffix, const String& text)
    {
        s.setRange (lo, hi, step);
        if (lo >= 20.0) s.setSkewFactorFromMidPoint (std::sqrt (lo * hi));
        s.setTextValueSuffix (suffix);
        s.setTextBoxStyle (Slider::TextBoxRight, false, 80, 20);
        addAndMakeVisible (s);
        if (text.isNotEmpty())
        {
            auto* l = labels.add (new Label ({}, text));
            addAndMakeVisible (l);
            l->attachToComponent (&s, true);
        }
    }

    void change (const std::function<void()>& edit)
    {
        if (target == nullptr) return;
        edit();
        target->updateEq();
        repaint();
    }

    void setTarget (Strip* s) { target = s; refresh(); }

    void refresh()
    {
        if (target == nullptr) return;
        heading.setText ("Ecualizador - " + target->title(), dontSendNotification);
        on.setToggleState (target->eqOn, dontSendNotification);
        lc.setToggleState (target->lowCut, dontSendNotification);
        hc.setToggleState (target->highCut, dontSendNotification);
        for (int b = 1; b < 7; ++b) band[b].setToggleState (b == selected, dontSendNotification);
        const bool edge = selected == 1 || selected == 6;
        const bool isShelf = edge && (selected == 1 ? target->lShelf : target->hShelf);
        shelf.setVisible (edge);
        shelf.setToggleState (isShelf, dontSendNotification);
        width.setEnabled (! isShelf);
        gain.setValue (target->boost[selected], dontSendNotification);
        width.setValue (target->q[selected], dontSendNotification);
        freq.setValue (target->freq[selected], dontSendNotification);
        lcFreq.setValue (target->freq[0], dontSendNotification);
        hcFreq.setValue (target->freq[7], dontSendNotification);
        mix.setValue (target->mix * 100.0f, dontSendNotification);
        repaint();
    }

    float xFor (double f) const { return (float) curve.getX() + (float) (std::log10 (f / 20.0) / 3.0) * (float) curve.getWidth(); }
    float yFor (double dB) const { return (float) curve.getCentreY() - (float) (jlimit (-18.0, 18.0, dB) / 36.0) * (float) curve.getHeight(); }
    Point<float> node (int b) const { return { xFor (target->freq[b]), yFor (b == 0 || b == 7 ? 0.0 : target->boost[b]) }; }

    void mouseDown (const MouseEvent& e) override
    {
        dragging = -1;
        if (target == nullptr || ! curve.contains (e.getPosition())) return;
        float best = 20.0f;
        for (int b = 0; b < 8; ++b)
        {
            if ((b == 0 && ! target->lowCut) || (b == 7 && ! target->highCut)) continue;
            const float d = node (b).getDistanceFrom (e.position);
            if (d < best) { best = d; dragging = b; }
        }
        if (dragging > 0 && dragging < 7) { selected = dragging; refresh(); }
    }

    void mouseDrag (const MouseEvent& e) override
    {
        if (target == nullptr || dragging < 0) return;
        const double pos = jlimit (0.0, 1.0, (e.position.x - curve.getX()) / (double) curve.getWidth());
        target->freq[dragging] = (float) (20.0 * std::pow (1000.0, pos));
        if (dragging == 0) target->freq[0] = jmin (target->freq[0], 1000.0f);
        if (dragging == 7) target->freq[7] = jmax (target->freq[7], 1000.0f);
        if (dragging > 0 && dragging < 7)
            target->boost[dragging] = jlimit (-15.0f, 15.0f, (curve.getCentreY() - e.position.y) * 36.0f / curve.getHeight());
        target->updateEq();
        refresh();
    }

    void mouseWheelMove (const MouseEvent&, const MouseWheelDetails& w) override
    {
        change ([this, &w] { target->q[selected] = jlimit (0.3f, 10.0f, target->q[selected] * (1.0f + w.deltaY)); });
        refresh();
    }

    void paint (Graphics& g) override
    {
        g.fillAll (panel);
        g.setColour (Colours::black);
        g.fillRect (curve);
        g.setFont (11.0f);
        for (double f : { 20.0, 30.0, 40.0, 50.0, 60.0, 80.0, 100.0, 200.0, 300.0, 400.0, 600.0, 1000.0,
                          2000.0, 3000.0, 4000.0, 6000.0, 10000.0, 20000.0 })
        {
            g.setColour (empty);
            g.drawVerticalLine ((int) xFor (f), (float) curve.getY(), (float) curve.getBottom());
            g.setColour (Colours::grey);
            g.drawText (f < 1000 ? String ((int) f) : String ((int) (f / 1000)) + "K",
                        (int) xFor (f) - 18, curve.getBottom(), 36, 14, Justification::centred);
        }
        g.setColour (empty);
        for (int d = -12; d <= 12; d += 6) g.drawHorizontalLine ((int) yFor (d), (float) curve.getX(), (float) curve.getRight());
        if (target == nullptr) return;

        Path line;
        for (int x = 0; x <= curve.getWidth(); x += 2)
        {
            const double f = 20.0 * std::pow (1000.0, x / (double) curve.getWidth());
            const auto z = std::polar (1.0, -MathConstants<double>::twoPi * f / target->sampleRate());
            double mag = 1.0;
            for (auto& c : target->coef)
            {
                const auto* k = c.coefficients;
                mag *= std::abs (((double) k[0] + (double) k[1] * z + (double) k[2] * z * z)
                                 / (1.0 + (double) k[3] * z + (double) k[4] * z * z));
            }
            const float y = yFor (Decibels::gainToDecibels (mag));
            if (x == 0) line.startNewSubPath ((float) curve.getX(), y);
            else        line.lineTo ((float) (curve.getX() + x), y);
        }
        Path area (line);
        area.lineTo (xFor (20000.0), yFor (0));
        area.lineTo (xFor (20.0), yFor (0));
        area.closeSubPath();
        const Colour c (target->eqOn ? Colour (0xfff2a93b) : Colours::grey);
        g.setColour (c.withAlpha (0.2f));
        g.fillPath (area);
        g.setColour (c);
        g.strokePath (line, PathStrokeType (2.0f));

        const char* ids[] { "LC", "L", "1", "2", "3", "4", "H", "HC" };
        for (int b = 0; b < 8; ++b)
        {
            if ((b == 0 && ! target->lowCut) || (b == 7 && ! target->highCut)) continue;
            const auto p = node (b);
            g.setColour (b == selected ? accent : Colours::lightgrey);
            g.drawEllipse (p.x - 11.0f, p.y - 11.0f, 22.0f, 22.0f, b == selected ? 3.0f : 1.5f);
            g.drawText (ids[b], (int) p.x - 11, (int) p.y - 11, 22, 22, Justification::centred);
        }
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (8);
        auto top = r.removeFromTop (28);
        on.setBounds (top.removeFromLeft (70));
        reset.setBounds (top.removeFromRight (90));
        mix.setBounds (top.removeFromRight (300).withTrimmedLeft (40));
        heading.setBounds (top);
        r.removeFromTop (6);
        auto side = r.removeFromRight (340);
        curve = r.withTrimmedBottom (14).withTrimmedRight (8);
        auto row = side.removeFromTop (30);
        for (int b = 1; b < 7; ++b) band[b].setBounds (row.removeFromLeft (56).reduced (2));
        for (auto* s : { &gain, &width, &freq }) s->setBounds (side.removeFromTop (30).withTrimmedLeft (80));
        shelf.setBounds (side.removeFromTop (26));
        auto low = side.removeFromTop (30);
        lc.setBounds (low.removeFromLeft (110));
        lcFreq.setBounds (low);
        auto high = side.removeFromTop (30);
        hc.setBounds (high.removeFromLeft (110));
        hcFreq.setBounds (high);
    }

    Strip* target = nullptr;
    int selected = 2, dragging = -1;
    Rectangle<int> curve;
    Label heading;
    OwnedArray<Label> labels;
    TextButton band[8], reset { "Reset" };
    Slider gain, width, freq, lcFreq, hcFreq, mix;
    ToggleButton on { "ON" }, lc { "Corte bajo" }, hc { "Corte alto" }, shelf { "Shelving" };
};

struct Console : Component, AudioIODeviceCallback, ChangeListener, Timer
{
    Console()
    {
        PropertiesFile::Options o;
        o.applicationName = "ConsolaVirtual";
        o.filenameSuffix = ".settings";
        props.setStorageParameters (o);
        auto* s = props.getUserSettings();

        addDefaultFormatsToManager (formats);
        if (auto xml = s->getXmlValue ("plugins")) list.recreateFromXml (*xml);
        auto saved = s->getXmlValue ("audio");
        devices.initialise (64, 64, saved.get(), true);

        for (int i = 0; i < numStrips; ++i)
            rack.addAndMakeVisible (strips.add (new Strip (i, formats, list, devices)));
        view.setViewedComponent (&rack, false);
        addAndMakeVisible (view);

        audioButton.onClick = [this]
        {
            auto* sel = new AudioDeviceSelectorComponent (devices, 0, 64, 0, 64, false, false, false, false);
            sel->setSize (500, 500);
            DialogWindow::LaunchOptions d;
            d.content.setOwned (sel);
            d.dialogTitle = "Dispositivos de audio";
            d.launchAsync();
        };
        scanButton.onClick = [this]
        {
            auto crashFile = props.getUserSettings()->getFile().getSiblingFile ("plugin-fallidos.txt");
            auto* comp = new PluginListComponent (formats, list, crashFile, props.getUserSettings(), true);
            comp->setSize (700, 500);
            DialogWindow::LaunchOptions d;
            d.content.setOwned (comp);
            d.dialogTitle = "Plugins VST3 (usa Options para escanear)";
            d.launchAsync();
        };
        addAndMakeVisible (audioButton);
        addAndMakeVisible (scanButton);
        panelButton.onClick = [this]
        {
            auto* d = devices.getCurrentAudioDevice();
            if (d != nullptr && d->hasControlPanel())
            {
                if (d->showControlPanel()) { devices.closeAudioDevice(); devices.restartLastAudioDevice(); }
            }
            else AlertWindow::showMessageBoxAsync (MessageBoxIconType::InfoIcon, "ASIO",
                                                   "Primero elige ASIO y ASIO4ALL en Audio / dispositivos.");
        };
        addAndMakeVisible (panelButton);

        addChildComponent (eq);
        for (auto* st : strips) st->onSelect = [this, st] { eq.setTarget (st); };
        for (int i = 0; i < 4; ++i)
        {
            auto& b = tabs[i];
            b.setButtonText (StringArray { "Main", "Mezcla Bus 1", "Mezcla Bus 2", "EQ" }[i]);
            b.setClickingTogglesState (true);
            b.setColour (TextButton::buttonOnColourId, accent.darker());
            addAndMakeVisible (b);
            if (i < 3)
            {
                b.setRadioGroupId (1);
                b.onClick = [this, i] { for (auto* st : strips) st->setView (i); };
            }
        }
        tabs[0].setToggleState (true, dontSendNotification);
        tabs[3].onClick = [this] { eq.setVisible (tabs[3].getToggleState()); resized(); };
        eq.setTarget (strips[0]);
        devices.addChangeListener (this);
        for (auto* st : strips) st->refreshIO();
        logo = ImageCache::getFromFile (File::getSpecialLocation (File::currentExecutableFile).getSiblingFile ("logo.png"));
        devices.addAudioCallback (this);
        // Mantener Shift al abrir evita restaurar la ultima sesion
        if (! ModifierKeys::getCurrentModifiersRealtime().isShiftDown()) readScene (autoFile());
        saveButton.onClick = [this] { chooseScene (true); };
        loadButton.onClick = [this] { chooseScene (false); };
        addAndMakeVisible (saveButton);
        addAndMakeVisible (loadButton);
        startTimerHz (20);
        setSize (1440, 900);
    }

    ~Console() override
    {
        devices.removeAudioCallback (this);
        devices.removeChangeListener (this);
        auto* s = props.getUserSettings();
        writeScene (autoFile());
        if (auto xml = list.createXml())        s->setValue ("plugins", xml.get());
        if (auto xml = devices.createStateXml()) s->setValue ("audio", xml.get());
    }

    void audioDeviceAboutToStart (AudioIODevice* d) override
    {
        for (auto& m : buses.mix) m.setSize (2, maxBlock);
        for (auto* s : strips) s->prepare (d->getCurrentSampleRate(), d->getCurrentBufferSizeSamples());
    }
    void audioDeviceStopped() override {}

    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                           int n, const AudioIODeviceCallbackContext&) override
    {
        ScopedNoDenormals noDenormals;
        for (int c = 0; c < numOut; ++c) FloatVectorOperations::clear (out[c], n);
        const int len = jmin (n, maxBlock);
        for (auto& m : buses.mix) m.clear (0, len);
        bool anySolo = false;
        for (auto* s : strips) anySolo = anySolo || s->soloed;
        for (auto* s : strips) s->process (in, numIn, out, numOut, len, anySolo, buses);
    }

    void changeListenerCallback (ChangeBroadcaster*) override { for (auto* s : strips) s->refreshIO(); repaint(); }
    void timerCallback() override { for (auto* s : strips) s->repaint(); }

    File autoFile() { return props.getUserSettings()->getFile().getSiblingFile ("ultima.escena"); }

    bool writeScene (const File& f)
    {
        XmlElement x ("Escena");
        for (auto* s : strips) x.addChildElement (s->save().release());
        return x.writeTo (f);
    }

    void readScene (const File& f)
    {
        auto x = parseXML (f);
        if (x == nullptr || ! x->hasTagName ("Escena")) return;
        StringArray missing;
        int i = 0;
        for (auto* e : x->getChildWithTagNameIterator ("C"))
            if (i < strips.size()) missing.addArray (strips[i++]->load (*e));
        eq.refresh();
        if (! missing.isEmpty())
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Plugins no cargados",
                                              missing.joinIntoString ("\n"));
    }

    void chooseScene (bool saving)
    {
        chooser = std::make_unique<FileChooser> (saving ? "Guardar escena" : "Cargar escena",
                      File::getSpecialLocation (File::userDocumentsDirectory), "*.escena");
        const int flags = FileBrowserComponent::canSelectFiles
                        | (saving ? FileBrowserComponent::saveMode | FileBrowserComponent::warnAboutOverwriting
                                  : FileBrowserComponent::openMode);
        chooser->launchAsync (flags, [this, saving] (const FileChooser& c)
        {
            auto f = c.getResult();
            if (f == File()) return;
            if (! saving) readScene (f);
            else if (! writeScene (f.withFileExtension ("escena")))
                AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Error", "No se pudo guardar la escena.");
        });
    }

    void paint (Graphics& g) override
    {
        g.fillAll (bg);
        g.setColour (Colour (0xff161a21));
        g.fillRect (0, 0, getWidth(), 64);
        g.setColour (Colours::whitesmoke);
        g.setFont (18.0f);
        if (logo.isValid()) g.drawImageWithin (logo, 16, 6, 180, 52, RectanglePlacement::xLeft | RectanglePlacement::onlyReduceInSize);
        else                g.drawText ("Consola Virtual", 16, 8, 200, 28, Justification::centredLeft);
        g.setFont (12.0f);
        g.setColour (Colour (0xff7ee0a1));
        if (auto* d = devices.getCurrentAudioDevice())
            g.drawFittedText (d->getName() + " - " + String (d->getCurrentSampleRate() / 1000.0, 1) + " kHz - "
                              + String (d->getCurrentBufferSizeSamples()), 16, 40, 260, 20, Justification::centredLeft, 1);
    }

    void resized() override
    {
        auto r = getLocalBounds();
        auto top = r.removeFromTop (64);
        top.removeFromLeft (280);
        top.reduce (0, 8);
        const int bw = jmin (130, top.getWidth() / 9);
        for (auto& b : tabs) b.setBounds (top.removeFromLeft (bw).reduced (3, 2));
        for (auto* b : { &saveButton, &loadButton, &scanButton, &audioButton, &panelButton }) b->setBounds (top.removeFromLeft (bw).reduced (3, 2));
        if (eq.isVisible()) eq.setBounds (r.removeFromBottom (310));
        view.setBounds (r);
        const int w = jmax (116, r.getWidth() / numStrips);
        rack.setSize (w * numStrips, jmax (580, r.getHeight() - view.getScrollBarThickness()));
        auto area = rack.getLocalBounds();
        for (auto* s : strips) s->setBounds (area.removeFromLeft (w));
    }

    ApplicationProperties props;
    AudioDeviceManager devices;
    AudioPluginFormatManager formats;
    KnownPluginList list;
    Image logo;
    std::unique_ptr<FileChooser> chooser;
    TextButton saveButton { "Guardar escena" }, loadButton { "Cargar escena" };
    Component rack;
    Buses buses;
    EqPanel eq;
    TextButton tabs[4];
    Viewport view;
    OwnedArray<Strip> strips;
    TextButton panelButton { "Panel ASIO" };
    TextButton audioButton { "Audio / dispositivos" }, scanButton { "Escanear VST3" };
};

struct MainWindow : DocumentWindow
{
    MainWindow() : DocumentWindow ("Consola Virtual", bg, DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar (true);
        setContentOwned (new Console(), true);
        setResizable (true, false);
        centreWithSize (getWidth(), getHeight());
        setVisible (true);
        setFullScreen (true);
    }
    void closeButtonPressed() override { JUCEApplication::getInstance()->systemRequestedQuit(); }
};

struct App : JUCEApplication
{
    const String getApplicationName() override    { return "Consola Virtual"; }
    const String getApplicationVersion() override { return "0.1.0"; }
    void initialise (const String&) override      { LookAndFeel::setDefaultLookAndFeel (&look); window = std::make_unique<MainWindow>(); }
    void shutdown() override                      { window = nullptr; LookAndFeel::setDefaultLookAndFeel (nullptr); }
    Look look;
    std::unique_ptr<MainWindow> window;
};

START_JUCE_APPLICATION (App)
