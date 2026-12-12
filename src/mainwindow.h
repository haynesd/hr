#pragma once
#include "sweepsource.h"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QTimer>
#include <QVector>

class HackRFListener;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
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
    void onVolumeChanged(int value);
    void onSquelchChanged(int value);
    void updateMeter();
    void backToSweep();

private:
    void tuneTo(double hz);
    double snapToSignal(double hz) const;
    void stopListening();
    bool isListening() const;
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
    QSlider* m_volumeSlider = nullptr;
    QSlider* m_squelchSlider = nullptr;
    QLabel* m_squelchLabel = nullptr;
    QProgressBar* m_signalBar = nullptr;
    QPushButton* m_sweepButton = nullptr;
    QTimer m_meterTimer;

    QTimer m_restartTimer;  // debounces retunes while the user is typing
    QTimer m_rateTimer;
    QElapsedTimer m_rateClock;
    int m_sweepCount = 0;
    double m_lastStartHz = 0;
    double m_lastBinHz = 0;
    QVector<float> m_lastRow;
};
