// SPDX-FileCopyrightText: 2026 Michal Kasík (MiPal)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <sailfishapp.h>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QElapsedTimer>
#include <QMutex>
#include <QWaitCondition>
#include <QThread>
#include <QTimer>
#include <QByteArray>
#include <Secrets/secretmanager.h>
#include <Secrets/storedsecretrequest.h>
#include <Secrets/storesecretrequest.h>
#include <Secrets/deletesecretrequest.h>
#include <cstring>
#include <functional>
#include <memory>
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
constexpr int secretEventType = QEvent::User + 37;

struct SecretJob {
    QByteArray operation;
    QByteArray slot;
    QByteArray payload;
    QByteArray output;
    QMutex mutex;
    QWaitCondition finished;
    bool done = false;
    bool abandoned = false;
    int code = 4;
};

class SecretEvent : public QEvent {
public:
    explicit SecretEvent(const std::shared_ptr<SecretJob> &value)
        : QEvent(static_cast<QEvent::Type>(secretEventType)), job(value) {}
    std::shared_ptr<SecretJob> job;
};

// All Secrets requests and the SecretManager live on the GUI thread.
// Python's PyOtherSide worker waits on a condition, not a nested Qt event
// loop. The UI remains responsive, including system lock-code dialogs.
class SecretBridge : public QObject {
public:
    explicit SecretBridge(QObject *parent = nullptr) : QObject(parent) {}
    ~SecretBridge() override
    {
        shutdown();
        // Destroy requests before the member SecretManager is destroyed.
        const auto pendingChildren = children();
        for (auto *child : pendingChildren)
            delete child;
    }

    bool submit(const std::shared_ptr<SecretJob> &job)
    {
        QMutexLocker lock(&m_pendingMutex);
        if (!m_accepting || m_pending)
            return false;
        m_pending = job;
        QCoreApplication::postEvent(this, new SecretEvent(job));
        return true;
    }

    void shutdown()
    {
        std::shared_ptr<SecretJob> job;
        {
            QMutexLocker lock(&m_pendingMutex);
            m_accepting = false;
            job = m_pending;
        }
        m_failed = true;
        if (job)
            complete(job, 4);
    }

protected:
    bool event(QEvent *event) override
    {
        if (event->type() != static_cast<QEvent::Type>(secretEventType))
            return QObject::event(event);
        const auto job = static_cast<SecretEvent *>(event)->job;
        bool abandoned;
        {
            QMutexLocker lock(&job->mutex);
            abandoned = job->abandoned;
        }
        if (abandoned) {
            m_failed = true;
            complete(job, 4);
            return true;
        }
        if (m_failed) {
            complete(job, 4);
            return true;
        }
        const Secret::Identifier identifier(
            QStringLiteral("FelisTermostat/config-") + QString::fromLatin1(job->slot),
            QString(), QStringLiteral("org.sailfishos.secrets.plugin.storage.sqlite"));

        if (job->operation == "read") {
            auto *request = new StoredSecretRequest(this);
            request->setManager(&m_manager);
            request->setIdentifier(identifier);
            request->setUserInteractionMode(SecretManager::SystemInteraction);
            start(request, job, [request](QByteArray &output) {
                if (request->result().errorCode() == Result::InvalidSecretError)
                    return 3;
                if (request->result().code() != Result::Succeeded)
                    return 4;
                output = request->secret().data();
                return !output.isEmpty() && output.size() <= maxCredentialBytes ? 0 : 4;
            });
        } else if (job->operation == "delete") {
            auto *request = new DeleteSecretRequest(this);
            request->setManager(&m_manager);
            request->setIdentifier(identifier);
            request->setUserInteractionMode(SecretManager::SystemInteraction);
            start(request, job, [request](QByteArray &) {
                if (request->result().errorCode() == Result::InvalidSecretError)
                    return 3;
                return request->result().code() == Result::Succeeded ? 0 : 4;
            });
        } else {
            auto *request = new StoreSecretRequest(this);
            request->setManager(&m_manager);
            Secret secret(identifier);
            secret.setType(Secret::TypeBlob);
            secret.setData(job->payload);
            request->setSecretStorageType(StoreSecretRequest::StandaloneDeviceLockSecret);
            request->setDeviceLockUnlockSemantic(SecretManager::DeviceLockKeepUnlocked);
            request->setAccessControlMode(SecretManager::OwnerOnlyMode);
            request->setEncryptionPluginName(QStringLiteral("org.sailfishos.secrets.plugin.encryption.openssl"));
            request->setUserInteractionMode(SecretManager::SystemInteraction);
            request->setSecret(secret);
            start(request, job, [request](QByteArray &) {
                return request->result().code() == Result::Succeeded ? 0 : 4;
            });
        }
        return true;
    }

private:
    SecretManager m_manager;
    bool m_failed = false;
    QMutex m_pendingMutex;
    bool m_accepting = true;
    std::shared_ptr<SecretJob> m_pending;

    void complete(const std::shared_ptr<SecretJob> &job, int code,
                         const QByteArray &output = QByteArray())
    {
        {
            QMutexLocker lock(&m_pendingMutex);
            if (m_pending == job)
                m_pending.reset();
        }
        QMutexLocker lock(&job->mutex);
        if (job->abandoned) {
            m_failed = true;
            return;
        }
        if (job->done)
            return;
        job->code = code;
        if (code == 0)
            job->output = output;
        job->done = true;
        job->finished.wakeAll();
    }

    void start(Request *request, const std::shared_ptr<SecretJob> &job,
               const std::function<int(QByteArray &)> &result)
    {
        // Only one worker transaction may be active. A timed-out daemon
        // operation could still finish later; fail closed for this process.
        auto *timer = new QTimer(request);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, request, [this, request, job]() {
            m_failed = true;
            complete(job, 4);
            request->deleteLater();
        });
        connect(request, &Request::statusChanged, request,
                [this, request, timer, job, result]() {
            if (request->status() != Request::Finished)
                return;
            timer->stop();
            QByteArray output;
            const int code = result(output);
            complete(job, code, output);
            request->deleteLater();
        });
        timer->start(25000);
        request->startRequest();
    }
};

SecretBridge *secretBridge = nullptr;
}

// Only an in-process caller can access this ABI. There is deliberately no
// command-line credential reader, separate helper or secret-bearing IPC.
extern "C" Q_DECL_EXPORT int felis_thermostat_secret(
    const char *operation, const char *slot, const char *input, int inputLength,
    char *output, int outputCapacity, int *outputLength)
{
    if (!secretBridge || !QCoreApplication::instance() ||
            QThread::currentThread() == secretBridge->thread() ||
            !operation || !slot || !output || !outputLength ||
            outputCapacity < maxCredentialBytes || inputLength < 0 ||
            inputLength > maxCredentialBytes || (inputLength && !input))
        return 4;
    *outputLength = 0;
    const QByteArray op(operation), position(slot);
    if ((position != "a" && position != "b") ||
            (op != "read" && op != "store" && op != "delete") ||
            ((op == "store") != (inputLength > 0)))
        return 4;
    auto job = std::make_shared<SecretJob>();
    job->operation = op;
    job->slot = position;
    if (inputLength)
        job->payload = QByteArray(input, inputLength);
    QMutexLocker lock(&job->mutex);
    if (!secretBridge->submit(job))
        return 4;
    QElapsedTimer elapsed;
    elapsed.start();
    while (!job->done) {
        const qint64 remaining = 30000 - elapsed.elapsed();
        if (remaining <= 0) {
            job->abandoned = true;
            return 4;
        }
        job->finished.wait(&job->mutex, static_cast<unsigned long>(remaining));
    }
    if (job->code != 0)
        return job->code;
    if (job->output.size() > outputCapacity)
        return 4;
    if (!job->output.isEmpty())
        std::memcpy(output, job->output.constData(), job->output.size());
    *outputLength = job->output.size();
    return 0;
}

int main(int argc, char *argv[])
{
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

    SecretBridge bridge;
    secretBridge = &bridge;
    QObject::connect(app.data(), &QCoreApplication::aboutToQuit, &bridge,
                     [&bridge]() { bridge.shutdown(); });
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
