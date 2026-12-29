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
        name.onClick = [this] { if (onSelect) onSelect(); };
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
        input.onChange  = [this] { inCh = input.getSelectedId() - 2; };
        output.onChange = [this] { outCh = (output.getSelectedId() - 2) * 2; };
        stereo.onClick = [this] { isStereo = stereo.getToggleState(); };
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

        for (auto* c : std::initializer_list<Component*> { &name, &input, &stereo, &fader, &mute, &solo, &output })
            addAndMakeVisible (c);
        for (auto* c : std::initializer_list<Component*> { &input, &stereo, &solo }) c->setVisible (bus < 0);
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
        for (int b = 0; b < 5; ++b)
        {
            const double f = jmin ((double) freq[b], rate * 0.45);
            const float g = Decibels::decibelsToGain (boost[b]);
            coef[b] = b == 0 ? IIRCoefficients::makeHighPass (rate, f)
                    : b == 1 ? IIRCoefficients::makeLowShelf (rate, f, 0.707, g)
                    : b == 4 ? IIRCoefficients::makeHighShelf (rate, f, 0.707, g)
                             : IIRCoefficients::makePeakFilter (rate, f, 1.0, g);
            for (auto& ch : filters) ch[b].setCoefficients (coef[b]);
        }
    }
    String title() const { return name.getButtonText(); }
    float freq[5] { 20, 120, 400, 3000, 10000 }, boost[5] {};
    IIRCoefficients coef[5];
    std::atomic<bool> eqOn { true };

    // Rellena entradas y salidas según los canales activos del dispositivo
    void refreshIO()
    {
        input.clear (dontSendNotification);
        output.clear (dontSendNotification);
        input.addItem ("Sin entrada", 1);
        output.addItem ("Sin salida", 1);

        if (auto* dev = devices.getCurrentAudioDevice())
        {
            auto ins = dev->getInputChannelNames();
            auto outs = dev->getOutputChannelNames();
            int k = 0;
            for (int i = 0; i < ins.size(); ++i)
                if (dev->getActiveInputChannels()[i]) input.addItem (ins[i], 2 + k++);
            StringArray active;
            for (int i = 0; i < outs.size(); ++i)
                if (dev->getActiveOutputChannels()[i]) active.add (outs[i]);
            for (int i = 0; i < active.size(); i += 2)
                output.addItem (active[i] + (i + 1 < active.size() ? " / " + active[i + 1] : ""), 2 + i / 2);
        }
        input.setSelectedId (inCh + 2 <= input.getNumItems() ? inCh + 2 : 1, sendNotificationSync);
        output.setSelectedId (outCh / 2 + 2 <= output.getNumItems() ? outCh / 2 + 2 : 1, sendNotificationSync);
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
                for (auto& f : filters[c]) f.processSamples (scratch.getWritePointer (c), n);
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
        auto sendTo = [&] (int dest, float target)
        {
            for (int c = 0; c < 2; ++c)
                buses.mix[dest].addFromWithRamp (c, 0, scratch.getReadPointer (c), n, last[dest], target);
            last[dest] = target;
        };

        if (bus < 0)
        {
            for (int b = 0; b < 2; ++b)
                sendTo (b, busOn[b] ? m * send[b] * (pre[b] ? 1.0f : gain.load()) : 0.0f);
            sendTo (2, mainOn && (! anySolo || soloed) ? m * gain : 0.0f);
            level = peak * last[2];
        }
        else
        {
            const float g = m * gain;
            scratch.applyGainRamp (0, n, last[0], g);
            last[0] = g;
            level = peak * g;
            const int o = outCh;
            for (int c = 0; c < 2; ++c)
                if (o >= 0 && o + c < numOut)
                    FloatVectorOperations::add (out[o + c], scratch.getReadPointer (c), n);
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
        g.setColour (accent);
        g.fillRect (r.getX() + 8.0f, r.getY(), r.getWidth() - 16.0f, 3.0f);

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
        stereo.setBounds (r.removeFromTop (24));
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
    TextButton name, toMain { "M" }, toB1 { "B1" }, toB2 { "B2" }, preButton { "PRE" };
    IIRFilter filters[2][5];
    double db[3] {};
    int view = 0;
    std::atomic<float> send[2] { 1.0f, 1.0f };
    std::atomic<bool> mainOn { true }, busOn[2] { false, false }, pre[2] { true, true };
    float last[3] {};
    ComboBox input, output;
    Slider fader;
    Slot slots[numSlots];
    ToggleButton stereo { "Estereo" };
    std::atomic<bool> isStereo { false };
    TextButton mute { "Mute" }, solo { "Solo" };
};

struct EqPanel : Component
{
    EqPanel()
    {
        const char* names[] { "Pasa altos", "Graves", "Medios bajos", "Medios altos", "Agudos" };
        for (int b = 0; b < 5; ++b)
        {
            label[b].setText (names[b], dontSendNotification);
            freq[b].setRange (20.0, 18000.0, 1.0);
            freq[b].setSkewFactorFromMidPoint (800.0);
            freq[b].setTextValueSuffix (" Hz");
            boost[b].setRange (-15.0, 15.0, 0.1);
            boost[b].setTextValueSuffix (" dB");
            freq[b].onValueChange = boost[b].onValueChange = [this, b]
            {
                if (target == nullptr) return;
                target->freq[b] = (float) freq[b].getValue();
                target->boost[b] = (float) boost[b].getValue();
                target->updateEq();
                repaint();
            };
            addAndMakeVisible (label[b]);
            addAndMakeVisible (freq[b]);
            if (b > 0) addAndMakeVisible (boost[b]);
        }
        on.onClick = [this] { if (target != nullptr) target->eqOn = on.getToggleState(); };
        addAndMakeVisible (on);
        addAndMakeVisible (heading);
    }

    void setTarget (Strip* s)
    {
        target = s;
        heading.setText ("Ecualizador - " + s->title(), dontSendNotification);
        on.setToggleState (s->eqOn, dontSendNotification);
        for (int b = 0; b < 5; ++b)
        {
            freq[b].setValue (s->freq[b], dontSendNotification);
            boost[b].setValue (s->boost[b], dontSendNotification);
        }
        repaint();
    }

    void paint (Graphics& g) override
    {
        g.fillAll (panel);
        g.setColour (bg);
        g.fillRect (curve);
        if (target == nullptr) return;
        Path path;
        for (int x = 0; x < curve.getWidth(); ++x)
        {
            const double f = 20.0 * std::pow (1000.0, x / (double) curve.getWidth());
            const auto z = std::polar (1.0, -MathConstants<double>::twoPi * f / 48000.0);
            double mag = 1.0;
            for (auto& c : target->coef)
            {
                const auto* k = c.coefficients;
                mag *= std::abs (((double) k[0] + (double) k[1] * z + (double) k[2] * z * z)
                                 / (1.0 + (double) k[3] * z + (double) k[4] * z * z));
            }
            const float y = curve.getCentreY() - (float) jlimit (-18.0, 18.0, Decibels::gainToDecibels (mag)) * curve.getHeight() / 36.0f;
            if (x == 0) path.startNewSubPath ((float) curve.getX(), y);
            else        path.lineTo ((float) (curve.getX() + x), y);
        }
        g.setColour (accent);
        g.strokePath (path, PathStrokeType (2.5f));
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (8);
        auto top = r.removeFromTop (24);
        on.setBounds (top.removeFromRight (120));
        heading.setBounds (top);
        curve = r.removeFromTop (90);
        const int w = r.getWidth() / 5;
        for (int b = 0; b < 5; ++b)
        {
            auto c = r.removeFromLeft (w).reduced (4, 2);
            label[b].setBounds (c.removeFromTop (20));
            freq[b].setBounds (c.removeFromTop (28));
            boost[b].setBounds (c.removeFromTop (28));
        }
    }

    Strip* target = nullptr;
    Rectangle<int> curve;
    Label heading, label[5];
    Slider freq[5], boost[5];
    ToggleButton on { "EQ activado" };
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
        devices.addAudioCallback (this);
        startTimerHz (20);
        setSize (numStrips * stripWidth, 700);
    }

    ~Console() override
    {
        devices.removeAudioCallback (this);
        devices.removeChangeListener (this);
        auto* s = props.getUserSettings();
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

    void changeListenerCallback (ChangeBroadcaster*) override { for (auto* s : strips) s->refreshIO(); }
    void timerCallback() override { for (auto* s : strips) s->repaint(); }

    void resized() override
    {
        auto r = getLocalBounds();
        auto top = r.removeFromTop (40);
        audioButton.setBounds (top.removeFromLeft (160).reduced (5));
        scanButton.setBounds (top.removeFromLeft (160).reduced (5));
        panelButton.setBounds (top.removeFromLeft (160).reduced (5));
        for (auto& b : tabs) b.setBounds (top.removeFromLeft (110).reduced (3, 5));
        if (eq.isVisible()) eq.setBounds (r.removeFromBottom (230));
        view.setBounds (r);
        rack.setSize (numStrips * stripWidth, jmax (580, r.getHeight() - view.getScrollBarThickness()));
        auto area = rack.getLocalBounds();
        for (auto* s : strips) s->setBounds (area.removeFromLeft (stripWidth));
    }

    ApplicationProperties props;
    AudioDeviceManager devices;
    AudioPluginFormatManager formats;
    KnownPluginList list;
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
