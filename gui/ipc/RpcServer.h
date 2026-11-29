#pragma once

#include <functional>

#include <QJsonObject>
#include <QLocalServer>

namespace viki {

// Newline-delimited JSON-RPC 2.0 over a local socket ("vikicad").
// One request per line, one response per line. Consumable from any language
// in a few lines — designed for AI agents driving the running GUI.
//
// The socket name is INSTANCE-SCOPED: `VIKICAD_SOCKET` overrides it (default
// "vikicad"). The test harness gives every run its own name so it can never
// attach to — and drive — a user's open window, which is exactly what happens
// when two instances share one global name.
class RpcServer : public QObject {
    Q_OBJECT
public:
    // The handler receives {method, params} and returns the result object
    // (or {"error": "..."} to signal failure).
    using Handler = std::function<QJsonObject(const QString&, const QJsonObject&)>;

    explicit RpcServer(Handler handler, QObject* parent = nullptr);

    bool start();
    static QString socketName()
    {
        return qEnvironmentVariable("VIKICAD_SOCKET", QStringLiteral("vikicad"));
    }
    QString serverName() const { return socketName(); }
    QString lastError() const { return m_error; }

private:
    void onNewConnection();

    QLocalServer m_server;
    Handler m_handler;
    QString m_error;
};

} // namespace viki
