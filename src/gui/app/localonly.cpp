#include "localonly.h"

#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QQmlEngine>
#include <QQmlNetworkAccessManagerFactory>

namespace {

class LocalManager : public QNetworkAccessManager {
public:
    using QNetworkAccessManager::QNetworkAccessManager;

protected:
    QNetworkReply *createRequest(Operation op, const QNetworkRequest &request, QIODevice *body) override
    {
        const QUrl url = request.url();
        const QString scheme = url.scheme();
        // a file: with a host is a share on another computer
        if (scheme == QLatin1String("qrc") || scheme == QLatin1String("data") ||
            (scheme == QLatin1String("file") && url.host().isEmpty()))
            return QNetworkAccessManager::createRequest(op, request, body);
        QNetworkRequest none(request);
        none.setUrl(QUrl()); // no address: the reply fails without anything leaving
        return QNetworkAccessManager::createRequest(op, none, body);
    }
};

class LocalFactory : public QQmlNetworkAccessManagerFactory {
public:
    QNetworkAccessManager *create(QObject *parent) override { return new LocalManager(parent); }
};

} // namespace

void loadLocalOnly(QQmlEngine &engine)
{
    static LocalFactory factory; // outlives every engine; it holds nothing
    engine.setNetworkAccessManagerFactory(&factory);
}
