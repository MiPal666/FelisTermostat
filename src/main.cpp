// SPDX-FileCopyrightText: 2026 Michal Kasík (MiPal)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <sailfishapp.h>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>
#include <QByteArray>
#include <Secrets/secretmanager.h>
#include <Secrets/storedsecretrequest.h>
#include <Secrets/storesecretrequest.h>
#include <Secrets/deletesecretrequest.h>
#include <cstdio>
#include <cstring>
#include <QLocale>
#include <QQmlContext>
#include <QQuickView>
#include <QScopedPointer>
#include <QStandardPaths>
#include <QTranslator>
#include <QUrl>

#define FELISTERMOSTAT_STRINGIFY_IMPL(value) #value
#define FELISTERMOSTAT_STRINGIFY(value) FELISTERMOSTAT_STRINGIFY_IMPL(value)

namespace {
using namespace Sailfish::Secrets;
constexpr int maxCredentialBytes = 4096;

// The Python worker calls the same installed executable with a fixed operation
// and slot, never with credentials in argv or the environment. Private pipes
// carry only bounded payloads; stdout is reserved for a successful read.
bool finishRequest(Request &request)
{
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&request, &Request::statusChanged, &loop, [&]() {
        if (request.status() == Request::Finished)
            loop.quit();
    });
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(25000);
    request.startRequest();
    if (request.status() != Request::Finished)
        loop.exec();
    return request.status() == Request::Finished;
}

int secretHelper(int argc, char *argv[])
{
    if (argc != 4)
        return 4;
    const QByteArray operation(argv[2]);
    const QByteArray slot(argv[3]);
    if ((slot != "a" && slot != "b") ||
            (operation != "read" && operation != "store" && operation != "delete"))
        return 4;
    QCoreApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("cz.feliscatus"));
    app.setApplicationName(QStringLiteral("felistermostat"));
    SecretManager manager;
    const Secret::Identifier identifier(
        QStringLiteral("FelisTermostat/config-") + QString::fromLatin1(slot),
        QString(), QStringLiteral("org.sailfishos.secrets.plugin.storage.sqlite"));

    if (operation == "read") {
        StoredSecretRequest request;
        request.setManager(&manager);
        request.setIdentifier(identifier);
        request.setUserInteractionMode(SecretManager::SystemInteraction);
        if (!finishRequest(request))
            return 4;
        if (request.result().errorCode() == Result::InvalidSecretError)
            return 3;
        if (request.result().code() != Result::Succeeded)
            return 4;
        const QByteArray bytes = request.secret().data();
        if (bytes.isEmpty() || bytes.size() > maxCredentialBytes)
            return 4;
        return std::fwrite(bytes.constData(), 1, bytes.size(), stdout)
                == static_cast<size_t>(bytes.size()) && std::fflush(stdout) == 0 ? 0 : 4;
    }
    if (operation == "delete") {
        DeleteSecretRequest request;
        request.setManager(&manager);
        request.setIdentifier(identifier);
        request.setUserInteractionMode(SecretManager::SystemInteraction);
        if (!finishRequest(request))
            return 4;
        if (request.result().errorCode() == Result::InvalidSecretError)
            return 3;
        return request.result().code() == Result::Succeeded ? 0 : 4;
    }
    QByteArray bytes(maxCredentialBytes + 1, '\0');
    const size_t count = std::fread(bytes.data(), 1, bytes.size(), stdin);
    if (std::ferror(stdin) || count == 0 || count > maxCredentialBytes)
        return 4;
    bytes.resize(static_cast<int>(count));
    StoreSecretRequest request;
    request.setManager(&manager);
    Secret secret(identifier);
    secret.setType(Secret::TypeBlob);
    secret.setData(bytes);
    request.setSecretStorageType(StoreSecretRequest::StandaloneDeviceLockSecret);
    request.setDeviceLockUnlockSemantic(SecretManager::DeviceLockKeepUnlocked);
    request.setAccessControlMode(SecretManager::OwnerOnlyMode);
    request.setEncryptionPluginName(QStringLiteral("org.sailfishos.secrets.plugin.encryption.openssl"));
    request.setUserInteractionMode(SecretManager::SystemInteraction);
    request.setSecret(secret);
    return finishRequest(request) && request.result().code() == Result::Succeeded ? 0 : 4;
}
}

int main(int argc, char *argv[])
{
    if (argc > 1 && std::strcmp(argv[1], "--secret-helper") == 0)
        return secretHelper(argc, argv);
    QScopedPointer<QGuiApplication> app(SailfishApp::application(argc, argv));
    app->setOrganizationName(QStringLiteral("cz.feliscatus"));
    app->setApplicationName(QStringLiteral("felistermostat"));
#ifdef FELISTERMOSTAT_BUILD_VERSION
    app->setApplicationVersion(QString::fromLatin1(FELISTERMOSTAT_STRINGIFY(FELISTERMOSTAT_BUILD_VERSION)));
#endif

    QTranslator translator;
    if (translator.load(QLocale::system(), QStringLiteral("harbour-felistermostat"),
                        QStringLiteral("-"), SailfishApp::pathTo(QStringLiteral("translations")).toLocalFile()))
        app->installTranslator(&translator);

    QScopedPointer<QQuickView> view(SailfishApp::createView());
    const QString configPath = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        + QStringLiteral("/thermostat.json");
    view->rootContext()->setContextProperty(QStringLiteral("thermostatConfigPath"), configPath);
    view->setSource(SailfishApp::pathTo(QStringLiteral("qml/harbour-felistermostat.qml")));
    if (view->status() == QQuickView::Error)
        return 1;
    view->show();
    return app->exec();
}
