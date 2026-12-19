// PASSERELLE (t_45cbcfde) — the « Passerelle » dock, proved with a FAKE BACKEND
// (no network, no real `gh`, no child process) plus the REAL MainWindow driven
// by the `passerelle` IPC verb.
//
//   (a) Profil Hermes: the prompt goes to stdin (--query-file -), carries the
//       LIVE context block built AT SEND TIME (not the preview), and the session
//       is resumed by name; one run at a time.
//   (b) offline failures are NAMED (profil inconnu, hermes absent du PATH,
//       code de sortie ≠ 0, clé d'env absente, HTTP ≠ 200, endpoint injoignable)
//       without a modal, and the message stays resendable.
//   (c) Endpoint OpenAI-compatible: the request advertises vikicad_exec /
//       vikicad_query / github_issue_create; tool calls run through the host's
//       rpc (CommandProcessor); the loop stops at 8 iterations.
//   (d) github_issue_create relays title/body/labels, reloads the issue URL and
//       shows it; the gh argument list is never a shell string; a wrong-repo URL
//       is refused.
//   (e) prefs persist transport/profile/session/baseUrl/model/apiKeyEnv and
//       NEVER the secret value.
//   (f) MainWindow: `connect passerelle` drives the SAME slots, `query ui`
//       publishes `passerelle`, the context block names the window/on-doc/
//       socket/CLI, and a tool exec really goes through the ONE CommandProcessor
//       (one undo takes it away).

#include <QtTest>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMenu>
#include <QMenuBar>
#include <QProcess>
#include <QTabBar>
#include <QTemporaryDir>
#include <QToolButton>

#include "MainWindow.h"
#include "TestIsolation.h"
#include "cmd/Keymap.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "io/NativeStore.h"
#include "ipc/RpcServer.h"
#include "panels/PasserellePanel.h"

using namespace viki;

namespace {

QString readFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(f.readAll());
}

QJsonObject assistantText(const QString& text)
{
    return QJsonObject{
        {QStringLiteral("choices"),
         QJsonArray{QJsonObject{
             {QStringLiteral("message"),
              QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                          {QStringLiteral("content"), text}}}}}}};
}

QJsonObject assistantToolCalls(const QJsonArray& calls)
{
    return QJsonObject{
        {QStringLiteral("choices"),
         QJsonArray{QJsonObject{
             {QStringLiteral("message"),
              QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                          {QStringLiteral("content"), QString()},
                          {QStringLiteral("tool_calls"), calls}}}}}}};
}

QJsonObject toolCall(const QString& id, const QString& name, const QJsonObject& args)
{    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"),
         QJsonObject{{QStringLiteral("name"), name},
                     {QStringLiteral("arguments"),
                      QString::fromUtf8(
                          QJsonDocument(args).toJson(QJsonDocument::Compact))}}}};
}

QString transcriptOf(const QJsonObject& state)
{
    QStringList lines;
    for (const QJsonValue& v : state.value(QStringLiteral("transcript")).toArray())
        lines << v.toString();
    return lines.join(QLatin1Char('\n'));
}

} // namespace

class TestPasserelle : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanupTestCase();

    void hermesTransportSendsLiveContextOnStdinAndKeepsSession();
    void hermesOfflineReasonsAreNamed();
    void hermesOneRunAtATimeAndPrefsNeverHoldTheSecret();
    void newSessionStartsAFreshNamedThread();
    void endpointTransportRunsVikicadToolsThroughHostRpc();
    void endpointToolLoopStopsAtEightIterations();
    void endpointNamesHttpNetworkAndMissingKeyFailures();
    void githubIssueToolCreatesIssueAndDisplaysReloadedUrl();
    void githubIssueRefusalIsReportedWithoutStoppingTheRun();
    void ghIssueArgsAreAListNeverAShellString();
    void ipcVerbDrivesDockAndQueryUiPublishesIt();
    void mainWindowPanelToolCallGoesThroughTheOneCommandProcessorAndUndoes();
    void freshWindowPasserelleIsOneActionAway();

private:
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QJsonObject rpcResult(const QString& method, const QJsonObject& params = {});
    QJsonObject ui();
    QJsonObject exec(const QString& line);
    QJsonArray entities();
    QJsonObject passerelle(const QJsonObject& params);
    void resetPrefs();

    QTemporaryDir m_dir;
    QString m_prefs;
    QString m_profilesDir;
};

void TestPasserelle::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-passerelle-tests"));
    qputenv("VIKICAD_SOCKET",
            QStringLiteral("vikicad-passerelle-tests-%1")
                .arg(QCoreApplication::applicationPid())
                .toLocal8Bit());
    QVERIFY(m_dir.isValid());
    m_prefs = m_dir.filePath(QStringLiteral("passerelle.json"));
    qputenv("VIKICAD_PASSERELLE_PREFS", m_prefs.toLocal8Bit());
    m_profilesDir = m_dir.filePath(QStringLiteral("profiles"));
    QDir().mkpath(m_profilesDir + QStringLiteral("/bigb-dessinateur-trafic"));
    QDir().mkpath(m_profilesDir + QStringLiteral("/demo-agent"));
    qputenv("VIKICAD_HERMES_PROFILES_DIR", m_profilesDir.toLocal8Bit());
}

void TestPasserelle::init()
{
    resetPrefs();
}

void TestPasserelle::cleanupTestCase() {}

void TestPasserelle::resetPrefs()
{
    QFile::remove(m_prefs);
}

QJsonObject TestPasserelle::rpc(const QString& method, const QJsonObject& params)
{
    QLocalSocket socket;
    socket.connectToServer(RpcServer::socketName());
    QElapsedTimer timer;
    timer.start();
    while (!socket.waitForConnected(20)) {
        if (timer.elapsed() > 5000)
            return {};
        QCoreApplication::processEvents();
    }
    const QJsonObject req{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                          {QStringLiteral("id"), 1},
                          {QStringLiteral("method"), method},
                          {QStringLiteral("params"), params}};
    socket.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + "\n");
    socket.flush();
    QByteArray line;
    while (!line.endsWith('\n') && timer.elapsed() < 5000) {
        QCoreApplication::processEvents();
        if (socket.bytesAvailable() > 0 || socket.waitForReadyRead(20))
            line += socket.readAll();
    }
    socket.disconnectFromServer();
    return QJsonDocument::fromJson(line).object();
}

QJsonObject TestPasserelle::rpcResult(const QString& method, const QJsonObject& params)
{
    const QJsonObject full = rpc(method, params);
    if (full.contains(QStringLiteral("error")))
        return QJsonObject{{QStringLiteral("rpcError"),
                            full.value(QStringLiteral("error")).toObject()}};
    return full.value(QStringLiteral("result")).toObject();
}

QJsonObject TestPasserelle::ui()
{
    return rpcResult(QStringLiteral("query"),
                     {{QStringLiteral("kind"), QStringLiteral("ui")}});
}

QJsonObject TestPasserelle::exec(const QString& line)
{
    return rpcResult(QStringLiteral("exec"), {{QStringLiteral("line"), line}});
}

QJsonArray TestPasserelle::entities()
{
    return rpcResult(QStringLiteral("query"),
                     {{QStringLiteral("kind"), QStringLiteral("entities")}})
        .value(QStringLiteral("entities"))
        .toArray();
}

QJsonObject TestPasserelle::passerelle(const QJsonObject& params)
{
    return rpcResult(QStringLiteral("passerelle"), params);
}

// ---------------------------------------------------------------------------

void TestPasserelle::hermesTransportSendsLiveContextOnStdinAndKeepsSession()
{
    PasserellePanel panel;
    panel.setProfilesForTest({QStringLiteral("bigb-dessinateur-trafic"),
                              QStringLiteral("demo-agent")});
    int builds = 0;
    PasserellePanel::Host host;
    host.contextText = [&builds] {
        ++builds;
        return QStringLiteral("## Contexte vikiCAD\nbuild=%1").arg(builds);
    };
    host.rpc = [](const QString&, const QJsonObject&) { return QJsonObject{}; };
    panel.setHost(host);
    panel.refreshContextPreview();
    QVERIFY(panel.contextPreviewText().contains(QStringLiteral("build=")));

    QStringList capturedArgs;
    QByteArray capturedStdin;
    int calls = 0;
    panel.setHermesRunner([&](const QStringList& args, const QByteArray& in,
                              std::function<void(bool, int, const QByteArray&,
                                                 const QByteArray&)> done) {
        ++calls;
        capturedArgs = args;
        capturedStdin = in;
        done(true, 0, QByteArray("réponse de l'agent"), QByteArray());
    });
    panel.setTransportChecked(QStringLiteral("hermes"));
    panel.setProfile(QStringLiteral("bigb-dessinateur-trafic"));
    panel.setSessionName(QStringLiteral("vikicad-passerelle"));
    panel.setJoinContext(true);
    panel.submitMessage(QStringLiteral("Bonjour l'agent"));

    QCOMPARE(calls, 1);
    const QStringList expectedArgs{
        QStringLiteral("-p"), QStringLiteral("bigb-dessinateur-trafic"),
        QStringLiteral("chat"),
        QStringLiteral("--continue"), QStringLiteral("vikicad-passerelle"),
        QStringLiteral("--create-if-missing"),
        QStringLiteral("--query-file"), QStringLiteral("-"),
        QStringLiteral("--oneshot"), QStringLiteral("-Q"),
        QStringLiteral("--format"), QStringLiteral("text")};
    QCOMPARE(capturedArgs, expectedArgs);

    const QString prompt = QString::fromUtf8(capturedStdin);
    QVERIFY2(prompt.contains(QStringLiteral("## Contexte vikiCAD")),
             qPrintable(prompt));
    // The preview was built earlier (build=1); the send rebuilt it (build=2+):
    // the prompt carries the LIVE context, not the preview copy.
    QVERIFY2(prompt.contains(QStringLiteral("build=2")) || prompt.contains(QStringLiteral("build=3")),
             qPrintable(prompt));
    QVERIFY(prompt.contains(QStringLiteral("## Message de Lex")));
    QVERIFY(prompt.contains(QStringLiteral("Bonjour l'agent")));

    const QJsonObject state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("transport")).toString(), QStringLiteral("hermes"));
    QCOMPARE(state.value(QStringLiteral("running")).toBool(), false);
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("ready"));
    QCOMPARE(state.value(QStringLiteral("sendEnabled")).toBool(), true);
    QCOMPARE(state.value(QStringLiteral("session")).toString(),
             QStringLiteral("vikicad-passerelle"));
    QVERIFY(state.value(QStringLiteral("lastContextBytes")).toInt() > 0);
    const QString transcript = panel.transcriptText();
    QVERIFY(transcript.contains(QStringLiteral("Lex: Bonjour l'agent")));
    QVERIFY(transcript.contains(QStringLiteral("Agent: réponse de l'agent")));
    QVERIFY(transcript.contains(QStringLiteral("contexte vikiCAD joint")));
    QVERIFY(state.value(QStringLiteral("transcript")).toArray().size() >= 3);
}

void TestPasserelle::hermesOfflineReasonsAreNamed()
{
    PasserellePanel panel;
    panel.setProfilesForTest({QStringLiteral("alpha")});
    int calls = 0;
    panel.setHermesRunner([&](const QStringList&, const QByteArray&,
                              std::function<void(bool, int, const QByteArray&,
                                                 const QByteArray&)> done) {
        ++calls;
        done(true, 0, QByteArray("ok"), QByteArray());
    });
    panel.setTransportChecked(QStringLiteral("hermes"));

    // 1. unknown profile
    panel.setProfile(QStringLiteral("inconnu"));
    panel.submitMessage(QStringLiteral("premier"));
    QCOMPARE(calls, 0);
    QJsonObject state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
    QVERIFY2(state.value(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("profil inconnu")),
             qPrintable(state.value(QStringLiteral("lastError")).toString()));
    QVERIFY(state.value(QStringLiteral("lastError")).toString().contains(QStringLiteral("alpha")));
    QCOMPARE(state.value(QStringLiteral("lastUserMessage")).toString(), QStringLiteral("premier"));
    QCOMPARE(state.value(QStringLiteral("retryEnabled")).toBool(), true);
    QVERIFY(panel.transcriptText().contains(QStringLiteral("Lex: premier")));
    QVERIFY(panel.transcriptText().contains(QStringLiteral("! profil inconnu")));

    // 2. hermes absent from PATH: no injected runner, the resolved binary is
    // missing. The failure is named BEFORE any process spawn.
    panel.setProfile(QStringLiteral("alpha"));
    panel.setHermesRunner(nullptr);
    panel.setHermesProgram(QStringLiteral("/nonexistent/bin/hermes-passerelle"));
    panel.submitMessage(QStringLiteral("deuxieme"));
    state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
    QVERIFY2(state.value(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("hermes absent du PATH")),
             qPrintable(state.value(QStringLiteral("lastError")).toString()));

    // 3. exit code != 0: the reason names the code and the stderr tail
    panel.setHermesRunner([&](const QStringList&, const QByteArray&,
                              std::function<void(bool, int, const QByteArray&,
                                                 const QByteArray&)> done) {
        ++calls;
        done(true, 2, QByteArray(), QByteArray("boom stderr"));
    });
    panel.submitMessage(QStringLiteral("troisieme"));
    QCOMPARE(calls, 1);
    state = panel.stateJson();
    QVERIFY2(state.value(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("code de sortie 2")),
             qPrintable(state.value(QStringLiteral("lastError")).toString()));
    QVERIFY(state.value(QStringLiteral("lastError")).toString().contains(QStringLiteral("boom stderr")));
}

void TestPasserelle::hermesOneRunAtATimeAndPrefsNeverHoldTheSecret()
{
    PasserellePanel panel;
    panel.setProfilesForTest({QStringLiteral("alpha"), QStringLiteral("beta")});
    panel.setTransportChecked(QStringLiteral("hermes"));
    panel.setProfile(QStringLiteral("alpha"));

    int calls = 0;
    std::function<void(bool, int, const QByteArray&, const QByteArray&)> pending;
    panel.setHermesRunner([&](const QStringList&, const QByteArray&,
                              std::function<void(bool, int, const QByteArray&,
                                                 const QByteArray&)> done) {
        ++calls;
        pending = std::move(done);
        // deliberately NOT called yet: the run is in flight
    });
    panel.submitMessage(QStringLiteral("premier"));
    QCOMPARE(calls, 1);
    QJsonObject state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("running")).toBool(), true);
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("running"));
    QCOMPARE(state.value(QStringLiteral("sendEnabled")).toBool(), false);
    QVERIFY(state.value(QStringLiteral("statusText")).toString().startsWith(
        QStringLiteral("En cours")));
    QVERIFY(panel.currentStatusText().contains(QStringLiteral("En cours")));

    // A second message while the first is in flight is REFUSED silently: one run.
    panel.submitMessage(QStringLiteral("second"));
    QCOMPARE(calls, 1);
    QVERIFY(!panel.transcriptText().contains(QStringLiteral("Lex: second")));

    QVERIFY(pending != nullptr);
    pending(true, 0, QByteArray("fini"), QByteArray());
    state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("running")).toBool(), false);
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("ready"));
    QCOMPARE(state.value(QStringLiteral("sendEnabled")).toBool(), true);
    QCOMPARE(state.value(QStringLiteral("retryEnabled")).toBool(), true);
    QVERIFY(panel.transcriptText().contains(QStringLiteral("Agent: fini")));

    // Preferences: the endpoint + env-var NAME are persisted, the value NEVER is.
    qputenv("VIKICAD_TEST_SECRET", "s3cr3t-value-xyz");
    panel.setTransportChecked(QStringLiteral("endpoint"));
    panel.setBaseUrl(QStringLiteral("http://127.0.0.1:9999/v1"));
    panel.setModel(QStringLiteral("m1"));
    panel.setApiKeyEnv(QStringLiteral("VIKICAD_TEST_SECRET"));
    panel.setProfile(QStringLiteral("beta"));
    panel.setSessionName(QStringLiteral("sess-1"));
    const QString prefs = readFile(m_prefs);
    QVERIFY2(!prefs.isEmpty(), "prefs json must exist");
    QVERIFY(prefs.contains(QStringLiteral("endpoint")));
    QVERIFY(prefs.contains(QStringLiteral("http://127.0.0.1:9999/v1")));
    QVERIFY(prefs.contains(QStringLiteral("m1")));
    QVERIFY(prefs.contains(QStringLiteral("VIKICAD_TEST_SECRET")));
    QVERIFY(prefs.contains(QStringLiteral("beta")));
    QVERIFY(prefs.contains(QStringLiteral("sess-1")));
    QVERIFY2(!prefs.contains(QStringLiteral("s3cr3t-value-xyz")),
             "the API key VALUE must never be written to prefs");
    QCOMPARE(panel.stateJson().value(QStringLiteral("apiKeyPresent")).toBool(), true);

    qputenv("VIKICAD_TEST_UNSET_VAR", "");
    panel.setApiKeyEnv(QStringLiteral("VIKICAD_TEST_UNSET_VAR"));
    // An empty variable counts as absent for the key: the panel reports what
    // is set, and preflight will name the missing variable.
    panel.setApiKeyEnv(QStringLiteral("VIKICAD_TEST_NEVER_SET_VAR"));
    QCOMPARE(panel.stateJson().value(QStringLiteral("apiKeyPresent")).toBool(), false);
}

void TestPasserelle::newSessionStartsAFreshNamedThread()
{
    PasserellePanel panel;
    panel.setProfilesForTest({QStringLiteral("alpha")});
    panel.setProfile(QStringLiteral("alpha"));
    panel.setSessionName(QStringLiteral("vikicad-passerelle"));
    panel.setHermesRunner([](const QStringList&, const QByteArray&,
                             std::function<void(bool, int, const QByteArray&,
                                                const QByteArray&)> done) {
        done(true, 0, QByteArray("ok"), QByteArray());
    });
    panel.submitMessage(QStringLiteral("avant"));
    QVERIFY(panel.transcriptText().contains(QStringLiteral("Agent: ok")));

    panel.startNewSession();
    const QString first = panel.stateJson().value(QStringLiteral("session")).toString();
    QVERIFY(first != QStringLiteral("vikicad-passerelle"));
    QVERIFY2(first.startsWith(QStringLiteral("vikicad-passerelle-")), qPrintable(first));
    QVERIFY(panel.transcriptText().contains(QStringLiteral("nouvelle session")));
    QVERIFY(!panel.transcriptText().contains(QStringLiteral("Agent: ok")));
    QVERIFY(!panel.stateJson().value(QStringLiteral("transcript")).toArray().isEmpty());

    panel.startNewSession();
    const QString second = panel.stateJson().value(QStringLiteral("session")).toString();
    QVERIFY(second != first);
    QVERIFY(second.startsWith(QStringLiteral("vikicad-passerelle-")));
}

void TestPasserelle::endpointTransportRunsVikicadToolsThroughHostRpc()
{
    PasserellePanel panel;
    panel.setTransportChecked(QStringLiteral("endpoint"));
    panel.setBaseUrl(QStringLiteral("http://127.0.0.1:9/v1"));
    panel.setModel(QStringLiteral("modele-test"));
    qputenv("VIKICAD_TEST_ENDPOINT_KEY", "key-value-123");
    panel.setApiKeyEnv(QStringLiteral("VIKICAD_TEST_ENDPOINT_KEY"));
    panel.setJoinContext(true);

    int rpcExecCalls = 0;
    int rpcQueryCalls = 0;
    QStringList commands;
    PasserellePanel::Host host;
    host.contextText = [] { return QStringLiteral("## Contexte vikiCAD\nctx-endpoint"); };
    host.rpc = [&](const QString& method, const QJsonObject& params) {
        if (method == QLatin1String("exec")) {
            ++rpcExecCalls;
            commands << params.value(QStringLiteral("line")).toString();
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("entityCount"), 1},
                               {QStringLiteral("messages"),
                                QJsonArray{QStringLiteral("RECT ok")}}};
        }
        if (method == QLatin1String("query")) {
            ++rpcQueryCalls;
            return QJsonObject{{QStringLiteral("count"), 1},
                               {QStringLiteral("describe"),
                                QJsonObject{{QStringLiteral("mode"), QStringLiteral("drawing")}}}};
        }
        return QJsonObject{{QStringLiteral("error"), QStringLiteral("unexpected ") + method}};
    };
    panel.setHost(host);

    QList<QJsonObject> requests;
    QStringList urls;
    QStringList keys;
    int posterCalls = 0;
    panel.setHttpPoster([&](const QString& url, const QByteArray& body, const QString& key,
                            std::function<void(int, const QByteArray&, const QString&)> done) {
        ++posterCalls;
        urls << url;
        keys << key;
        requests << QJsonDocument::fromJson(body).object();
        if (posterCalls == 1) {
            QJsonArray calls;
            calls.append(toolCall(QStringLiteral("c1"), QStringLiteral("vikicad_exec"),
                                  QJsonObject{{QStringLiteral("command"),
                                               QStringLiteral("RECT 0,0 10,10")}}));
            calls.append(toolCall(QStringLiteral("c2"), QStringLiteral("vikicad_query"),
                                  QJsonObject{{QStringLiteral("kind"),
                                               QStringLiteral("describe")}}));
            done(200, QJsonDocument(assistantToolCalls(calls)).toJson(QJsonDocument::Compact),
                 QString());
        } else {
            done(200,
                 QJsonDocument(assistantText(QStringLiteral("Fait : rectangle tracé.")))
                     .toJson(QJsonDocument::Compact),
                 QString());
        }
    });

    panel.submitMessage(QStringLiteral("Trace un rectangle"));

    QCOMPARE(posterCalls, 2);
    QCOMPARE(urls.first(), QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    QCOMPARE(keys.first(), QStringLiteral("key-value-123"));
    QCOMPARE(rpcExecCalls, 1);
    QCOMPARE(commands, QStringList{QStringLiteral("RECT 0,0 10,10")});
    QCOMPARE(rpcQueryCalls, 1);

    // First request: system prompt, live context + message, and the 3 tools.
    const QJsonObject first = requests.at(0);
    QCOMPARE(first.value(QStringLiteral("model")).toString(), QStringLiteral("modele-test"));
    QStringList toolNames;
    const QJsonArray tools = first.value(QStringLiteral("tools")).toArray();
    QCOMPARE(tools.size(), 3);
    for (const QJsonValue& t : tools)
        toolNames << t.toObject().value(QStringLiteral("function")).toObject()
                         .value(QStringLiteral("name")).toString();
    QCOMPARE(toolNames, (QStringList{QStringLiteral("vikicad_exec"),
                                     QStringLiteral("vikicad_query"),
                                     QStringLiteral("github_issue_create")}));
    const QJsonArray msgs = first.value(QStringLiteral("messages")).toArray();
    QCOMPARE(msgs.at(0).toObject().value(QStringLiteral("role")).toString(),
             QStringLiteral("system"));
    const QString userContent =
        msgs.last().toObject().value(QStringLiteral("content")).toString();
    QVERIFY(userContent.contains(QStringLiteral("## Contexte vikiCAD")));
    QVERIFY(userContent.contains(QStringLiteral("## Message de Lex")));
    QVERIFY(userContent.contains(QStringLiteral("Trace un rectangle")));
    QVERIFY2(!QString::fromUtf8(QJsonDocument(first).toJson()).contains(
                 QStringLiteral("key-value-123")),
             "the API key value must never be part of the request body");

    // Second request: the assistant's tool_calls and the two tool results.
    const QJsonArray msgs2 = requests.at(1).value(QStringLiteral("messages")).toArray();
    bool sawExecResult = false;
    bool sawQueryResult = false;
    for (const QJsonValue& v : msgs2) {
        const QJsonObject m = v.toObject();
        if (m.value(QStringLiteral("role")).toString() != QLatin1String("tool"))
            continue;
        if (m.value(QStringLiteral("tool_call_id")).toString() == QLatin1String("c1")) {
            sawExecResult = m.value(QStringLiteral("content")).toString().contains(
                QStringLiteral("\"ok\":true"));
        }
        if (m.value(QStringLiteral("tool_call_id")).toString() == QLatin1String("c2")) {
            sawQueryResult = m.value(QStringLiteral("content")).toString().contains(
                QStringLiteral("drawing"));
        }
    }
    QVERIFY2(sawExecResult, qPrintable(QString::fromUtf8(QJsonDocument(msgs2).toJson())));
    QVERIFY2(sawQueryResult, qPrintable(QString::fromUtf8(QJsonDocument(msgs2).toJson())));

    const QString transcript = panel.transcriptText();
    QVERIFY(transcript.contains(QStringLiteral("[outil] vikicad_exec")));
    QVERIFY(transcript.contains(QStringLiteral("[outil] vikicad_query")));
    QVERIFY(transcript.contains(QStringLiteral("[résultat]")));
    QVERIFY(transcript.contains(QStringLiteral("Agent: Fait : rectangle tracé.")));

    const QJsonObject state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("ready"));
    QCOMPARE(state.value(QStringLiteral("toolCalls")).toInt(), 2);
    QCOMPARE(state.value(QStringLiteral("iterations")).toInt(), 2);
    QVERIFY(state.value(QStringLiteral("lastError")).toString().isEmpty());
}

void TestPasserelle::endpointToolLoopStopsAtEightIterations()
{
    PasserellePanel panel;
    panel.setTransportChecked(QStringLiteral("endpoint"));
    panel.setBaseUrl(QStringLiteral("http://127.0.0.1:9/v1"));
    panel.setModel(QStringLiteral("m"));
    panel.setApiKeyEnv(QString());
    PasserellePanel::Host host;
    host.contextText = [] { return QStringLiteral("## Contexte vikiCAD"); };
    host.rpc = [](const QString&, const QJsonObject&) {
        return QJsonObject{{QStringLiteral("ok"), true}};
    };
    panel.setHost(host);
    panel.setJoinContext(false);

    int posterCalls = 0;
    panel.setHttpPoster([&](const QString&, const QByteArray&, const QString&,
                            std::function<void(int, const QByteArray&, const QString&)> done) {
        ++posterCalls;
        QJsonArray calls;
        calls.append(toolCall(QStringLiteral("loop"), QStringLiteral("vikicad_query"),
                              QJsonObject{{QStringLiteral("kind"), QStringLiteral("digest")}}));
        done(200, QJsonDocument(assistantToolCalls(calls)).toJson(QJsonDocument::Compact),
             QString());
    });
    panel.submitMessage(QStringLiteral("boucle infinie"));
    QCOMPARE(posterCalls, 8);
    const QJsonObject state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
    QVERIFY2(state.value(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("8")),
             qPrintable(state.value(QStringLiteral("lastError")).toString()));
    QVERIFY(panel.transcriptText().contains(QStringLiteral("limite de 8 itérations")));
    QCOMPARE(state.value(QStringLiteral("toolCalls")).toInt(), 8);
}

void TestPasserelle::endpointNamesHttpNetworkAndMissingKeyFailures()
{
    PasserellePanel panel;
    panel.setTransportChecked(QStringLiteral("endpoint"));
    panel.setBaseUrl(QStringLiteral("http://127.0.0.1:9/v1"));
    panel.setModel(QStringLiteral("m"));
    PasserellePanel::Host host;
    host.contextText = [] { return QStringLiteral("## Contexte vikiCAD"); };
    host.rpc = [](const QString&, const QJsonObject&) { return QJsonObject{}; };
    panel.setHost(host);

    int posterCalls = 0;
    QString lastBody;
    panel.setHttpPoster([&](const QString&, const QByteArray& body, const QString&,
                            std::function<void(int, const QByteArray&, const QString&)> done) {
        ++posterCalls;
        lastBody = QString::fromUtf8(body);
        if (posterCalls == 1) {
            done(500, QByteArray("server exploded"), QString());
        } else if (posterCalls == 2) {
            done(0, QByteArray(), QStringLiteral("Connection refused"));
        } else {
            done(200,
                 QJsonDocument(assistantText(QStringLiteral("ok sans contexte")))
                     .toJson(QJsonDocument::Compact),
                 QString());
        }
    });

    // 1. missing env key: NO HTTP call at all, the variable is named.
    panel.setApiKeyEnv(QStringLiteral("VIKICAD_PASSERELLE_ABSENT_KEY"));
    QVERIFY(qEnvironmentVariableIsEmpty("VIKICAD_PASSERELLE_ABSENT_KEY"));
    panel.submitMessage(QStringLiteral("un"));
    QCOMPARE(posterCalls, 0);
    QJsonObject state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
    QVERIFY2(state.value(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("clé d'environnement absente: VIKICAD_PASSERELLE_ABSENT_KEY")),
             qPrintable(state.value(QStringLiteral("lastError")).toString()));
    QCOMPARE(state.value(QStringLiteral("retryEnabled")).toBool(), true);

    // 2. HTTP ≠ 200
    panel.setApiKeyEnv(QString());
    panel.submitMessage(QStringLiteral("deux"));
    QCOMPARE(posterCalls, 1);
    state = panel.stateJson();
    QVERIFY2(state.value(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("HTTP 500")),
             qPrintable(state.value(QStringLiteral("lastError")).toString()));
    QVERIFY(state.value(QStringLiteral("lastError")).toString().contains(
        QStringLiteral("server exploded")));

    // 3. endpoint unreachable
    panel.submitMessage(QStringLiteral("trois"));
    QCOMPARE(posterCalls, 2);
    state = panel.stateJson();
    QVERIFY2(state.value(QStringLiteral("lastError")).toString().contains(
                 QStringLiteral("endpoint injoignable")),
             qPrintable(state.value(QStringLiteral("lastError")).toString()));
    QVERIFY(state.value(QStringLiteral("lastError")).toString().contains(
        QStringLiteral("Connection refused")));

    // 4. `joindre le contexte` off: the user message carries no context block.
    panel.startNewSession(); // fresh endpoint history: only the system prompt
    panel.setJoinContext(false);
    panel.submitMessage(QStringLiteral("quatre"));
    QCOMPARE(posterCalls, 3);
    QVERIFY2(!lastBody.contains(QStringLiteral("## Contexte vikiCAD")), qPrintable(lastBody));
    QVERIFY(lastBody.contains(QStringLiteral("quatre")));
    QCOMPARE(panel.stateJson().value(QStringLiteral("lastContextBytes")).toInt(), 0);
    QCOMPARE(panel.stateJson().value(QStringLiteral("status")).toString(),
             QStringLiteral("ready"));
}

void TestPasserelle::githubIssueToolCreatesIssueAndDisplaysReloadedUrl()
{
    PasserellePanel panel;
    panel.setTransportChecked(QStringLiteral("endpoint"));
    panel.setBaseUrl(QStringLiteral("http://127.0.0.1:9/v1"));
    panel.setModel(QStringLiteral("m"));
    panel.setApiKeyEnv(QString());
    PasserellePanel::Host host;
    host.contextText = [] { return QStringLiteral("## Contexte vikiCAD"); };
    host.rpc = [](const QString&, const QJsonObject&) { return QJsonObject{}; };
    panel.setHost(host);
    panel.setJoinContext(false);

    QString gotTitle, gotBody;
    QStringList gotLabels;
    int issueCalls = 0;
    panel.setIssueRunner([&](const QString& title, const QString& body,
                             const QStringList& labels,
                             std::function<void(bool, const QString&, const QString&)> done) {
        ++issueCalls;
        gotTitle = title;
        gotBody = body;
        gotLabels = labels;
        done(true,
             QStringLiteral("https://github.com/Tcherditkothir/vikiCAD/issues/42"),
             QString());
    });

    int posterCalls = 0;
    panel.setHttpPoster([&](const QString&, const QByteArray&, const QString&,
                            std::function<void(int, const QByteArray&, const QString&)> done) {
        ++posterCalls;
        if (posterCalls == 1) {
            QJsonArray calls;
            calls.append(toolCall(
                QStringLiteral("issue1"), QStringLiteral("github_issue_create"),
                QJsonObject{{QStringLiteral("title"), QStringLiteral("Le dock ne se ferme pas")},
                            {QStringLiteral("body"),
                             QStringLiteral("Étapes de reproduction…")},
                            {QStringLiteral("labels"),
                             QJsonArray{QStringLiteral("bug"), QStringLiteral("gui")}}}));
            done(200, QJsonDocument(assistantToolCalls(calls)).toJson(QJsonDocument::Compact),
                 QString());
        } else {
            done(200,
                 QJsonDocument(assistantText(QStringLiteral("Issue ouverte.")))
                     .toJson(QJsonDocument::Compact),
                 QString());
        }
    });

    panel.submitMessage(QStringLiteral("Ouvre une issue sur ce bug"));
    QCOMPARE(issueCalls, 1);
    QCOMPARE(gotTitle, QStringLiteral("Le dock ne se ferme pas"));
    QCOMPARE(gotBody, QStringLiteral("Étapes de reproduction…"));
    QCOMPARE(gotLabels, (QStringList{QStringLiteral("bug"), QStringLiteral("gui")}));

    const QJsonObject state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("lastIssueUrl")).toString(),
             QStringLiteral("https://github.com/Tcherditkothir/vikiCAD/issues/42"));
    QCOMPARE(state.value(QStringLiteral("issueCount")).toInt(), 1);
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("ready"));
    QVERIFY(panel.transcriptText().contains(QStringLiteral("Agent: Issue ouverte.")));
    QVERIFY(panel.transcriptText().contains(
        QStringLiteral("[issue] https://github.com/Tcherditkothir/vikiCAD/issues/42")));
}

void TestPasserelle::githubIssueRefusalIsReportedWithoutStoppingTheRun()
{
    PasserellePanel panel;
    panel.setTransportChecked(QStringLiteral("endpoint"));
    panel.setBaseUrl(QStringLiteral("http://127.0.0.1:9/v1"));
    panel.setApiKeyEnv(QString());
    PasserellePanel::Host host;
    host.contextText = [] { return QStringLiteral("## Contexte vikiCAD"); };
    host.rpc = [](const QString&, const QJsonObject&) { return QJsonObject{}; };
    panel.setHost(host);
    panel.setJoinContext(false);

    panel.setIssueRunner([](const QString&, const QString&, const QStringList&,
                            std::function<void(bool, const QString&, const QString&)> done) {
        done(false, QString(), QStringLiteral("gh code de sortie 1: not authenticated"));
    });
    int posterCalls = 0;
    QString secondRequestToolResult;
    panel.setHttpPoster([&](const QString&, const QByteArray& body, const QString&,
                            std::function<void(int, const QByteArray&, const QString&)> done) {
        ++posterCalls;
        if (posterCalls == 1) {
            QJsonArray calls;
            calls.append(toolCall(QStringLiteral("issueKO"),
                                  QStringLiteral("github_issue_create"),
                                  QJsonObject{{QStringLiteral("title"),
                                               QStringLiteral("Titre")},
                                              {QStringLiteral("body"),
                                               QStringLiteral("Corps")}}));
            done(200, QJsonDocument(assistantToolCalls(calls)).toJson(QJsonDocument::Compact),
                 QString());
        } else {
            const QJsonArray msgs =
                QJsonDocument::fromJson(body).object().value(QStringLiteral("messages")).toArray();
            for (const QJsonValue& v : msgs) {
                const QJsonObject m = v.toObject();
                if (m.value(QStringLiteral("role")).toString() == QLatin1String("tool"))
                    secondRequestToolResult = m.value(QStringLiteral("content")).toString();
            }
            done(200,
                 QJsonDocument(assistantText(QStringLiteral("L'issue n'a pas pu être ouverte.")))
                     .toJson(QJsonDocument::Compact),
                 QString());
        }
    });

    panel.submitMessage(QStringLiteral("Ouvre une issue"));
    QCOMPARE(posterCalls, 2);
    QVERIFY2(secondRequestToolResult.contains(QStringLiteral("not authenticated")),
             qPrintable(secondRequestToolResult));
    const QJsonObject state = panel.stateJson();
    QCOMPARE(state.value(QStringLiteral("status")).toString(), QStringLiteral("ready"));
    QVERIFY(state.value(QStringLiteral("lastIssueUrl")).toString().isEmpty());
    QCOMPARE(state.value(QStringLiteral("issueCount")).toInt(), 0);
    QVERIFY(panel.transcriptText().contains(QStringLiteral("[issue refusée]")));
    QVERIFY(panel.transcriptText().contains(QStringLiteral("Agent: L'issue n'a pas pu être ouverte.")));
}

void TestPasserelle::ghIssueArgsAreAListNeverAShellString()
{
    const QString title = QStringLiteral("Titre \"x\" $(id) `uname`");
    const QString body = QStringLiteral("Corps ; rm -rf / && echo pwned");
    const QStringList labels{QStringLiteral("bug"), QStringLiteral(" gui ")};
    const QStringList args = passerelleGhIssueArgs(title, body, labels);
    const QStringList expected{
        QStringLiteral("issue"), QStringLiteral("create"),
        QStringLiteral("--repo"), QStringLiteral("Tcherditkothir/vikiCAD"),
        QStringLiteral("--title"), title,
        QStringLiteral("--body"), body,
        QStringLiteral("--label"), QStringLiteral("bug"),
        QStringLiteral("--label"), QStringLiteral("gui")};
    QCOMPARE(args, expected);
    QCOMPARE(passerelleIssueRepo(), QStringLiteral("Tcherditkothir/vikiCAD"));
    QVERIFY(passerelleIsIssueUrl(
        QStringLiteral("https://github.com/Tcherditkothir/vikiCAD/issues/42")));
    QVERIFY(!passerelleIsIssueUrl(
        QStringLiteral("https://github.com/autre/depot/issues/42")));
    QVERIFY(!passerelleIsIssueUrl(QStringLiteral("https://github.com/Tcherditkothir/vikiCAD/issues/")));
}

void TestPasserelle::ipcVerbDrivesDockAndQueryUiPublishesIt()
{
    resetPrefs();
    MainWindow window;
    window.show();

    QVERIFY(exec(QStringLiteral("RECT 0,0 20,10")).value(QStringLiteral("ok")).toBool());
    QCOMPARE(entities().size(), 1);

    const QJsonObject ctx = passerelle({{QStringLiteral("show"), true},
                                        {QStringLiteral("context"), true},
                                        {QStringLiteral("transport"),
                                         QStringLiteral("hermes")}});
    QVERIFY2(ctx.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(ctx).toJson())));
    const QString context = ctx.value(QStringLiteral("context")).toString();
    QVERIFY2(context.contains(QStringLiteral("## Contexte vikiCAD")), qPrintable(context));
    QVERIFY(context.contains(QStringLiteral("onglets:")));
    QVERIFY(context.contains(QStringLiteral("document actif:")));
    QVERIFY(context.contains(QStringLiteral("digest=")));
    QVERIFY(context.contains(QStringLiteral("entités=1")));
    QVERIFY(context.contains(QStringLiteral("mode:")));
    QVERIFY(context.contains(QStringLiteral("vue: 2D")));
    QVERIFY(context.contains(QStringLiteral("sélection: 0 id(s)")));
    QVERIFY(context.contains(QStringLiteral("journal (dernières")));
    QVERIFY2(context.contains(QStringLiteral("IPC: listening")), qPrintable(context));
    const QString sock = RpcServer::socketName();
    QVERIFY2(context.contains(QStringLiteral("VIKICAD_SOCKET=%1").arg(sock)),
             qPrintable(context));
    QVERIFY(context.contains(QStringLiteral("vikicad-cli")));
    QVERIFY(context.contains(QStringLiteral("Tcherditkothir/vikiCAD")));
    QVERIFY(context.contains(QStringLiteral("issues GitHub")));

    // `query ui` publishes the panel's own state, and the dock is a tab of the
    // single right-side strip (the gui-smoke subset invariant).
    QJsonObject u = ui();
    QJsonObject pstate = u.value(QStringLiteral("passerelle")).toObject();
    QCOMPARE(pstate.value(QStringLiteral("transport")).toString(), QStringLiteral("hermes"));
    QCOMPARE(pstate.value(QStringLiteral("joinContext")).toBool(), true);
    QCOMPARE(pstate.value(QStringLiteral("status")).toString(), QStringLiteral("ready"));
    QVERIFY(pstate.value(QStringLiteral("contextPreviewBytes")).toInt() > 0);
    QStringList docks;
    for (const QJsonValue& v : u.value(QStringLiteral("tabbedDocks")).toArray())
        docks << v.toString();
    QVERIFY2(docks.contains(QStringLiteral("Passerelle")), qPrintable(docks.join(',')));

    // Selection reaches the context block.
    QVERIFY(exec(QStringLiteral("SELECT 1")).value(QStringLiteral("ok")).toBool());
    const QJsonObject ctx2 = passerelle({{QStringLiteral("context"), true}});
    QVERIFY2(ctx2.value(QStringLiteral("context")).toString().contains(
                 QStringLiteral("sélection: 1 id(s)")),
             qPrintable(ctx2.value(QStringLiteral("context")).toString()));

    // Fake hermes backend over IPC: send builds the LIVE context at send time.
    QJsonObject r = passerelle({{QStringLiteral("fake"), true},
                                {QStringLiteral("profile"),
                                 QStringLiteral("bigb-dessinateur-trafic")},
                                {QStringLiteral("send"),
                                 QStringLiteral("Combien d'entités ?")}});
    pstate = r.value(QStringLiteral("passerelle")).toObject();
    QString transcript = transcriptOf(pstate);
    QVERIFY2(transcript.contains(QStringLiteral("Lex: Combien d'entités ?")),
             qPrintable(transcript));
    QVERIFY2(transcript.contains(QStringLiteral("Agent: [fake hermes]")),
             qPrintable(transcript));
    QVERIFY2(transcript.contains(QStringLiteral("contexte=oui")), qPrintable(transcript));
    QCOMPARE(pstate.value(QStringLiteral("running")).toBool(), false);
    QCOMPARE(pstate.value(QStringLiteral("status")).toString(), QStringLiteral("ready"));

    // Live context: add an entity AFTER the preview, then send — the context the
    // backend received was rebuilt at send time (entités=2).
    QVERIFY(exec(QStringLiteral("CIRCLE 50,50 5")).value(QStringLiteral("ok")).toBool());
    r = passerelle({{QStringLiteral("send"), QStringLiteral("Encore ?")}});
    pstate = r.value(QStringLiteral("passerelle")).toObject();
    QVERIFY2(pstate.value(QStringLiteral("contextPreview")).toString().contains(
                 QStringLiteral("entités=2")),
             qPrintable(pstate.value(QStringLiteral("contextPreview")).toString()));
    QVERIFY(pstate.value(QStringLiteral("lastContextBytes")).toInt() > 0);

    // Endpoint transport over IPC with the fake backend.
    r = passerelle({{QStringLiteral("transport"), QStringLiteral("endpoint")},
                    {QStringLiteral("baseUrl"), QStringLiteral("http://127.0.0.1:9/v1")},
                    {QStringLiteral("model"), QStringLiteral("m")},
                    {QStringLiteral("apiKeyEnv"), QString()},
                    {QStringLiteral("send"), QStringLiteral("Salut endpoint")}});
    pstate = r.value(QStringLiteral("passerelle")).toObject();
    transcript = transcriptOf(pstate);
    QVERIFY2(transcript.contains(QStringLiteral("Agent: [fake endpoint]")),
             qPrintable(transcript));
    QVERIFY2(transcript.contains(QStringLiteral("contexte=oui")), qPrintable(transcript));
    QCOMPARE(pstate.value(QStringLiteral("transport")).toString(), QStringLiteral("endpoint"));
    QCOMPARE(pstate.value(QStringLiteral("status")).toString(), QStringLiteral("ready"));

    // Context toggle off reaches the backend as "contexte=non".
    passerelle({{QStringLiteral("transport"), QStringLiteral("hermes")},
                {QStringLiteral("joinContext"), false}});
    r = passerelle({{QStringLiteral("send"), QStringLiteral("Sans contexte")}});
    pstate = r.value(QStringLiteral("passerelle")).toObject();
    transcript = transcriptOf(pstate);
    QVERIFY2(transcript.contains(QStringLiteral("contexte=non")), qPrintable(transcript));

    // Invalid transport is a named error, not a silent fallback.
    const QJsonObject bad = rpcResult(QStringLiteral("passerelle"),
                                      {{QStringLiteral("transport"),
                                        QStringLiteral("bogus")}});
    QVERIFY2(bad.value(QStringLiteral("rpcError")).toObject()
                     .value(QStringLiteral("message")).toString()
                     .contains(QStringLiteral("hermes or endpoint")),
             qPrintable(QString::fromUtf8(QJsonDocument(bad).toJson())));

    // New session button twin.
    r = passerelle({{QStringLiteral("newSession"), true}});
    pstate = r.value(QStringLiteral("passerelle")).toObject();
    QVERIFY2(pstate.value(QStringLiteral("session")).toString().startsWith(
                 QStringLiteral("vikicad-passerelle-")),
             qPrintable(pstate.value(QStringLiteral("session")).toString()));
    transcript = transcriptOf(pstate);
    QVERIFY(transcript.contains(QStringLiteral("nouvelle session")));

    // Capture the dock to a PNG with the context displayed.
    const QString png = m_dir.filePath(QStringLiteral("passerelle-dock.png"));
    QFile::remove(png);
    const QJsonObject cap = passerelle({{QStringLiteral("context"), true},
                                        {QStringLiteral("capture"), png}});
    QVERIFY2(cap.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(cap).toJson())));
    QVERIFY(QFileInfo(png).size() > 5000);
    QFile pf(png);
    QVERIFY(pf.open(QIODevice::ReadOnly));
    QCOMPARE(pf.read(8), QByteArray("\x89PNG\r\n\x1a\n", 8));
}

void TestPasserelle::mainWindowPanelToolCallGoesThroughTheOneCommandProcessorAndUndoes()
{
    resetPrefs();
    MainWindow window;
    window.show();
    PasserellePanel* panel = window.findChild<PasserellePanel*>();
    QVERIFY(panel != nullptr);

    panel->setTransportChecked(QStringLiteral("endpoint"));
    panel->setBaseUrl(QStringLiteral("http://127.0.0.1:9/v1"));
    panel->setModel(QStringLiteral("m"));
    panel->setApiKeyEnv(QString());
    panel->setJoinContext(false);

    // The host rpc goes over the REAL socket to handleRpc(): the same
    // CommandProcessor the command bar and `connect exec` use.
    panel->setHost(PasserellePanel::Host{
        [] { return QStringLiteral("## Contexte vikiCAD"); },
        [this](const QString& method, const QJsonObject& params) {
            const QJsonObject full = rpc(method, params);
            if (full.contains(QStringLiteral("error")))
                return QJsonObject{{QStringLiteral("error"),
                                    full.value(QStringLiteral("error")).toObject()
                                        .value(QStringLiteral("message")).toString()}};
            return full.value(QStringLiteral("result")).toObject();
        },
    });

    const int before = entities().size();
    int posterCalls = 0;
    QString toolResult;
    panel->setHttpPoster([&](const QString&, const QByteArray& body, const QString&,
                             std::function<void(int, const QByteArray&, const QString&)> done) {
        ++posterCalls;
        if (posterCalls == 1) {
            QJsonArray calls;
            calls.append(toolCall(QStringLiteral("t1"), QStringLiteral("vikicad_exec"),
                                  QJsonObject{{QStringLiteral("command"),
                                               QStringLiteral("RECT 0,0 30,20")}}));
            done(200, QJsonDocument(assistantToolCalls(calls)).toJson(QJsonDocument::Compact),
                 QString());
        } else {
            const QJsonArray msgs =
                QJsonDocument::fromJson(body).object().value(QStringLiteral("messages")).toArray();
            for (const QJsonValue& v : msgs) {
                const QJsonObject m = v.toObject();
                if (m.value(QStringLiteral("role")).toString() == QLatin1String("tool"))
                    toolResult = m.value(QStringLiteral("content")).toString();
            }
            done(200,
                 QJsonDocument(assistantText(QStringLiteral("Rectangle tracé.")))
                     .toJson(QJsonDocument::Compact),
                 QString());
        }
    });

    panel->submitMessage(QStringLiteral("Trace un rectangle 30x20"));
    QCOMPARE(posterCalls, 2);
    QCOMPARE(entities().size(), before + 1);
    QVERIFY2(toolResult.contains(QStringLiteral("\"ok\":true")), qPrintable(toolResult));
    QVERIFY(panel->transcriptText().contains(QStringLiteral("Agent: Rectangle tracé.")));

    // The command landed in the command-bar journal...
    QStringList log;
    for (const QJsonValue& v : ui().value(QStringLiteral("log")).toArray())
        log << v.toString();
    QVERIFY2(log.join(QLatin1Char('\n')).contains(QStringLiteral("RECT 0,0 30,20")),
             qPrintable(log.join('\n')));

    // ...and ONE Ctrl+Z (UNDO) takes it away: it went through the one journal.
    QVERIFY(exec(QStringLiteral("UNDO")).value(QStringLiteral("ok")).toBool());
    QCOMPARE(entities().size(), before);
}

// PASSERELLE-UX (t_7076f11d) — Lex: « je ne vois rien de différent en ouvrant
// vikicad ». The agent dock was the 9th tab of the 505 px right strip, elided
// to « Pa… », reachable only through View ▸ Passerelle (no chord) or the IPC
// verb. This case is the fresh-window proof: the dock starts CLOSED, `query ui`
// says so, and EACH one-action path brings it to the front WITHOUT any prior
// `passerelle show`:
//   (a) the status-bar « Passerelle » button (full label, never elided) — clicked;
//   (b) View ▸ Passerelle carrying Ctrl+Shift+P read from the keymap table —
//       pressed for real on the window;
//   (c) the PASSERELLE command through the ONE CommandProcessor — `exec`.
// Properties stays the front tab until one of those actions runs.
void TestPasserelle::freshWindowPasserelleIsOneActionAway()
{
    resetPrefs();
    MainWindow window;
    window.show();
    QCoreApplication::processEvents();

    auto* dock = window.findChild<QDockWidget*>(QStringLiteral("passerelleDock"));
    QVERIFY(dock != nullptr);
    auto* button = window.findChild<QToolButton*>(QStringLiteral("passerelleButton"));
    QVERIFY(button != nullptr);
    // What the user SEES is the dock strip's current tab (a tabified
    // QDockWidget keeps isVisible() true behind another tab on Qt 6.10).
    auto shown = [this] {
        return ui().value(QStringLiteral("passerelle")).toObject()
            .value(QStringLiteral("visible")).toBool();
    };
    auto frontTab = [&window] {
        for (const QTabBar* bar : window.findChildren<QTabBar*>())
            for (int i = 0; i < bar->count(); ++i)
                if (bar->tabText(i) == QLatin1String("Passerelle"))
                    return bar->tabText(bar->currentIndex());
        return QString();
    };

    // (a) fresh window: Properties is in front, the dock is NOT shown, and
    // `query ui` publishes both the state and the visible action.
    QCOMPARE(frontTab(), QStringLiteral("Properties"));
    QCOMPARE(shown(), false);
    QJsonObject pstate = ui().value(QStringLiteral("passerelle")).toObject();
    const QJsonObject action = pstate.value(QStringLiteral("action")).toObject();
    QCOMPARE(action.value(QStringLiteral("label")).toString(),
             QStringLiteral("Passerelle"));
    QCOMPARE(action.value(QStringLiteral("visible")).toBool(), true);
    QCOMPARE(button->text(), QStringLiteral("Passerelle"));
    QVERIFY(button->isVisible());
    // The label is NOT truncated: the button asks for at least its full text.
    QVERIFY(button->sizeHint().width() >=
            button->fontMetrics().horizontalAdvance(button->text()));

    // The View menu entry is « Passerelle » and carries the table's chord.
    QAction* viewToggle = nullptr;
    for (QAction* top : window.menuBar()->actions()) {
        QMenu* menu = top->menu();
        if (!menu || menu->title() != QLatin1String("&View"))
            continue;
        for (QAction* a : menu->actions())
            if (a->text() == QLatin1String("&Passerelle"))
                viewToggle = a;
    }
    QVERIFY(viewToggle != nullptr);
    QCOMPARE(viewToggle->shortcut().toString(QKeySequence::PortableText),
             QStringLiteral("Ctrl+Shift+P"));
    const KeyBinding* kb = Keymap::active().find(QStringLiteral("view.passerelle"));
    QVERIFY(kb != nullptr);
    QCOMPARE(kb->chord, QStringLiteral("Ctrl+Shift+P"));
    QCOMPARE(kb->installedBy, QStringLiteral("mainwindow"));

    // (b) ONE click on the status-bar button shows + raises the dock.
    button->click();
    QCoreApplication::processEvents();
    QCOMPARE(frontTab(), QStringLiteral("Passerelle"));
    QCOMPARE(shown(), true);

    // Back to the fresh state: the next action must work from closed too.
    dock->hide();
    QCoreApplication::processEvents();
    QCOMPARE(shown(), false);

    // (c) the PASSERELLE command through the shared processor.
    const QJsonObject r = exec(QStringLiteral("PASSERELLE"));
    QStringList msgs;
    for (const QJsonValue& v : r.value(QStringLiteral("messages")).toArray())
        msgs << v.toString();
    QVERIFY2(r.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(r).toJson())));
    QVERIFY2(msgs.join(QLatin1Char('\n')).contains(QStringLiteral("Passerelle dock raised")),
             qPrintable(msgs.join('|')));
    QCoreApplication::processEvents();
    QCOMPARE(frontTab(), QStringLiteral("Passerelle"));
    QCOMPARE(shown(), true);

    // (d) the chord, really pressed on the window (offscreen QPA delivers it
    // like a user press; the View action owns it with ApplicationShortcut).
    dock->hide();
    QCoreApplication::processEvents();
    QCOMPARE(shown(), false);
    window.activateWindow();
    QCoreApplication::processEvents();
    QTest::keyClick(&window, Qt::Key_P, Qt::ControlModifier | Qt::ShiftModifier);
    QCoreApplication::processEvents();
    QCOMPARE(frontTab(), QStringLiteral("Passerelle"));
    QCOMPARE(shown(), true);
}

QTEST_MAIN(TestPasserelle)
#include "test_passerelle.moc"
