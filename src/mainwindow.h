#pragma once
#include "demod.h"  // dsp::Mode
#include "signalfinder.h"
#include "sweepsource.h"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QTimer>
#include <QVector>

class BleScanner;
class BleView;
class DmrScanner;
class DmrView;
class HackRFListener;
class QCheckBox;
class QComboBox;
class QDockWidget;
class QDoubleSpinBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
class SignalListView;
class SpectrumWidget;
class WaterfallWidget;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(bool demo, QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent* e) override;

private slots:
    void toggleRunning();
    void onSweep(double startHz, double binHz, const QVector<float>& db, int sweeps);
    void onError(const QString& msg);
    void onSourceChanged(int index);
    void onPresetChosen(int index);
    void onTuningEdited();
    void onGainChanged();
    void onLevelsChanged();
    void autoLevel();
    void saveImage();
    void updateRate();
    void onSignalDoubleClicked(double hz);
    void onListenFrequencyEdited();
    void onModeChanged(int index);
    void onDetectionFinished(bool decided, dsp::Mode mode, float snrDb, float bandwidthHz);
    void onVolumeChanged(int value);
    void onSquelchChanged(int value);
    void onDeemphasisChanged();
    void updateMeter();
    void backToSweep();
    void toggleBleScan();
    void onBleChannelChanged();
    void toggleDmrScan();
    void onDmrFrequencyChanged();
    void onFindSignalsToggled(bool on);
    void refreshSignalList();

private:
    void tuneTo(double hz);
    double snapToSignal(double hz) const;
    QString channelName(double hz) const;
    void stopStreaming();  // stops listening and BLE scanning
    bool isListening() const;
    bool isBleScanning() const;
    bool isDmrScanning() const;
    bool isStreaming() const { return isListening() || isBleScanning() || isDmrScanning(); }
    void updateMarkers();
    void updateListenUi();
    void buildUi();
    void createSource(bool simulated);
    SweepConfig currentConfig() const;
    bool startSource();
    void stopSource();
    void setRunningUi(bool running);
    void loadSettings();
    void saveSettings() const;

    SweepSource* m_source = nullptr;
    bool m_demoLaunch = false;  // started with --demo

    SpectrumWidget* m_spectrum = nullptr;
    WaterfallWidget* m_waterfall = nullptr;

    QComboBox* m_sourceCombo = nullptr;
    QLabel* m_deviceLabel = nullptr;
    QPushButton* m_runButton = nullptr;
    QComboBox* m_presetCombo = nullptr;
    QSpinBox* m_startSpin = nullptr;
    QSpinBox* m_stopSpin = nullptr;
    QComboBox* m_binCombo = nullptr;
    QSpinBox* m_lnaSpin = nullptr;
    QSpinBox* m_vgaSpin = nullptr;
    QCheckBox* m_ampCheck = nullptr;
    QSpinBox* m_refSpin = nullptr;
    QSpinBox* m_rangeSpin = nullptr;
    QCheckBox* m_avgCheck = nullptr;
    QCheckBox* m_holdCheck = nullptr;

    QLabel* m_rateLabel = nullptr;
    QLabel* m_hoverLabel = nullptr;

    // Listening
    HackRFListener* m_listener = nullptr;
    QDoubleSpinBox* m_listenFreqSpin = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QLabel* m_channelLabel = nullptr;
    QCheckBox* m_autoModeCheck = nullptr;
    QLabel* m_detectLabel = nullptr;  // last detection result
    QComboBox* m_deemphCombo = nullptr;  // item data: time constant in µs
    QSlider* m_volumeSlider = nullptr;
    QSlider* m_squelchSlider = nullptr;
    QLabel* m_squelchLabel = nullptr;
    QProgressBar* m_signalBar = nullptr;
    QPushButton* m_sweepButton = nullptr;
    QTimer m_meterTimer;

    // Bluetooth LE
    BleScanner* m_ble = nullptr;
    BleView* m_bleView = nullptr;
    QDockWidget* m_bleDock = nullptr;
    QComboBox* m_bleChannelCombo = nullptr;
    QPushButton* m_bleButton = nullptr;
    int m_blePacketsSinceRate = 0;

    DmrScanner* m_dmr = nullptr;
    DmrView* m_dmrView = nullptr;
    QDockWidget* m_dmrDock = nullptr;
    QDoubleSpinBox* m_dmrFreqSpin = nullptr;
    QPushButton* m_dmrButton = nullptr;
    int m_dmrBurstsSinceRate = 0;

    // Signal finder (lists demodulable signals in the sweep)
    SignalFinder m_finder;
    SignalListView* m_signalView = nullptr;
    QDockWidget* m_signalDock = nullptr;
    QCheckBox* m_findCheck = nullptr;
    QTimer m_signalTimer;
    QElapsedTimer m_finderClock;

    QTimer m_restartTimer;  // debounces retunes while the user is typing
    QTimer m_rateTimer;
    QElapsedTimer m_rateClock;
    int m_sweepCount = 0;
    double m_lastStartHz = 0;
    double m_lastBinHz = 0;
    QVector<float> m_lastRow;
};
