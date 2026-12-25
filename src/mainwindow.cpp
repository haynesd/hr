#include "mainwindow.h"
#include "ble.h"
#include "blescanner.h"
#include "channels.h"
#include "bleview.h"
#include "demod.h"
#include "dmrscanner.h"
#include "dmrview.h"
#include "signallistview.h"
#include "hackrflistener.h"
#include "hackrfsource.h"
#include "plotutil.h"
#include "simulatedsource.h"
#include "spectrumwidget.h"
#include "waterfallwidget.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace {
struct Preset {
    const char* name;
    int startMHz, stopMHz;
    int fftSize = 0;  // 0 = leave the bin width alone
};
// Push-to-talk presets use the finest bins (4.9 kHz) so neighbouring 12.5 / 25 kHz channels
// show up as separate lines.
const Preset kPresets[] = {
    {"Custom", 0, 0},
    {"FM broadcast (88–108 MHz)", 88, 108},
    {"Airband (118–137 MHz)", 118, 137},
    {"2 m / NOAA (136–175 MHz)", 136, 175},
    {"Walkie-talkies: FRS / GMRS (462–468 MHz)", 462, 468, 4096},
    {"Walkie-talkies: PMR446 (446–447 MHz)", 446, 447, 4096},
    {"Push-to-talk VHF: MURS, marine, NOAA (150–163 MHz)", 150, 163, 4096},
    {"CB radio (26–28 MHz)", 26, 28, 4096},
    {"Amateur 2 m (144–148 MHz)", 144, 148, 4096},
    {"Amateur 70 cm FM (440–450 MHz)", 440, 450, 4096},
    {"UHF business / GMRS (450–470 MHz)", 450, 470, 4096},
    {"70 cm / 433 ISM (420–450 MHz)", 420, 450},
    {"868/915 ISM (860–930 MHz)", 860, 930},
    {"Cellular low (700–960 MHz)", 700, 960},
    {"ADS-B / L-band (1000–1100 MHz)", 1000, 1100},
    {"2.4 GHz Wi-Fi/BT (2400–2500 MHz)", 2400, 2500},
    {"5 GHz Wi-Fi (5150–5900 MHz)", 5150, 5900},
    {"Everything (1–6000 MHz)", 1, 6000},
};
constexpr int kFftSizes[] = {64, 128, 256, 512, 1024, 2048, 4096};
} // namespace

MainWindow::MainWindow(bool demo, QWidget* parent) : QMainWindow(parent)
{
    setWindowTitle(tr("HackRF Spectrum Waterfall"));
    buildUi();
    loadSettings();
    m_demoLaunch = demo;
    if (demo) {
        const QSignalBlocker block(m_sourceCombo);
        m_sourceCombo->setCurrentIndex(1);
    }
    createSource(m_sourceCombo->currentIndex() == 1);

    m_restartTimer.setSingleShot(true);
    m_restartTimer.setInterval(350);
    connect(&m_restartTimer, &QTimer::timeout, this, [this] {
        // Changing the sweep range while listening goes back to sweeping the new range.
        if (isStreaming() || (m_source && m_source->isRunning())) {
            stopSource();
            startSource();
        }
    });
    connect(&m_rateTimer, &QTimer::timeout, this, &MainWindow::updateRate);
    m_rateTimer.start(1000);
    m_rateClock.start();
    connect(&m_meterTimer, &QTimer::timeout, this, &MainWindow::updateMeter);
    m_meterTimer.start(100);
    onLevelsChanged();
}

MainWindow::~MainWindow()
{
    stopStreaming();
    stopSource();
}

void MainWindow::buildUi()
{
    // Plots: spectrum above waterfall, sharing the same horizontal layout.
    m_spectrum = new SpectrumWidget;
    m_waterfall = new WaterfallWidget;
    auto* split = new QSplitter(Qt::Vertical);
    split->addWidget(m_spectrum);
    split->addWidget(m_waterfall);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 2);
    split->setHandleWidth(3);
    setCentralWidget(split);

    // Control panel
    auto* panel = new QWidget;
    auto* v = new QVBoxLayout(panel);

    auto* srcBox = new QGroupBox(tr("Source"));
    auto* srcForm = new QFormLayout(srcBox);
    m_sourceCombo = new QComboBox;
    m_sourceCombo->addItems({tr("HackRF One"), tr("Simulated (no hardware)")});
    m_deviceLabel = new QLabel(tr("Not connected"));
    m_deviceLabel->setWordWrap(true);
    m_deviceLabel->setStyleSheet("color: #8b95a5;");
    m_runButton = new QPushButton(tr("Start"));
    m_runButton->setMinimumHeight(34);
    m_runButton->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_R));
    m_runButton->setToolTip(tr("Start/stop sweeping (Ctrl+R)"));
    srcForm->addRow(tr("Device"), m_sourceCombo);
    srcForm->addRow(m_deviceLabel);
    srcForm->addRow(m_runButton);
    v->addWidget(srcBox);

    auto* listenBox = new QGroupBox(tr("Listen"));
    auto* listenForm = new QFormLayout(listenBox);
    auto* listenHint = new QLabel(tr("Double-click a signal in the waterfall or spectrum to listen to it."));
    listenHint->setWordWrap(true);
    listenHint->setStyleSheet("color: #8b95a5;");
    m_listenFreqSpin = new QDoubleSpinBox;
    m_listenFreqSpin->setRange(1.0, 6000.0);
    m_listenFreqSpin->setDecimals(4);
    m_listenFreqSpin->setSingleStep(0.1);
    m_listenFreqSpin->setSuffix(" MHz");
    m_listenFreqSpin->setKeyboardTracking(false);
    m_listenFreqSpin->setValue(100.1);
    m_listenFreqSpin->setToolTip(tr("Type a frequency to listen to it directly. Arrow keys step 100 kHz."));
    m_modeCombo = new QComboBox;  // item index == dsp::Mode value
    m_modeCombo->addItem(tr("Wide FM (broadcast)"));
    m_modeCombo->addItem(tr("Narrow FM (two-way radio)"));
    m_modeCombo->addItem(tr("AM (airband)"));
    m_deemphCombo = new QComboBox;
    m_deemphCombo->addItem(tr("75 µs (US, Americas, Korea)"), 75);
    m_deemphCombo->addItem(tr("50 µs (Europe, Middle East, Asia)"), 50);
    m_deemphCombo->setToolTip(tr("Treble correction for wide FM broadcast. Use the standard for the country "
                                 "the station is in; the wrong one sounds muffled or harsh."));
    m_volumeSlider = new QSlider(Qt::Horizontal);
    m_volumeSlider->setRange(0, 100);
    m_volumeSlider->setValue(60);
    m_squelchSlider = new QSlider(Qt::Horizontal);
    m_squelchSlider->setRange(-100, 0);
    m_squelchSlider->setValue(-100);
    m_squelchSlider->setToolTip(tr("Mutes the audio while the signal is below this level."));
    m_squelchLabel = new QLabel(tr("Off"));
    m_squelchLabel->setMinimumWidth(48);
    auto* squelchRow = new QHBoxLayout;
    squelchRow->addWidget(m_squelchSlider, 1);
    squelchRow->addWidget(m_squelchLabel);
    m_signalBar = new QProgressBar;
    m_signalBar->setRange(-100, 0);
    m_signalBar->setValue(-100);
    m_signalBar->setFormat("%v dBFS");
    m_signalBar->setMaximumHeight(16);
    m_sweepButton = new QPushButton(tr("Back to sweep"));
    m_sweepButton->setEnabled(false);
    listenForm->addRow(listenHint);
    listenForm->addRow(tr("Frequency"), m_listenFreqSpin);
    m_channelLabel = new QLabel(tr("—"));
    m_channelLabel->setToolTip(tr("Known push-to-talk channel at this frequency (FRS/GMRS, PMR446, MURS, CB, "
                                  "marine, NOAA weather)."));
    listenForm->addRow(tr("Channel"), m_channelLabel);
    listenForm->addRow(tr("Mode"), m_modeCombo);
    m_autoModeCheck = new QCheckBox(tr("Auto-detect AM / FM"));
    m_autoModeCheck->setChecked(true);
    m_autoModeCheck->setToolTip(tr("After a double-click, measure the signal and switch to AM, narrow FM or wide FM "
                                   "to match. Waits up to %1 s for a transmission. Channels whose mode is fixed "
                                   "(e.g. CB) skip this.").arg(HackRFListener::kDetectSeconds, 0, 'f', 0));
    m_detectLabel = new QLabel;
    m_detectLabel->setStyleSheet("color: #8b95a5;");
    auto* detectRow = new QHBoxLayout;
    detectRow->addWidget(m_autoModeCheck);
    detectRow->addWidget(m_detectLabel, 1);
    listenForm->addRow(QString(), detectRow);
    listenForm->addRow(tr("FM de-emph."), m_deemphCombo);
    listenForm->addRow(tr("Volume"), m_volumeSlider);
    listenForm->addRow(tr("Squelch"), squelchRow);
    listenForm->addRow(tr("Signal"), m_signalBar);
    listenForm->addRow(m_sweepButton);
    v->addWidget(listenBox);

    auto* bleBox = new QGroupBox(tr("Bluetooth LE"));
    auto* bleForm = new QFormLayout(bleBox);
    auto* bleHint = new QLabel(tr("Decodes advertisements from nearby phones, watches, beacons and trackers."));
    bleHint->setWordWrap(true);
    bleHint->setStyleSheet("color: #8b95a5;");
    m_bleChannelCombo = new QComboBox;
    for (int ch : {37, 38, 39})
        m_bleChannelCombo->addItem(tr("%1  (%2 MHz)").arg(ch).arg(ble::channelHz(ch) / 1e6, 0, 'f', 0), ch);
    m_bleChannelCombo->setToolTip(tr("Advertising channel. Devices advertise on all three, so any one sees them all; "
                                     "switch if one is busy with Wi-Fi."));
    m_bleButton = new QPushButton(tr("Scan for devices"));
    bleForm->addRow(bleHint);
    bleForm->addRow(tr("Channel"), m_bleChannelCombo);
    bleForm->addRow(m_bleButton);
    v->addWidget(bleBox);

    auto* dmrBox = new QGroupBox(tr("DMR (digital two-way radio)"));
    auto* dmrForm = new QFormLayout(dmrBox);
    auto* dmrHint = new QLabel(tr("Decodes DMR / MOTOTRBO bursts on one channel: colour code, slot and whether each "
                                  "burst is from the repeater or a radio. No audio (needs the AMBE+2 vocoder)."));
    dmrHint->setWordWrap(true);
    dmrHint->setStyleSheet("color: #8b95a5;");
    m_dmrFreqSpin = new QDoubleSpinBox;
    m_dmrFreqSpin->setRange(1.0, 6000.0);
    m_dmrFreqSpin->setDecimals(4);
    m_dmrFreqSpin->setSingleStep(0.0125);  // 12.5 kHz channel grid
    m_dmrFreqSpin->setSuffix(" MHz");
    m_dmrFreqSpin->setKeyboardTracking(false);
    m_dmrFreqSpin->setValue(441.0);
    m_dmrFreqSpin->setToolTip(tr("DMR channel centre frequency."));
    m_dmrButton = new QPushButton(tr("Scan DMR"));
    dmrForm->addRow(dmrHint);
    dmrForm->addRow(tr("Frequency"), m_dmrFreqSpin);
    dmrForm->addRow(m_dmrButton);
    v->addWidget(dmrBox);

    auto* findBox = new QGroupBox(tr("Signal finder"));
    auto* findForm = new QFormLayout(findBox);
    auto* findHint = new QLabel(tr("While sweeping, lists signals that can be demodulated (broadcast FM, airband, "
                                   "two-way, marine, NOAA…). Double-click one to listen."));
    findHint->setWordWrap(true);
    findHint->setStyleSheet("color: #8b95a5;");
    m_findCheck = new QCheckBox(tr("Find demodulable signals"));
    findForm->addRow(findHint);
    findForm->addRow(m_findCheck);
    v->addWidget(findBox);

    auto* freqBox = new QGroupBox(tr("Frequency"));
    auto* freqForm = new QFormLayout(freqBox);
    m_presetCombo = new QComboBox;
    for (const Preset& p : kPresets)
        m_presetCombo->addItem(tr(p.name));
    m_startSpin = new QSpinBox;
    m_startSpin->setRange(0, 7249);
    m_startSpin->setSuffix(" MHz");
    m_stopSpin = new QSpinBox;
    m_stopSpin->setRange(1, 7250);
    m_stopSpin->setSuffix(" MHz");
    m_binCombo = new QComboBox;
    for (int n : kFftSizes)
        m_binCombo->addItem(QString("%1 kHz").arg(20000.0 / n, 0, 'g', 4), n);
    m_binCombo->setToolTip(tr("FFT bin width. Narrower bins show more detail but sweep more slowly."));
    freqForm->addRow(tr("Preset"), m_presetCombo);
    freqForm->addRow(tr("Start"), m_startSpin);
    freqForm->addRow(tr("Stop"), m_stopSpin);
    freqForm->addRow(tr("Bin width"), m_binCombo);
    v->insertWidget(v->indexOf(listenBox) + 1, freqBox);  // right under Listen, above Bluetooth LE

    auto* gainBox = new QGroupBox(tr("Gain"));
    auto* gainForm = new QFormLayout(gainBox);
    m_lnaSpin = new QSpinBox;
    m_lnaSpin->setRange(0, 40);
    m_lnaSpin->setSingleStep(8);
    m_lnaSpin->setSuffix(" dB");
    m_vgaSpin = new QSpinBox;
    m_vgaSpin->setRange(0, 62);
    m_vgaSpin->setSingleStep(2);
    m_vgaSpin->setSuffix(" dB");
    m_ampCheck = new QCheckBox(tr("RF amp (+14 dB)"));
    m_ampCheck->setToolTip(tr("Front-end amplifier. Leave off near strong transmitters to avoid overload."));
    gainForm->addRow(tr("LNA (IF)"), m_lnaSpin);
    gainForm->addRow(tr("VGA (BB)"), m_vgaSpin);
    gainForm->addRow(m_ampCheck);
    v->addWidget(gainBox);

    auto* dispBox = new QGroupBox(tr("Display"));
    auto* dispForm = new QFormLayout(dispBox);
    m_refSpin = new QSpinBox;
    m_refSpin->setRange(-120, 30);
    m_refSpin->setSuffix(" dB");
    m_rangeSpin = new QSpinBox;
    m_rangeSpin->setRange(10, 150);
    m_rangeSpin->setSuffix(" dB");
    auto* autoBtn = new QPushButton(tr("Auto levels"));
    m_avgCheck = new QCheckBox(tr("Average spectrum"));
    m_holdCheck = new QCheckBox(tr("Max hold"));
    auto* clearHoldBtn = new QPushButton(tr("Clear hold"));
    auto* saveBtn = new QPushButton(tr("Save waterfall image…"));
    dispForm->addRow(tr("Top"), m_refSpin);
    dispForm->addRow(tr("Range"), m_rangeSpin);
    dispForm->addRow(autoBtn);
    dispForm->addRow(m_avgCheck);
    auto* holdRow = new QHBoxLayout;
    holdRow->addWidget(m_holdCheck);
    holdRow->addWidget(clearHoldBtn);
    dispForm->addRow(holdRow);
    dispForm->addRow(saveBtn);
    v->addWidget(dispBox);
    v->addStretch(1);

    // Scrollable so the window still fits on smaller screens.
    auto* scroll = new QScrollArea;
    scroll->setWidget(panel);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setMinimumWidth(panel->sizeHint().width() + 16);

    auto* dock = new QDockWidget(tr("Controls"));
    dock->setObjectName("controls");
    dock->setWidget(scroll);
    dock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::LeftDockWidgetArea, dock);

    m_bleView = new BleView;
    m_bleDock = new QDockWidget(tr("Bluetooth LE devices"));
    m_bleDock->setObjectName("ble");
    m_bleDock->setWidget(m_bleView);
    addDockWidget(Qt::BottomDockWidgetArea, m_bleDock);
    m_bleDock->hide();

    m_dmrView = new DmrView;
    m_dmrDock = new QDockWidget(tr("DMR activity"));
    m_dmrDock->setObjectName("dmr");
    m_dmrDock->setWidget(m_dmrView);
    addDockWidget(Qt::BottomDockWidgetArea, m_dmrDock);
    m_dmrDock->hide();

    m_signalView = new SignalListView;
    m_signalDock = new QDockWidget(tr("Signals found"));
    m_signalDock->setObjectName("signals");
    m_signalDock->setWidget(m_signalView);
    addDockWidget(Qt::BottomDockWidgetArea, m_signalDock);
    m_signalDock->hide();
    connect(m_signalView, &SignalListView::activated, this, &MainWindow::onSignalDoubleClicked);

    m_rateLabel = new QLabel;
    m_hoverLabel = new QLabel;
    statusBar()->addWidget(m_hoverLabel, 1);
    statusBar()->addPermanentWidget(m_rateLabel);

    // Wiring
    connect(m_runButton, &QPushButton::clicked, this, &MainWindow::toggleRunning);
    connect(m_sourceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onSourceChanged);
    connect(m_presetCombo, QOverload<int>::of(&QComboBox::activated), this, &MainWindow::onPresetChosen);
    connect(m_startSpin, &QSpinBox::editingFinished, this, &MainWindow::onTuningEdited);
    connect(m_stopSpin, &QSpinBox::editingFinished, this, &MainWindow::onTuningEdited);
    connect(m_binCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onTuningEdited);
    for (QSpinBox* s : {m_lnaSpin, m_vgaSpin})
        connect(s, QOverload<int>::of(&QSpinBox::valueChanged), this, &MainWindow::onGainChanged);
    connect(m_ampCheck, &QCheckBox::toggled, this, &MainWindow::onGainChanged);
    for (QSpinBox* s : {m_refSpin, m_rangeSpin})
        connect(s, QOverload<int>::of(&QSpinBox::valueChanged), this, &MainWindow::onLevelsChanged);
    connect(autoBtn, &QPushButton::clicked, this, &MainWindow::autoLevel);
    connect(m_avgCheck, &QCheckBox::toggled, m_spectrum, &SpectrumWidget::setAveraging);
    connect(m_holdCheck, &QCheckBox::toggled, m_spectrum, &SpectrumWidget::setMaxHold);
    connect(clearHoldBtn, &QPushButton::clicked, m_spectrum, &SpectrumWidget::clearMaxHold);
    connect(saveBtn, &QPushButton::clicked, this, &MainWindow::saveImage);

    connect(m_waterfall, &WaterfallWidget::doubleClicked, this, &MainWindow::onSignalDoubleClicked);
    connect(m_spectrum, &SpectrumWidget::doubleClicked, this, &MainWindow::onSignalDoubleClicked);
    connect(m_listenFreqSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            &MainWindow::onListenFrequencyEdited);
    connect(m_modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onModeChanged);
    connect(m_deemphCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &MainWindow::onDeemphasisChanged);
    connect(m_volumeSlider, &QSlider::valueChanged, this, &MainWindow::onVolumeChanged);
    connect(m_squelchSlider, &QSlider::valueChanged, this, &MainWindow::onSquelchChanged);
    connect(m_sweepButton, &QPushButton::clicked, this, &MainWindow::backToSweep);
    connect(m_bleButton, &QPushButton::clicked, this, &MainWindow::toggleBleScan);
    connect(m_bleChannelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &MainWindow::onBleChannelChanged);
    connect(m_dmrButton, &QPushButton::clicked, this, &MainWindow::toggleDmrScan);
    connect(m_dmrFreqSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &MainWindow::onDmrFrequencyChanged);
    connect(m_findCheck, &QCheckBox::toggled, this, &MainWindow::onFindSignalsToggled);
    connect(&m_signalTimer, &QTimer::timeout, this, &MainWindow::refreshSignalList);

    connect(m_spectrum, &SpectrumWidget::hovered, this, [this](double hz, float db) {
        m_hoverLabel->setText(std::isnan(hz) ? QString()
                                             : tr("%1 MHz   %2 dB").arg(plot::formatMHz(hz, plot::mhzDecimals(m_lastBinHz) + 1))
                                                   .arg(db, 0, 'f', 1));
    });
    connect(m_waterfall, &WaterfallWidget::hovered, this, [this](double hz, float db, double ago) {
        m_hoverLabel->setText(std::isnan(hz) ? QString()
                                             : tr("%1 MHz   %2 dB   %3 s ago")
                                                   .arg(plot::formatMHz(hz, plot::mhzDecimals(m_lastBinHz) + 1))
                                                   .arg(db, 0, 'f', 1)
                                                   .arg(ago, 0, 'f', 1));
    });
}

void MainWindow::createSource(bool simulated)
{
    stopStreaming();
    stopSource();
    if (m_source) {
        m_source->disconnect(this);
        m_source->deleteLater();
    }
    m_source = simulated ? static_cast<SweepSource*>(new SimulatedSource(this))
                         : static_cast<SweepSource*>(new HackRFSource(this));
    connect(m_source, &SweepSource::sweepReady, this, &MainWindow::onSweep);
    connect(m_source, &SweepSource::errorOccurred, this, &MainWindow::onError);
    connect(m_source, &SweepSource::deviceInfo, m_deviceLabel, &QLabel::setText);
    m_deviceLabel->setText(simulated ? tr("Simulated source") : tr("Not connected"));
}

SweepConfig MainWindow::currentConfig() const
{
    SweepConfig c;
    c.startMHz = m_startSpin->value();
    c.stopMHz = std::max(m_stopSpin->value(), c.startMHz + 1);
    c.fftSize = m_binCombo->currentData().toInt();
    c.lnaGain = m_lnaSpin->value();
    c.vgaGain = m_vgaSpin->value();
    c.ampEnabled = m_ampCheck->isChecked();
    return c;
}

bool MainWindow::startSource()
{
    if (!m_source)
        return false;
    stopStreaming();  // the HackRF can do one thing at a time
    if (m_stopSpin->value() <= m_startSpin->value())
        m_stopSpin->setValue(m_startSpin->value() + 1);
    const bool ok = m_source->start(currentConfig());
    setRunningUi(ok);
    m_sweepCount = 0;
    m_rateClock.restart();
    return ok;
}

void MainWindow::stopSource()
{
    if (m_source)
        m_source->stop();
    if (m_runButton)
        setRunningUi(false);
}

void MainWindow::setRunningUi(bool running)
{
    m_runButton->setText(running ? tr("Stop") : tr("Start"));
    m_runButton->setStyleSheet(running ? "background:#7a2630; color:white; font-weight:600;"
                                       : "background:#1f6f4a; color:white; font-weight:600;");
    m_sourceCombo->setEnabled(!running);
}

void MainWindow::toggleRunning()
{
    if (isStreaming()) {
        stopStreaming();
        setRunningUi(false);
    } else if (m_source && m_source->isRunning()) {
        stopSource();
    } else {
        startSource();
    }
}

void MainWindow::onSweep(double startHz, double binHz, const QVector<float>& db, int sweeps)
{
    m_sweepCount += sweeps;
    m_lastStartHz = startHz;
    m_lastBinHz = binHz;
    m_lastRow = db;
    m_spectrum->addRow(startHz, binHz, db);
    m_waterfall->addRow(startHz, binHz, db);

    // Feed the signal finder only in real sweep mode: the listen/BLE/DMR streams deliver a narrow
    // zoomed spectrum, not the whole band.
    if (m_findCheck && m_findCheck->isChecked() && !isStreaming())
        m_finder.update(startHz, binHz, std::vector<float>(db.begin(), db.end()), double(m_finderClock.elapsed()));
}

void MainWindow::onError(const QString& msg)
{
    const bool running = isStreaming() || (m_source && m_source->isRunning());
    setRunningUi(running);
    updateListenUi();
    statusBar()->showMessage(msg, 8000);
    if (!running) {
        QMessageBox::warning(this, tr("HackRF"),
                             msg + "\n\n" + tr("Check the USB connection and permissions (udev rules on Linux), "
                                               "or choose the Simulated source to try the UI without hardware."));
    }
}

void MainWindow::onSourceChanged(int index)
{
    createSource(index == 1);
}

void MainWindow::onPresetChosen(int index)
{
    if (index <= 0 || index >= int(std::size(kPresets)))
        return;
    const QSignalBlocker b1(m_startSpin), b2(m_stopSpin), b3(m_binCombo);
    m_startSpin->setValue(kPresets[index].startMHz);
    m_stopSpin->setValue(kPresets[index].stopMHz);
    if (kPresets[index].fftSize > 0) {
        const int i = m_binCombo->findData(kPresets[index].fftSize);
        if (i >= 0)
            m_binCombo->setCurrentIndex(i);
    }
    m_restartTimer.start();
}

void MainWindow::onTuningEdited()
{
    // Reflect hand-edited ranges in the preset box.
    int match = 0;
    for (int i = 1; i < int(std::size(kPresets)); ++i)
        if (kPresets[i].startMHz == m_startSpin->value() && kPresets[i].stopMHz == m_stopSpin->value())
            match = i;
    m_presetCombo->setCurrentIndex(match);
    m_restartTimer.start();
}

void MainWindow::onGainChanged()
{
    if (m_source && m_source->isRunning())
        m_source->setGains(m_lnaSpin->value(), m_vgaSpin->value(), m_ampCheck->isChecked());
    if (isListening())
        m_listener->setGains(m_lnaSpin->value(), m_vgaSpin->value(), m_ampCheck->isChecked());
    if (isBleScanning())
        m_ble->setGains(m_lnaSpin->value(), m_vgaSpin->value(), m_ampCheck->isChecked());
    if (isDmrScanning())
        m_dmr->setGains(m_lnaSpin->value(), m_vgaSpin->value(), m_ampCheck->isChecked());
}

// ---- Listening -------------------------------------------------------------------------------

bool MainWindow::isListening() const
{
    return m_listener && m_listener->isRunning();
}

void MainWindow::onSignalDoubleClicked(double hz)
{
    // First guess at the modulation: the band's usual mode (broadcast FM, airband AM, ...), or
    // narrow FM for an unknown band when coming from the sweep.
    const channels::Band* band = channels::bandAt(hz);
    if (band || !isListening()) {
        const QSignalBlocker block(m_modeCombo);
        m_modeCombo->setCurrentIndex(int(band ? band->mode : dsp::Mode::NFM));
    }
    double target = snapToSignal(hz);
    // On a known channel, tune exactly to it with its mode. The tolerance covers the display's bin
    // width but stays under half the tightest channel spacing. Otherwise use the band's grid.
    const double tolerance = std::min(6e3, 2e3 + m_lastBinHz / 2);
    const channels::Channel* channel = channels::nearest(target, tolerance);
    if (channel) {
        target = channel->hz;
        const QSignalBlocker block(m_modeCombo);
        m_modeCombo->setCurrentIndex(int(channel->mode));
    } else if (const channels::Band* b = channels::bandAt(target)) {
        target = b->snap(target);
    }
    tuneTo(target);
    if (!isListening())
        return;

    // A channel's mode is fixed by its service; anywhere else, check what the signal really is.
    if (channel || !m_autoModeCheck->isChecked()) {
        m_listener->cancelDetection();
        m_detectLabel->setText(channel ? tr("(set by channel)") : QString());
    } else {
        m_listener->startDetection();
        m_detectLabel->setText(tr("listening…"));
    }
}

void MainWindow::onDetectionFinished(bool decided, dsp::Mode mode, float snrDb, float bandwidthHz)
{
    if (!isListening())
        return;
    if (!decided) {
        m_detectLabel->setText(tr("no clear signal"));
        statusBar()->showMessage(tr("Couldn't tell the modulation: no clear transmission within %1 s. Staying on %2.")
                                     .arg(HackRFListener::kDetectSeconds, 0, 'f', 0)
                                     .arg(m_modeCombo->currentText()),
                                 8000);
        return;
    }
    const bool changed = int(mode) != m_modeCombo->currentIndex();
    if (changed) {
        const QSignalBlocker block(m_modeCombo);
        m_modeCombo->setCurrentIndex(int(mode));
        m_listener->setMode(mode);
        updateMarkers();
    }
    const QString name = m_modeCombo->itemText(int(mode));
    m_detectLabel->setText(tr("%1, %2 dB").arg(name.section(' ', 0, 1)).arg(snrDb, 0, 'f', 0));
    statusBar()->showMessage(tr("Detected %1 (%2 dB above the noise, %3 kHz wide)%4")
                                 .arg(name)
                                 .arg(snrDb, 0, 'f', 0)
                                 .arg(bandwidthHz / 1e3, 0, 'f', 1)
                                 .arg(changed ? tr(" — switched mode") : QString()),
                             8000);
}

// Moves a click onto the strongest nearby signal, since a pixel in the wide sweep can be tens of
// kHz wide. Broadcast FM then lands on the 100 kHz channel grid.
double MainWindow::snapToSignal(double hz) const
{
    const auto mode = dsp::Mode(m_modeCombo->currentIndex());
    double best = hz;
    if (!m_lastRow.isEmpty() && m_lastBinHz > 0) {
        const double reach = std::max(dsp::modeBandwidthHz(mode) / 2, 1.5 * m_lastBinHz);
        const int n = m_lastRow.size();
        const int j0 = std::clamp(int(std::ceil((hz - reach - m_lastStartHz) / m_lastBinHz)), 0, n - 1);
        const int j1 = std::clamp(int(std::floor((hz + reach - m_lastStartHz) / m_lastBinHz)), j0, n - 1);
        int peak = j0;
        for (int j = j0 + 1; j <= j1; ++j)
            if (m_lastRow[j] > m_lastRow[peak]) peak = j;
        best = m_lastStartHz + peak * m_lastBinHz;
    }
    const double grid = mode == dsp::Mode::WFM ? 100e3 : 100.0;
    return std::round(best / grid) * grid;
}

void MainWindow::tuneTo(double hz)
{
    if (m_sourceCombo->currentIndex() == 1) {
        statusBar()->showMessage(tr("Listening needs the HackRF: choose \"HackRF One\" under Device."), 8000);
        return;
    }
    hz = std::clamp(hz, 1e6, 6000e6);
    if (!m_listener) {
        m_listener = new HackRFListener(this);
        connect(m_listener, &SweepSource::sweepReady, this, &MainWindow::onSweep);
        connect(m_listener, &SweepSource::errorOccurred, this, &MainWindow::onError);
        connect(m_listener, &HackRFListener::detectionFinished, this, &MainWindow::onDetectionFinished);
        onVolumeChanged(m_volumeSlider->value());
        onSquelchChanged(m_squelchSlider->value());
        onDeemphasisChanged();
    }
    m_listener->setMode(dsp::Mode(m_modeCombo->currentIndex()));
    m_listener->setFrequency(hz);
    {
        const QSignalBlocker block(m_listenFreqSpin);
        m_listenFreqSpin->setValue(hz / 1e6);
    }

    if (!m_listener->isRunning()) {
        m_restartTimer.stop();
        if (m_source)
            m_source->stop();  // the HackRF can do one thing at a time
        if (m_ble)
            m_ble->stop();
        if (m_dmr)
            m_dmr->stop();
        if (!m_listener->start(currentConfig())) {
            setRunningUi(false);
            updateListenUi();
            return;
        }
        m_sweepCount = 0;
        m_rateClock.restart();
    }
    setRunningUi(true);
    updateMarkers();
    updateListenUi();
    const QString name = channelName(hz);
    m_channelLabel->setText(name.isEmpty() ? tr("—") : name);
    statusBar()->showMessage(name.isEmpty() ? tr("Listening to %1 MHz").arg(hz / 1e6, 0, 'f', 4)
                                            : tr("Listening to %1 MHz (%2)").arg(hz / 1e6, 0, 'f', 4).arg(name),
                             4000);
}

// The channel at hz (e.g. "FRS/GMRS 1"), else the band it's in (e.g. "2 m amateur band"), else empty.
QString MainWindow::channelName(double hz) const
{
    if (const channels::Channel* c = channels::nearest(hz, 500.0))
        return QString::fromStdString(channels::label(*c));
    if (const channels::Band* b = channels::bandAt(hz))
        return QString::fromLatin1(b->name);
    return QString();
}

void MainWindow::stopStreaming()
{
    if (m_listener)
        m_listener->stop();
    if (m_ble)
        m_ble->stop();
    if (m_dmr)
        m_dmr->stop();
    if (m_spectrum) {
        updateMarkers();
        updateListenUi();
    }
}

void MainWindow::backToSweep()
{
    stopStreaming();
    startSource();
}

void MainWindow::onListenFrequencyEdited()
{
    if (m_listener)
        m_listener->cancelDetection();  // a typed frequency keeps the chosen mode
    m_detectLabel->clear();
    tuneTo(m_listenFreqSpin->value() * 1e6);
}

void MainWindow::onModeChanged(int index)
{
    if (m_listener) {
        m_listener->setMode(dsp::Mode(index));
        if (m_listener->isDetecting()) {  // the user's choice wins over detection
            m_listener->cancelDetection();
            m_detectLabel->clear();
        }
    }
    updateMarkers();
}

void MainWindow::onVolumeChanged(int value)
{
    const float v = value / 100.0f;
    if (m_listener)
        m_listener->setVolume(v * v);  // roughly even loudness steps
}

void MainWindow::onSquelchChanged(int value)
{
    const bool off = value <= m_squelchSlider->minimum();
    m_squelchLabel->setText(off ? tr("Off") : tr("%1 dB").arg(value));
    if (m_listener)
        m_listener->setSquelch(off ? dsp::Receiver::kSquelchOff : float(value));
}

void MainWindow::onDeemphasisChanged()
{
    if (m_listener)
        m_listener->setDeemphasis(m_deemphCombo->currentData().toInt() * 1e-6);
}

void MainWindow::updateMeter()
{
    const int v = isListening() ? int(std::lround(std::clamp(m_listener->signalDb(), -100.0f, 0.0f))) : -100;
    if (m_signalBar->value() != v)
        m_signalBar->setValue(v);
}

void MainWindow::updateMarkers()
{
    if (isListening()) {
        const double bw = dsp::modeBandwidthHz(m_listener->mode());
        m_spectrum->setMarker(m_listener->frequency(), bw);
        m_waterfall->setMarker(m_listener->frequency(), bw);
    } else if (isBleScanning()) {
        m_spectrum->setMarker(m_ble->channelHz(), 2e6);
        m_waterfall->setMarker(m_ble->channelHz(), 2e6);
    } else if (isDmrScanning()) {
        m_spectrum->setMarker(m_dmr->frequency(), 12.5e3);
        m_waterfall->setMarker(m_dmr->frequency(), 12.5e3);
    } else {
        const double none = std::numeric_limits<double>::quiet_NaN();
        m_spectrum->setMarker(none, 0);
        m_waterfall->setMarker(none, 0);
    }
}

void MainWindow::updateListenUi()
{
    m_sweepButton->setEnabled(isStreaming());
    m_bleButton->setText(isBleScanning() ? tr("Stop scan (back to sweep)") : tr("Scan for devices"));
    m_dmrButton->setText(isDmrScanning() ? tr("Stop scan (back to sweep)") : tr("Scan DMR"));
}

// ---- Bluetooth LE ----------------------------------------------------------------------------

bool MainWindow::isBleScanning() const
{
    return m_ble && m_ble->isRunning();
}

void MainWindow::toggleBleScan()
{
    if (isBleScanning()) {
        backToSweep();
        return;
    }
    if (m_sourceCombo->currentIndex() == 1) {
        statusBar()->showMessage(tr("Bluetooth scanning needs the HackRF: choose \"HackRF One\" under Device."), 8000);
        return;
    }
    if (!m_ble) {
        m_ble = new BleScanner(this);
        connect(m_ble, &SweepSource::sweepReady, this, &MainWindow::onSweep);
        connect(m_ble, &SweepSource::errorOccurred, this, &MainWindow::onError);
        connect(m_ble, &BleScanner::packetsReceived, this, [this](const std::vector<ble::Packet>& packets) {
            m_blePacketsSinceRate += int(packets.size());
            m_bleView->addPackets(packets);
        });
    }
    m_restartTimer.stop();
    if (m_source)
        m_source->stop();  // the HackRF can do one thing at a time
    if (m_listener)
        m_listener->stop();
    if (m_dmr)
        m_dmr->stop();
    m_ble->setChannel(m_bleChannelCombo->currentData().toInt());
    const bool ok = m_ble->start(currentConfig());
    setRunningUi(ok);
    m_sweepCount = 0;
    m_blePacketsSinceRate = 0;
    m_rateClock.restart();
    if (ok) {
        m_bleDock->show();
        statusBar()->showMessage(tr("Scanning Bluetooth LE channel %1").arg(m_ble->channel()), 4000);
    }
    updateMarkers();
    updateListenUi();
}

void MainWindow::onBleChannelChanged()
{
    if (!m_ble)
        return;
    m_ble->setChannel(m_bleChannelCombo->currentData().toInt());
    updateMarkers();
}

// ---- DMR -------------------------------------------------------------------------------------

bool MainWindow::isDmrScanning() const
{
    return m_dmr && m_dmr->isRunning();
}

void MainWindow::toggleDmrScan()
{
    if (isDmrScanning()) {
        backToSweep();
        return;
    }
    if (m_sourceCombo->currentIndex() == 1) {
        statusBar()->showMessage(tr("DMR scanning needs the HackRF: choose \"HackRF One\" under Device."), 8000);
        return;
    }
    if (!m_dmr) {
        m_dmr = new DmrScanner(this);
        connect(m_dmr, &SweepSource::sweepReady, this, &MainWindow::onSweep);
        connect(m_dmr, &SweepSource::errorOccurred, this, &MainWindow::onError);
        connect(m_dmr, &DmrScanner::burstsReceived, this, [this](const std::vector<dmr::Burst>& bursts) {
            m_dmrBurstsSinceRate += int(bursts.size());
            m_dmrView->addBursts(bursts);
        });
    }
    m_restartTimer.stop();
    if (m_source)
        m_source->stop();  // the HackRF can do one thing at a time
    if (m_listener)
        m_listener->stop();
    if (m_ble)
        m_ble->stop();
    m_dmr->setFrequency(m_dmrFreqSpin->value() * 1e6);
    const bool ok = m_dmr->start(currentConfig());
    setRunningUi(ok);
    m_sweepCount = 0;
    m_dmrBurstsSinceRate = 0;
    m_rateClock.restart();
    if (ok) {
        m_dmrDock->show();
        statusBar()->showMessage(tr("Scanning DMR at %1 MHz").arg(m_dmr->frequency() / 1e6, 0, 'f', 4), 4000);
    }
    updateMarkers();
    updateListenUi();
}

void MainWindow::onDmrFrequencyChanged()
{
    if (m_dmr)
        m_dmr->setFrequency(m_dmrFreqSpin->value() * 1e6);
    updateMarkers();
}

// ---- Signal finder ---------------------------------------------------------------------------

void MainWindow::onFindSignalsToggled(bool on)
{
    if (on) {
        m_finder.clear();
        if (!m_finderClock.isValid())
            m_finderClock.start();
        m_signalDock->show();
        m_signalTimer.start(400);
        refreshSignalList();
        if (isStreaming())
            statusBar()->showMessage(tr("Signal finder runs while sweeping — it pauses while you listen."), 6000);
    } else {
        m_signalTimer.stop();
        m_signalDock->hide();
        m_finder.clear();
    }
}

void MainWindow::refreshSignalList()
{
    const double now = double(m_finderClock.isValid() ? m_finderClock.elapsed() : 0);
    m_signalView->setSignals(m_finder.found(now), now);
}

void MainWindow::onLevelsChanged()
{
    const float top = float(m_refSpin->value());
    const float bottom = top - float(m_rangeSpin->value());
    m_spectrum->setLevels(bottom, top);
    m_waterfall->setLevels(bottom, top);
}

void MainWindow::autoLevel()
{
    if (m_lastRow.isEmpty())
        return;
    QVector<float> s = m_lastRow;
    std::sort(s.begin(), s.end());
    const float noise = s[s.size() / 5];  // 20th percentile ≈ noise floor
    const float peak = s.last();
    const int top = int(std::ceil((peak + 5.f) / 5.f) * 5.f);
    const int bottom = int(std::floor((noise - 5.f) / 5.f) * 5.f);
    m_refSpin->setValue(top);
    m_rangeSpin->setValue(std::clamp(top - bottom, 20, 150));
}

void MainWindow::saveImage()
{
    const QString def = QString("waterfall_%1-%2MHz_%3.png")
                            .arg(m_startSpin->value())
                            .arg(m_stopSpin->value())
                            .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
    const QString path = QFileDialog::getSaveFileName(this, tr("Save waterfall"), def, tr("PNG image (*.png)"));
    if (path.isEmpty())
        return;
    // Save spectrum + waterfall together as they appear on screen.
    QWidget* plots = centralWidget();
    if (!plots->grab().save(path))
        QMessageBox::warning(this, tr("Save failed"), tr("Could not write %1").arg(path));
}

void MainWindow::updateRate()
{
    const double secs = m_rateClock.restart() / 1000.0;
    if (isListening() && secs > 0) {
        m_rateLabel->setText(tr("Listening · %1 MHz around the signal · %2 kHz bins · %3 rows/s")
                                 .arg(HackRFListener::kSampleRate / 1e6, 0, 'g', 3)
                                 .arg(m_lastBinHz / 1e3, 0, 'g', 3)
                                 .arg(m_sweepCount / secs, 0, 'f', 1));
        m_sweepCount = 0;
        return;
    }
    if (isBleScanning() && secs > 0) {
        m_rateLabel->setText(tr("Bluetooth LE · channel %1 (%2 MHz) · %3 packets/s · %4 total")
                                 .arg(m_ble->channel())
                                 .arg(m_ble->channelHz() / 1e6, 0, 'f', 0)
                                 .arg(m_blePacketsSinceRate / secs, 0, 'f', 1)
                                 .arg(m_bleView->packetCount()));
        m_blePacketsSinceRate = 0;
        m_sweepCount = 0;
        return;
    }
    if (isDmrScanning() && secs > 0) {
        m_rateLabel->setText(tr("DMR · %1 MHz · %2 bursts/s · %3 total")
                                 .arg(m_dmr->frequency() / 1e6, 0, 'f', 4)
                                 .arg(m_dmrBurstsSinceRate / secs, 0, 'f', 1)
                                 .arg(m_dmrView->burstCount()));
        m_dmrBurstsSinceRate = 0;
        m_sweepCount = 0;
        return;
    }
    if (!m_source || !m_source->isRunning() || secs <= 0) {
        m_rateLabel->clear();
        return;
    }
    m_rateLabel->setText(tr("%1 sweeps/s · %2 bins · %3 kHz bins")
                             .arg(m_sweepCount / secs, 0, 'f', 1)
                             .arg(m_lastRow.size())
                             .arg(m_lastBinHz / 1e3, 0, 'g', 4));
    m_sweepCount = 0;
}

void MainWindow::loadSettings()
{
    QSettings s;
    const QSignalBlocker blockers[] = {QSignalBlocker(m_startSpin), QSignalBlocker(m_stopSpin),
                                       QSignalBlocker(m_binCombo), QSignalBlocker(m_sourceCombo)};
    m_startSpin->setValue(s.value("startMHz", 88).toInt());
    m_stopSpin->setValue(s.value("stopMHz", 108).toInt());
    const int fft = s.value("fftSize", 512).toInt();
    m_binCombo->setCurrentIndex(std::max(0, m_binCombo->findData(fft)));
    m_lnaSpin->setValue(s.value("lna", 16).toInt());
    m_vgaSpin->setValue(s.value("vga", 20).toInt());
    m_ampCheck->setChecked(s.value("amp", false).toBool());
    m_refSpin->setValue(s.value("refDb", -20).toInt());
    m_rangeSpin->setValue(s.value("rangeDb", 80).toInt());
    m_avgCheck->setChecked(s.value("average", true).toBool());
    m_holdCheck->setChecked(s.value("maxHold", false).toBool());
    m_sourceCombo->setCurrentIndex(s.value("source", 0).toInt() == 1 ? 1 : 0);
    {
        const QSignalBlocker b1(m_listenFreqSpin), b2(m_modeCombo);
        m_listenFreqSpin->setValue(s.value("listenMHz", 100.1).toDouble());
        m_modeCombo->setCurrentIndex(std::clamp(s.value("listenMode", 0).toInt(), 0, 2));
    }
    m_deemphCombo->setCurrentIndex(s.value("deemphasisUs", 75).toInt() == 50 ? 1 : 0);
    m_autoModeCheck->setChecked(s.value("autoDetectMode", true).toBool());
    m_bleChannelCombo->setCurrentIndex(std::clamp(s.value("bleChannel", 37).toInt() - 37, 0, 2));
    {
        const QSignalBlocker b(m_dmrFreqSpin);
        m_dmrFreqSpin->setValue(s.value("dmrMHz", 441.0).toDouble());
    }
    m_findCheck->setChecked(s.value("findSignals", false).toBool());
    m_volumeSlider->setValue(s.value("volume", 60).toInt());
    m_squelchSlider->setValue(s.value("squelch", -100).toInt());
    restoreGeometry(s.value("geometry").toByteArray());
    restoreState(s.value("windowState").toByteArray());

    int match = 0;
    for (int i = 1; i < int(std::size(kPresets)); ++i)
        if (kPresets[i].startMHz == m_startSpin->value() && kPresets[i].stopMHz == m_stopSpin->value())
            match = i;
    m_presetCombo->setCurrentIndex(match);
    m_spectrum->setAveraging(m_avgCheck->isChecked());
    m_spectrum->setMaxHold(m_holdCheck->isChecked());
}

void MainWindow::saveSettings() const
{
    QSettings s;
    s.setValue("startMHz", m_startSpin->value());
    s.setValue("stopMHz", m_stopSpin->value());
    s.setValue("fftSize", m_binCombo->currentData().toInt());
    s.setValue("lna", m_lnaSpin->value());
    s.setValue("vga", m_vgaSpin->value());
    s.setValue("amp", m_ampCheck->isChecked());
    s.setValue("refDb", m_refSpin->value());
    s.setValue("rangeDb", m_rangeSpin->value());
    s.setValue("average", m_avgCheck->isChecked());
    s.setValue("maxHold", m_holdCheck->isChecked());
    if (!m_demoLaunch)  // --demo is a one-off; don't make the simulator the default
        s.setValue("source", m_sourceCombo->currentIndex());
    s.setValue("listenMHz", m_listenFreqSpin->value());
    s.setValue("listenMode", m_modeCombo->currentIndex());
    s.setValue("deemphasisUs", m_deemphCombo->currentData().toInt());
    s.setValue("autoDetectMode", m_autoModeCheck->isChecked());
    s.setValue("bleChannel", m_bleChannelCombo->currentData().toInt());
    s.setValue("dmrMHz", m_dmrFreqSpin->value());
    s.setValue("findSignals", m_findCheck->isChecked());
    s.setValue("volume", m_volumeSlider->value());
    s.setValue("squelch", m_squelchSlider->value());
    s.setValue("geometry", saveGeometry());
    s.setValue("windowState", saveState());
}

void MainWindow::closeEvent(QCloseEvent* e)
{
    saveSettings();
    stopStreaming();
    stopSource();
    e->accept();
}
