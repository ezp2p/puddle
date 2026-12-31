#pragma once

#include <QObject>
#include <QQuickImageProvider>
#include <QUrl>

// "image://qr/<percent-encoded text>": the text as a QR code, black on white with a quiet zone, for the links a person
// hands to someone else. Built only where libqrencode is found; `available()` says whether it was.
class QrImageProvider : public QQuickImageProvider {
public:
    QrImageProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override;
    static bool available();
};

// What QML asks about a link's QR code (`QrCode` in "Puddle.Files").
class QrCode : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // false without libqrencode, and for a text too long for any QR code
    Q_INVOKABLE bool fits(const QString &text) const;
    // the code as a PNG at `file`
    Q_INVOKABLE bool save(const QString &text, const QUrl &file) const;
};
