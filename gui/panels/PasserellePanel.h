#pragma once

#include <functional>

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QNetworkAccessManager;
class QPlainTextEdit;
class QProcess;
class QPushButton;
class QTimer;

namespace viki {

// PASSERELLE (card t_45cbcfde) — the « Passerelle » dock: a session with the
// dessinateur agent from INSIDE vikiCAD. Lex's ruling (2026-12-17) is option C:
// BOTH transports live in one panel, selected by a combo box.
//
//   1. « Profil Hermes »  — each message runs
//      `hermes -p <profil> chat --continue <session> --create-if-missing
//       --query-file - --oneshot -Q --format text`
//      with the prompt on stdin (never shell-interpreted). The agent keeps its
//      memory and skills, and drives this very window through `vikicad-cli
//      connect ...` using the socket name carried by the context block. A
//      single run at a time: Envoyer is disabled while one message is in flight.
//
//   2. « Endpoint OpenAI-compatible » — POST <baseUrl>/chat/completions with
//      vikiCAD's own native tools (vikicad_exec, vikicad_query,
//      github_issue_create), max 8 iterations per message. The API key is read
//      from the environment variable NAMED by `apiKeyEnv`; its value is never
//      written to prefs, the transcript, or a log.
//
// Both transports prefix the LIVE context block (built at send time by the
// window, never a stale copy) and both name their offline failure in the
// status label without a modal and without blocking the GUI thread.
//
// The panel is a widget with INJECTABLE runners: the test suite drives it with
// fake hermes/http/gh backends — no network, no real `gh`, no child process.

QString passerelleIssueRepo(); // "Tcherditkothir/vikiCAD"
QStringList passerelleGhIssueArgs(const QString& title, const QString& body,
                                  const QStringList& labels);
// True when `url` is an issue URL of passerelleIssueRepo().
bool passerelleIsIssueUrl(const QString& url);

class PasserellePanel : public QWidget {
    Q_OBJECT
public:
    // What the panel asks the LIVE window for. `rpc` is the ONE MainWindow RPC
    // surface (handleRpc): vikicad_exec goes through the same CommandProcessor
    // the command bar uses (one transaction, one Ctrl+Z) and vikicad_query uses
    // the same query verbs an agent uses over the socket.
    struct Host {
        std::function<QString()> contextText;
        std::function<QJsonObject(const QString&, const QJsonObject&)> rpc;
    };

    using HermesRunner = std::function<void(
        const QStringList& args, const QByteArray& stdinData,
        std::function<void(bool ok, int exitCode, const QByteArray& out,
                           const QByteArray& err)> done)>;
    using HttpPoster = std::function<void(
        const QString& url, const QByteArray& requestBody, const QString& apiKey,
        std::function<void(int httpStatus, const QByteArray& responseBody,
                           const QString& error)> done)>;
    using IssueRunner = std::function<void(
        const QString& title, const QString& body, const QStringList& labels,
        std::function<void(bool ok, const QString& url, const QString& error)> done)>;

    explicit PasserellePanel(QWidget* parent = nullptr);
    ~PasserellePanel() override;

    void setHost(Host host);

    // Path of the preferences file: ~/.config/VikiCAD/passerelle.json, or the
    // VIKICAD_PASSERELLE_PREFS override (tests + gui-smoke use their own file so
    // a harness never rewrites the user's preferences). No secret ever lands here.
    static QString prefsPath();

    // The SAME slots the widgets drive (the IPC verb calls these, never a second
    // implementation of the gesture).
    bool setTransportChecked(const QString& transport); // "hermes" | "endpoint"
    void setProfile(const QString& profile);
    void setSessionName(const QString& session);
    void setBaseUrl(const QString& baseUrl);
    void setModel(const QString& model);
    void setApiKeyEnv(const QString& envName);
    void setJoinContext(bool join);
    void startNewSession();
    void refreshContextPreview();
    void submitMessage(const QString& text);
    void resendLastMessage();

    // Harness: an in-process echo backend — no hermes process, no HTTP, no gh.
    // Used by `connect passerelle ... fake` and by gui-smoke.
    void useFakeBackend();

    // Test seams.
    void setProfilesForTest(const QStringList& profiles);
    void setHermesRunner(HermesRunner runner);
    void setHttpPoster(HttpPoster poster);
    void setIssueRunner(IssueRunner runner);
    void setHermesProgram(const QString& program); // override the resolved binary
    void setProcessTimeoutMs(int ms);
    void loadPrefs();
    bool savePrefs() const;

    QJsonObject stateJson() const;
    QString transcriptText() const;
    QString contextPreviewText() const;
    QString currentStatusText() const;

signals:
    void stateChanged();
    void feedback(const QString& line);

private:
    enum class Transport { Hermes, Endpoint };

    void onSendClicked();
    void applyTransportToWidgets();
    void updateContextLabel();
    void updateStatusLabel();
    void setRunning(bool running);
    void setStatus(const QString& kind, const QString& text);
    void appendTranscript(const QString& line);
    void finishWithReply(const QString& text);
    void failRun(const QString& reason);
    void finishRun();
    QString transportSummary() const;
    void sendViaHermes(const QString& userText, const QString& context);
    void onHermesFinished(bool ok, int exitCode, const QByteArray& out,
                          const QByteArray& err);
    void sendViaEndpoint(const QString& userText, const QString& context);
    void postEndpointChat();
    void onEndpointReply(int status, const QByteArray& body, const QString& error);
    void handleEndpointResponse(const QJsonObject& response);
    void runToolCalls(const QJsonArray& calls);
    void runNextToolCall();
    void finishToolCall(const QString& id, const QString& name, const QString& content);
    void createIssueViaRunner(const QString& title, const QString& body,
                              const QStringList& labels,
                              std::function<void(bool, const QString&, const QString&)> done);
    void loadProfiles();
    void seedProfileCombo();

    Host m_host;
    Transport m_transport = Transport::Hermes;
    QString m_profile;
    QString m_session;
    QString m_baseUrl;
    QString m_model;
    QString m_apiKeyEnv;
    bool m_joinContext = true;
    bool m_updating = false;

    QStringList m_profiles;
    QString m_hermesProgramOverride;
    int m_timeoutMs = 300000;
    HermesRunner m_hermesRunner;
    HttpPoster m_httpPoster;
    IssueRunner m_issueRunner;
    QNetworkAccessManager* m_nam = nullptr;
    QProcess* m_proc = nullptr;
    QTimer* m_timeoutTimer = nullptr;
    QTimer* m_elapsedTick = nullptr;

    bool m_running = false;
    bool m_fakeBackend = false;
    QStringList m_lines; // transcript, one entry per line (mirrored in m_transcript)
    QString m_status = QStringLiteral("ready"); // ready | error (running is m_running)
    QString m_lastError;
    QString m_lastUserMessage;
    QString m_lastContext;
    int m_lastContextBytes = 0;
    QString m_contextPreview;
    QString m_lastIssueUrl;
    int m_issueCount = 0;
    int m_toolCalls = 0;
    int m_iterations = 0;
    qint64 m_lastElapsedMs = 0;
    QElapsedTimer m_elapsed;

    QJsonArray m_history;           // endpoint chat history (system at index 0)
    QJsonArray m_pendingToolCalls;  // assistant tool_calls being executed
    int m_toolIndex = 0;

    // Widgets.
    QComboBox* m_transportBox = nullptr;
    QWidget* m_hermesPage = nullptr;
    QWidget* m_endpointPage = nullptr;
    QComboBox* m_profileBox = nullptr;
    QLineEdit* m_baseUrlEdit = nullptr;
    QLineEdit* m_modelEdit = nullptr;
    QLineEdit* m_apiKeyEnvEdit = nullptr;
    QCheckBox* m_joinContextBox = nullptr;
    QPushButton* m_newSessionBtn = nullptr;
    QPushButton* m_retryBtn = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_contextLabel = nullptr;
    QPlainTextEdit* m_transcript = nullptr;
    QPlainTextEdit* m_contextView = nullptr;
    QLineEdit* m_input = nullptr;
    QPushButton* m_sendBtn = nullptr;
};

} // namespace viki
