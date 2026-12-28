#define LOOPS_PLUGIN
#define main engine_main
#include "engine.cpp"
#undef main
#include <juce_audio_utils/juce_audio_utils.h>
#include <thread>

struct Bank { std::vector<juce::AudioBuffer<float>> sounds; juce::StringArray names; double sr = 44100; juce::File folder; };

class Processor : public juce::AudioProcessor {
public:
    Processor() : AudioProcessor(BusesProperties().withOutput("Out", juce::AudioChannelSet::stereo(), true)) {}
    ~Processor() override { if (worker.joinable()) worker.join(); }

    void analyze(juce::File input) {
        if (busy.exchange(true)) return;
        if (worker.joinable()) worker.join();
        setStatus("Analizando " + input.getFileName() + "...");
        worker = std::thread([this, input] {
            try {
                auto dir = juce::File::createTempFile("loopsclone"); dir.createDirectory();
                std::string a0 = "lc", a1 = input.getFullPathName().toStdString(), a2 = dir.getFullPathName().toStdString(), a3 = "24";
                char* argv[] = { a0.data(), a1.data(), a2.data(), a3.data() };
                if (engine_main(4, argv) != 0) throw std::runtime_error("No se pudo analizar. Usa un WAV con un loop de bateria.");
                auto next = std::make_shared<Bank>(); next->folder = dir;
                juce::StringArray lines; dir.getChildFile("mapa_notas.txt").readLines(lines);
                for (auto& line : lines) {
                    auto name = line.fromFirstOccurrenceOf(" ", false, false);
                    if (name.isEmpty()) continue;
                    Audio w = readWav(fs::u8path(dir.getChildFile(name + ".wav").getFullPathName().toStdString()));
                    juce::AudioBuffer<float> b(w.ch, (int) w.frames());
                    for (int c = 0; c < w.ch; ++c) for (int i = 0; i < b.getNumSamples(); ++i) b.setSample(c, i, w.x[size_t(i) * w.ch + c]);
                    next->sounds.push_back(std::move(b)); next->names.add(name); next->sr = w.sr;
                }
                std::shared_ptr<Bank> old;
                { const juce::SpinLock::ScopedLockType l(lock); old = bank; bank = next; for (auto& v : voices) v.pos = -1; }
                setStatus(juce::String(next->names.size()) + " sonidos detectados"); ++version;
            } catch (const std::exception& e) { setStatus(e.what()); }
            busy = false;
        });
    }
    std::shared_ptr<Bank> getBank() { const juce::SpinLock::ScopedLockType l(lock); return bank; }
    void setStatus(juce::String s) { const juce::ScopedLock l(statusLock); status = s; }
    juce::String getStatus() { const juce::ScopedLock l(statusLock); return status; }
    void play(int i) { if (i >= 0 && i < 128) pending[i] = true; }

    void prepareToPlay(double sr, int) override { hostRate = sr; }
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>& out, juce::MidiBuffer& midi) override {
        out.clear();
        const juce::SpinLock::ScopedTryLockType l(lock);
        if (!l.isLocked() || bank == nullptr) return;
        const int count = std::min(128, (int) bank->sounds.size());
        for (int i = 0; i < count; ++i) if (pending[i].exchange(false)) voices[i] = { 0.0, 1.0f, 0 };
        for (const auto m : midi) {
            auto msg = m.getMessage(); int i = msg.getNoteNumber() - 36;
            if (msg.isNoteOn() && i >= 0 && i < count) voices[i] = { 0.0, msg.getFloatVelocity(), m.samplePosition };
        }
        const double step = bank->sr / hostRate;
        for (int i = 0; i < count; ++i) {
            auto& v = voices[i]; auto& s = bank->sounds[size_t(i)];
            if (v.pos < 0) continue;
            for (int n = v.delay; n < out.getNumSamples(); ++n) {
                int p = (int) v.pos;
                if (p + 1 >= s.getNumSamples()) { v.pos = -1; break; }
                float f = float(v.pos - p);
                for (int c = 0; c < out.getNumChannels(); ++c) {
                    int sc = std::min(c, s.getNumChannels() - 1);
                    out.addSample(c, n, v.gain * ((1 - f) * s.getSample(sc, p) + f * s.getSample(sc, p + 1)));
                }
                v.pos += step;
            }
            v.delay = 0;
        }
    }
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "LOOPS CLONE"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 1.5; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

    std::atomic<int> version { 0 };
    std::atomic<bool> busy { false };
private:
    struct Voice { double pos = -1; float gain = 1; int delay = 0; };
    Voice voices[128]; std::atomic<bool> pending[128] {};
    std::shared_ptr<Bank> bank; juce::SpinLock lock; juce::CriticalSection statusLock;
    juce::String status { "Arrastra un loop WAV o pulsa Cargar" };
    std::thread worker; double hostRate = 44100;
};

class Editor : public juce::AudioProcessorEditor, public juce::FileDragAndDropTarget, private juce::Timer {
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), proc(p) {
        for (auto* b : { &load, &save }) { addAndMakeVisible(*b); b->setColour(juce::TextButton::buttonColourId, orange); }
        load.onClick = [this] {
            chooser = std::make_unique<juce::FileChooser>("Elige un loop", juce::File(), "*.wav");
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [this](const juce::FileChooser& c) { if (c.getResult().existsAsFile()) proc.analyze(c.getResult()); });
        };
        save.onClick = [this] {
            if (proc.getBank() == nullptr) { proc.setStatus("Primero analiza un loop"); return; }
            chooser = std::make_unique<juce::FileChooser>("Carpeta de destino");
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                [this](const juce::FileChooser& c) {
                    auto bank = proc.getBank(); auto dir = c.getResult();
                    if (!dir.isDirectory() || bank == nullptr) return;
                    auto target = dir.getNonexistentChildFile("LoopsClone_Kit", "");
                    proc.setStatus(bank->folder.copyDirectoryTo(target) ? "Exportado en " + target.getFullPathName() : "Error al exportar");
                });
        };
        for (int i = 0; i < 16; ++i) {
            addAndMakeVisible(pads[i]);
            pads[i].onClick = [this, i] { selected = i; proc.play(i); repaint(); };
        }
        setSize(900, 560); refresh(); startTimerHz(10);
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xff111111));
        g.setColour(orange); g.setFont(34.0f); g.drawText("LOOPS CLONE", 20, 10, 320, 40, juce::Justification::left);
        g.setColour(cream); g.setFont(14.0f); g.drawText("by YIN YANG MUSIK", 22, 48, 300, 20, juce::Justification::left);
        g.drawText(proc.getStatus(), 20, 525, 860, 24, juce::Justification::left);
        auto bank = proc.getBank();
        if (bank && selected < (int) bank->sounds.size()) {
            auto& s = bank->sounds[size_t(selected)];
            g.setColour(orange);
            for (int x = 0; x < 860; ++x) {
                int a = int((juce::int64) x * s.getNumSamples() / 860), n = std::max(1, s.getNumSamples() / 860);
                float m = s.getMagnitude(0, a, std::min(n, s.getNumSamples() - a));
                g.drawVerticalLine(20 + x, 135 - 55 * std::min(1.0f, m), 135 + 55 * std::min(1.0f, m) + 1);
            }
        }
    }
    void resized() override {
        load.setBounds(560, 20, 160, 40); save.setBounds(730, 20, 150, 40);
        for (int i = 0; i < 16; ++i) pads[i].setBounds(20 + (i % 4) * 217, 205 + (i / 4) * 78, 207, 70);
    }
    bool isInterestedInFileDrag(const juce::StringArray& f) override { return f.size() == 1 && f[0].endsWithIgnoreCase(".wav"); }
    void filesDropped(const juce::StringArray& f, int, int) override { proc.analyze(juce::File(f[0])); }
private:
    void refresh() {
        auto bank = proc.getBank();
        for (int i = 0; i < 16; ++i) {
            bool used = bank && i < bank->names.size();
            pads[i].setButtonText(used ? bank->names[i].toUpperCase() : "-");
            pads[i].setEnabled(used);
            pads[i].setColour(juce::TextButton::buttonColourId, used ? (i % 2 ? cream : orange) : juce::Colour(0xff252525));
            pads[i].setColour(juce::TextButton::textColourOffId, used ? juce::Colours::black : cream);
        }
        seen = proc.version;
    }
    void timerCallback() override {
        if (seen != proc.version) { selected = 0; refresh(); }
        load.setEnabled(!proc.busy); repaint();
    }
    const juce::Colour orange { 0xffff6a13 }, cream { 0xffe8d2a6 };
    Processor& proc; int selected = 0, seen = -1;
    juce::TextButton load { "CARGAR Y ANALIZAR" }, save { "EXPORTAR KIT" }, pads[16];
    std::unique_ptr<juce::FileChooser> chooser;
};
juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
