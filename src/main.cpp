#include "mainwindow.h"

#include <QApplication>
#include <QIcon>
#include <QPalette>
#include <QStyleFactory>
#include <QVector>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    QApplication::setOrganizationName("hackrf-waterfall");
    QApplication::setApplicationName("HackRF Waterfall");
    QApplication::setWindowIcon(QIcon(":/appicon.png"));  // title bar / taskbar

    // Rows cross from the libusb thread to the GUI thread through a queued signal.
    qRegisterMetaType<QVector<float>>("QVector<float>");

    // Dark Fusion theme suits RF displays.
    app.setStyle(QStyleFactory::create("Fusion"));
    QPalette pal;
    pal.setColor(QPalette::Window, QColor(30, 34, 40));
    pal.setColor(QPalette::WindowText, QColor(220, 224, 230));
    pal.setColor(QPalette::Base, QColor(20, 23, 28));
    pal.setColor(QPalette::AlternateBase, QColor(36, 40, 47));
    pal.setColor(QPalette::Text, QColor(220, 224, 230));
    pal.setColor(QPalette::Button, QColor(42, 47, 55));
    pal.setColor(QPalette::ButtonText, QColor(220, 224, 230));
    pal.setColor(QPalette::Highlight, QColor(0, 150, 200));
    pal.setColor(QPalette::HighlightedText, Qt::white);
    pal.setColor(QPalette::ToolTipBase, QColor(20, 23, 28));
    pal.setColor(QPalette::ToolTipText, QColor(220, 224, 230));
    pal.setColor(QPalette::Disabled, QPalette::Text, QColor(110, 115, 125));
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(110, 115, 125));
    app.setPalette(pal);

    const bool demo = app.arguments().contains("--demo");
    MainWindow w(demo);
    w.resize(1360, 860);
    w.show();
    return app.exec();
}
