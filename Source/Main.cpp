#include <juce_audio_utils/juce_audio_utils.h>
using namespace juce;

static constexpr int numStrips = 4, maxBlock = 8192;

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

struct Strip : Component
{
    Strip (int n, AudioPluginFormatManager& f, KnownPluginList& l, AudioDeviceManager& d)
        : formats (f), list (l), devices (d)
    {
        name.setText ("Canal " + String (n + 1), dontSendNotification);
        fader.setSliderStyle (Slider::LinearVertical);
        fader.setRange (-60.0, 10.0, 0.1);
        fader.setTextValueSuffix (" dB");
        fader.setTextBoxStyle (Slider::TextBoxBelow, false, 70, 20);
        fader.setValue (0.0);
        fader.onValueChange = [this] { gain = Decibels::decibelsToGain ((float) fader.getValue(), -60.0f); };
        mute.setClickingTogglesState (true);
        solo.setClickingTogglesState (true);
        mute.setColour (TextButton::buttonOnColourId, Colours::red);
        solo.setColour (TextButton::buttonOnColourId, Colours::orange);
        mute.onClick = [this] { muted = mute.getToggleState(); };
        solo.onClick = [this] { soloed = solo.getToggleState(); };
        input.onChange  = [this] { inCh = input.getSelectedId() - 2; };
        output.onChange = [this] { outCh = (output.getSelectedId() - 2) * 2; };
        add.onClick = [this] { showAddMenu(); };
        inserts.onClick = [this] { showInsertMenu(); };

        for (auto* c : std::initializer_list<Component*> { &name, &input, &add, &inserts, &fader, &mute, &solo, &output })
            addAndMakeVisible (c);
    }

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
        for (auto& p : plugins) p->prepareToPlay (rate, block);
    }

    // Hilo de audio
    void process (const float* const* in, int numIn, float* const* out, int numOut, int n, bool anySolo)
    {
        const ScopedTryLock sl (lock);
        if (! sl.isLocked()) return;

        scratch.clear();
        const int i = inCh;
        if (isPositiveAndBelow (i, numIn))
            for (int c = 0; c < 2; ++c) scratch.copyFrom (c, 0, in[i], n);

        for (auto& p : plugins)
        {
            if (p->isSuspended()) continue;
            const int chans = jlimit (2, scratch.getNumChannels(),
                                      jmax (p->getTotalNumInputChannels(), p->getTotalNumOutputChannels()));
            AudioBuffer<float> view (scratch.getArrayOfWritePointers(), chans, n);
            midi.clear();
            p->processBlock (view, midi);
        }

        const float g = (muted || (anySolo && ! soloed)) ? 0.0f : gain.load();
        scratch.applyGainRamp (0, n, lastGain, g);
        lastGain = g;

        const int o = outCh;
        for (int c = 0; c < 2; ++c)
            if (o >= 0 && o + c < numOut)
                FloatVectorOperations::add (out[o + c], scratch.getReadPointer (c), n);
    }

    void showAddMenu()
    {
        auto types = list.getTypes();
        PopupMenu m;
        KnownPluginList::addToMenu (m, types, KnownPluginList::sortByManufacturer);
        if (types.isEmpty()) m.addItem (1, "Primero escanea tus VST3", false);

        m.showMenuAsync (PopupMenu::Options().withTargetComponent (add), [this, types] (int r)
        {
            const int index = KnownPluginList::getIndexChosenByMenu (types, r);
            if (index < 0) return;
            String error;
            auto p = formats.createPluginInstance (types[index], rate, block, error);
            if (p == nullptr)
            {
                AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "No se pudo cargar", error);
                return;
            }
            p->prepareToPlay (rate, block);
            const ScopedLock sl (lock);
            windows.push_back (nullptr);
            plugins.push_back (std::move (p));
            inserts.setButtonText ("Inserts (" + String ((int) plugins.size()) + ")");
        });
    }

    void showInsertMenu()
    {
        PopupMenu m;
        for (int i = 0; i < (int) plugins.size(); ++i)
        {
            PopupMenu sub;
            sub.addItem (1 + i * 3, "Abrir");
            sub.addItem (2 + i * 3, "Bypass / activar");
            sub.addItem (3 + i * 3, "Quitar");
            m.addSubMenu (plugins[(size_t) i]->getName(), sub);
        }
        m.showMenuAsync (PopupMenu::Options().withTargetComponent (inserts), [this] (int r)
        {
            if (r <= 0) return;
            const auto i = (size_t) ((r - 1) / 3);
            const int action = (r - 1) % 3;
            if (i >= plugins.size()) return;

            if (action == 0)
            {
                if (windows[i] == nullptr) windows[i] = std::make_unique<PluginWindow> (*plugins[i]);
                windows[i]->setVisible (true);
                windows[i]->toFront (true);
            }
            else if (action == 1)
            {
                const ScopedLock sl (lock);
                plugins[i]->suspendProcessing (! plugins[i]->isSuspended());
            }
            else
            {
                windows.erase (windows.begin() + (long) i);
                std::unique_ptr<AudioPluginInstance> old;
                {
                    const ScopedLock sl (lock);
                    old = std::move (plugins[i]);
                    plugins.erase (plugins.begin() + (long) i);
                }
                inserts.setButtonText ("Inserts (" + String ((int) plugins.size()) + ")");
            }
        });
    }

    void paint (Graphics& g) override
    {
        g.setColour (Colours::black.withAlpha (0.3f));
        g.fillRoundedRectangle (getLocalBounds().reduced (2).toFloat(), 6.0f);
        g.setColour (Colours::limegreen);
        const float h = (float) fader.getHeight() * jlimit (0.0f, 1.0f, (Decibels::gainToDecibels (level.load()) + 60.0f) / 60.0f);
        g.fillRect (10.0f, (float) fader.getBottom() - h, 8.0f, h);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (8);
        for (auto* c : std::initializer_list<Component*> { &name, &input, &add, &inserts })
            c->setBounds (r.removeFromTop (30).reduced (0, 2));
        output.setBounds (r.removeFromBottom (30).reduced (0, 2));
        auto b = r.removeFromBottom (30);
        mute.setBounds (b.removeFromLeft (b.getWidth() / 2).reduced (2));
        solo.setBounds (b.reduced (2));
        fader.setBounds (r);
    }

    void measure()
    {
        // Pico aproximado, leído sin bloquear el audio
        const ScopedTryLock sl (lock);
        if (sl.isLocked()) level = scratch.getMagnitude (0, jmin (512, scratch.getNumSamples()));
        repaint();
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
    float lastGain = 0.0f;
    double rate = 48000.0;
    int block = maxBlock;
    Label name;
    ComboBox input, output;
    Slider fader;
    TextButton add { "+ VST3" }, inserts { "Inserts (0)" }, mute { "Mute" }, solo { "Solo" };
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

        formats.addDefaultFormats();
        if (auto xml = s->getXmlValue ("plugins")) list.recreateFromXml (*xml);
        auto saved = s->getXmlValue ("audio");
        devices.initialise (64, 64, saved.get(), true);

        for (int i = 0; i < numStrips; ++i)
            addAndMakeVisible (strips.add (new Strip (i, formats, list, devices)));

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

        devices.addChangeListener (this);
        for (auto* st : strips) st->refreshIO();
        devices.addAudioCallback (this);
        startTimerHz (20);
        setSize (numStrips * 190, 600);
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
        for (auto* s : strips) s->prepare (d->getCurrentSampleRate(), d->getCurrentBufferSizeSamples());
    }
    void audioDeviceStopped() override {}

    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                           int n, const AudioIODeviceCallbackContext&) override
    {
        ScopedNoDenormals noDenormals;
        for (int c = 0; c < numOut; ++c) FloatVectorOperations::clear (out[c], n);
        bool anySolo = false;
        for (auto* s : strips) anySolo = anySolo || s->soloed;
        for (auto* s : strips) s->process (in, numIn, out, numOut, jmin (n, maxBlock), anySolo);
    }

    void changeListenerCallback (ChangeBroadcaster*) override { for (auto* s : strips) s->refreshIO(); }
    void timerCallback() override { for (auto* s : strips) s->measure(); }

    void resized() override
    {
        auto r = getLocalBounds();
        auto top = r.removeFromTop (40);
        audioButton.setBounds (top.removeFromLeft (160).reduced (5));
        scanButton.setBounds (top.removeFromLeft (160).reduced (5));
        const int w = r.getWidth() / numStrips;
        for (auto* s : strips) s->setBounds (r.removeFromLeft (w));
    }

    ApplicationProperties props;
    AudioDeviceManager devices;
    AudioPluginFormatManager formats;
    KnownPluginList list;
    OwnedArray<Strip> strips;
    TextButton audioButton { "Audio / dispositivos" }, scanButton { "Escanear VST3" };
};

struct MainWindow : DocumentWindow
{
    MainWindow() : DocumentWindow ("Consola Virtual", Colour (0xff202428), DocumentWindow::allButtons)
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
    void initialise (const String&) override      { window = std::make_unique<MainWindow>(); }
    void shutdown() override                      { window = nullptr; }
    std::unique_ptr<MainWindow> window;
};

START_JUCE_APPLICATION (App)
