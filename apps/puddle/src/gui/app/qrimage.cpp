#include "qrimage.h"

#include <QPainter>
#include <QUrl>

#ifdef PUDDLE_HAVE_QRENCODE
#include <qrencode.h>
#endif

bool QrImageProvider::available()
{
#ifdef PUDDLE_HAVE_QRENCODE
    return true;
#else
    return false;
#endif
}

// The code `want` pixels square; null if there is none to draw
static QImage draw(const QString &text, int want)
{
#ifdef PUDDLE_HAVE_QRENCODE
    const QByteArray bytes = text.toUtf8();
    if (bytes.isEmpty())
        return QImage();
    // medium error correction while it fits, low for the long ones (a Pool's invite)
    QRcode *qr = QRcode_encodeString(bytes.constData(), 0, QR_ECLEVEL_M, QR_MODE_8, 1);
    if (!qr)
        qr = QRcode_encodeString(bytes.constData(), 0, QR_ECLEVEL_L, QR_MODE_8, 1);
    if (!qr)
        return QImage();
    const int quiet = 4, n = qr->width + 2 * quiet;
    const int cell = qMax(1, want / n); // whole pixels, so every module is the same size
    QImage img(n * cell, n * cell, QImage::Format_RGB32);
    img.fill(Qt::white);
    QPainter p(&img);
    for (int y = 0; y < qr->width; y++)
        for (int x = 0; x < qr->width; x++)
            if (qr->data[y * qr->width + x] & 1)
                p.fillRect((x + quiet) * cell, (y + quiet) * cell, cell, cell, Qt::black);
    QRcode_free(qr);
    return img;
#else
    (void)text;
    (void)want;
    return QImage();
#endif
}

QImage QrImageProvider::requestImage(const QString &id, QSize *size, const QSize &requestedSize)
{
    const int want = requestedSize.width() > 0 ? requestedSize.width() : 256;
    QImage img = draw(QUrl::fromPercentEncoding(id.toUtf8()), want);
    if (img.isNull()) {
        img = QImage(want, want, QImage::Format_RGB32);
        img.fill(Qt::white);
    }
    if (size)
        *size = img.size();
    return img;
}

bool QrCode::fits(const QString &text) const
{
    return !draw(text, 1).isNull();
}

bool QrCode::save(const QString &text, const QUrl &file) const
{
    const QImage img = draw(text, 1024);
    return !img.isNull() && file.isLocalFile() && img.save(file.toLocalFile(), "PNG");
}
