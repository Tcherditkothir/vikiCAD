#include "PasserellePanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace viki {
namespace {

constexpr int kMaxToolIterations = 8;
constexpr int kTranscriptSnippet = 400;

QString snippet(const QString& text, int maxLen)
{
    const QString oneLine = text.simplified();
    return oneLine.size() <= maxLen ? oneLine
                                    : oneLine.left(maxLen) + QStringLiteral("…");
}

QString resolveHermesProgram()
{
    const QString found = QStandardPaths::findExecutable(QStringLiteral("hermes"));
    if (!found.isEmpty())
        return found;
    const QString fallback = QDir::homePath() + QStringLiteral("/.local/bin/hermes");
    const QFileInfo fi(fallback);
    if (fi.exists() && fi.isExecutable())
        return fallback;
    return QString();
}

QString endpointSystemPrompt()
{
    return QStringLiteral(
        "Tu es l'agent dessinateur de vikiCAD. Tu travailles avec Lex dans la fenêtre "
        "vikiCAD ouverte. Outils disponibles : vikicad_exec (ligne de commande passée au "
        "CommandProcessor — une transaction, annulable par Ctrl+Z), vikicad_query (kind: "
        "describe, ui, bounds, entities, layers, digest…), github_issue_create (titre, "
        "corps, labels optionnels — dépôt Tcherditkothir/vikiCAD). Réponds en français, "
        "concisément. N'écris jamais de secret (clé, jeton, mot de passe) dans une issue.");
}

QJsonArray passerelleToolDefs()
{
    const auto fn = [](const QString& name, const QString& desc, const QJsonObject& props,
                       const QStringList& required) {
        QJsonObject params{{QStringLiteral("type"), QStringLiteral("object")},
                           {QStringLiteral("properties"), props}};
        if (!required.isEmpty())
            params[QStringLiteral("required")] = QJsonArray::fromStringList(required);
        return QJsonObject{
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"),
             QJsonObject{{QStringLiteral("name"), name},
                         {QStringLiteral("description"), desc},
                         {QStringLiteral("parameters"), params}}},
        };
    };
    QJsonArray tools;
    tools.append(fn(
        QStringLiteral("vikicad_exec"),
        QStringLiteral("Exécute une commande vikiCAD dans la fenêtre ouverte (même "
                       "CommandProcessor que la barre de commandes : une transaction, "
                       "un Ctrl+Z l'annule). Ex. RECT 0,0 40,30 · DESCRIBE · UNDO."),
        QJsonObject{{QStringLiteral("command"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                 {QStringLiteral("description"),
                                  QStringLiteral("Ligne de commande vikiCAD")}}}},
        {QStringLiteral("command")}));
    tools.append(fn(
        QStringLiteral("vikicad_query"),
        QStringLiteral("Lit l'état du document ouvert : kind = describe, ui, bounds, "
                       "entities, layers, notes, blocks, layouts, digest, pick (avec x,y)."),
        QJsonObject{{QStringLiteral("kind"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                    {QStringLiteral("x"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                    {QStringLiteral("y"),
                     QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}}},
        {QStringLiteral("kind")}));
    tools.append(fn(
        QStringLiteral("github_issue_create"),
        QStringLiteral("Ouvre une issue sur Tcherditkothir/vikiCAD (titre + corps ; "
                       "labels optionnels). Jamais de secret dans le corps."),
        QJsonObject{
            {QStringLiteral("title"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
            {QStringLiteral("body"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
            {QStringLiteral("labels"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                         {QStringLiteral("items"),
                          QJsonObject{{QStringLiteral("type"),
                                       QStringLiteral("string")}}}}}},
        {QStringLiteral("title"), QStringLiteral("body")}));
    return tools;
}

} // namespace

QString passerelleIssueRepo()
{
    return QStringLiteral("Tcherditkothir/vikiCAD");
}

QStringList passerelleGhIssueArgs(const QString& title, const QString& body,
                                  const QStringList& labels)
{
    // Arguments passed as a LIST to QProcess::start(program, args): never a
    // shell string, so a title with quotes/backticks/$(...) is data, not code.
    QStringList args{QStringLiteral("issue"), QStringLiteral("create"),
                     QStringLiteral("--repo"), passerelleIssueRepo(),
                     QStringLiteral("--title"), title,
                     QStringLiteral("--body"), body};
    for (const QString& label : labels) {
        const QString l = label.trimmed();
        if (!l.isEmpty())
            args << QStringLiteral("--label") << l;
    }
    return args;
}

bool passerelleIsIssueUrl(const QString& url)
{
    const QString prefix =
        QStringLiteral("https://github.com/") + passerelleIssueRepo() +
        QStringLiteral("/issues/");
    return url.startsWith(prefix) && url.size() > prefix.size();
}

PasserellePanel::PasserellePanel(QWidget* parent)
    : QWidget(parent)
{
    m_nam = new QNetworkAccessManager(this);
    m_timeoutTimer = new QTimer(this);
    m_timeoutTimer->setSingleShot(true);
    m_elapsedTick = new QTimer(this);
    m_elapsedTick->setInterval(200);

    // ---- settings: transport selector, then the transport's own fields.
    m_transportBox = new QComboBox(this);
    m_transportBox->setObjectName(QStringLiteral("passerelleTransport"));
    m_transportBox->addItem(QStringLiteral("Profil Hermes"), QStringLiteral("hermes"));
    m_transportBox->addItem(QStringLiteral("Endpoint OpenAI-compatible"),
                            QStringLiteral("endpoint"));

    m_hermesPage = new QWidget(this);
    auto* hermesLayout = new QHBoxLayout(m_hermesPage);
    hermesLayout->setContentsMargins(0, 0, 0, 0);
    hermesLayout->addWidget(new QLabel(QStringLiteral("Profil"), m_hermesPage));
    m_profileBox = new QComboBox(m_hermesPage);
    m_profileBox->setObjectName(QStringLiteral("passerelleProfile"));
    m_profileBox->setEditable(true);
    m_profileBox->setInsertPolicy(QComboBox::NoInsert);
    hermesLayout->addWidget(m_profileBox, 1);

    m_endpointPage = new QWidget(this);
    auto* endpointForm = new QFormLayout(m_endpointPage);
    endpointForm->setContentsMargins(0, 0, 0, 0);
    endpointForm->setSpacing(3);
    m_baseUrlEdit = new QLineEdit(m_endpointPage);
    m_baseUrlEdit->setObjectName(QStringLiteral("passerelleBaseUrl"));
    m_baseUrlEdit->setPlaceholderText(QStringLiteral("http://127.0.0.1:8080/v1"));
    m_modelEdit = new QLineEdit(m_endpointPage);
    m_modelEdit->setObjectName(QStringLiteral("passerelleModel"));
    m_modelEdit->setPlaceholderText(QStringLiteral("nom du modèle"));
    m_apiKeyEnvEdit = new QLineEdit(m_endpointPage);
    m_apiKeyEnvEdit->setObjectName(QStringLiteral("passerelleApiKeyEnv"));
    m_apiKeyEnvEdit->setPlaceholderText(QStringLiteral("ex. OPENAI_API_KEY (vide = sans clé)"));
    m_apiKeyEnvEdit->setToolTip(
        QStringLiteral("NOM de la variable d'environnement qui porte la clé — la valeur "
                       "n'est jamais écrite dans les préférences ni dans le transcript."));
    endpointForm->addRow(QStringLiteral("Base URL"), m_baseUrlEdit);
    endpointForm->addRow(QStringLiteral("Modèle"), m_modelEdit);
    endpointForm->addRow(QStringLiteral("Variable clé"), m_apiKeyEnvEdit);

    auto* topRow = new QHBoxLayout;
    topRow->addWidget(new QLabel(QStringLiteral("Transport"), this));
    topRow->addWidget(m_transportBox, 1);

    auto* actionRow = new QHBoxLayout;
    m_joinContextBox = new QCheckBox(QStringLiteral("Joindre le contexte"), this);
    m_joinContextBox->setObjectName(QStringLiteral("passerelleJoinContext"));
    m_joinContextBox->setChecked(true);
    m_joinContextBox->setToolTip(
        QStringLiteral("Joint le contexte vivant de vikiCAD (onglets, document, sélection, "
                       "vue, journal, socket IPC, chemin du CLI), construit à l'envoi."));
    m_newSessionBtn = new QPushButton(QStringLiteral("Nouvelle session"), this);
    m_newSessionBtn->setObjectName(QStringLiteral("passerelleNewSession"));
    m_retryBtn = new QPushButton(QStringLiteral("Réessayer"), this);
    m_retryBtn->setObjectName(QStringLiteral("passerelleRetry"));
    m_retryBtn->setEnabled(false);
    actionRow->addWidget(m_joinContextBox);
    actionRow->addStretch(1);
    actionRow->addWidget(m_retryBtn);
    actionRow->addWidget(m_newSessionBtn);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setObjectName(QStringLiteral("passerelleStatus"));
    m_statusLabel->setWordWrap(true);

    m_transcript = new QPlainTextEdit(this);
    m_transcript->setObjectName(QStringLiteral("passerelleTranscript"));
    m_transcript->setReadOnly(true);
    m_transcript->setMinimumHeight(160);

    m_contextLabel = new QLabel(this);
    m_contextLabel->setObjectName(QStringLiteral("passerelleContextLabel"));
    m_contextView = new QPlainTextEdit(this);
    m_contextView->setObjectName(QStringLiteral("passerelleContext"));
    m_contextView->setReadOnly(true);
    m_contextView->setMaximumHeight(120);
    m_contextView->setStyleSheet(QStringLiteral("font-family: monospace; font-size: 10px;"));

    auto* inputRow = new QHBoxLayout;
    m_input = new QLineEdit(this);
    m_input->setObjectName(QStringLiteral("passerelleInput"));
    m_input->setPlaceholderText(QStringLiteral("Message à l'agent…"));
    m_sendBtn = new QPushButton(QStringLiteral("Envoyer"), this);
    m_sendBtn->setObjectName(QStringLiteral("passerelleSend"));
    inputRow->addWidget(m_input, 1);
    inputRow->addWidget(m_sendBtn);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);
    layout->addLayout(topRow);
    layout->addWidget(m_hermesPage);
    layout->addWidget(m_endpointPage);
    layout->addLayout(actionRow);
    layout->addWidget(m_statusLabel);
    layout->addWidget(m_transcript, 1);
    layout->addWidget(m_contextLabel);
    layout->addWidget(m_contextView);
    layout->addLayout(inputRow);

    // Defaults, then the saved preferences on top of them.
    loadProfiles();
    m_profile = m_profiles.contains(QStringLiteral("bigb-dessinateur-trafic"))
                    ? QStringLiteral("bigb-dessinateur-trafic")
                    : (m_profiles.isEmpty() ? QStringLiteral("bigb-dessinateur-trafic")
                                            : m_profiles.first());
    m_session = QStringLiteral("vikicad-passerelle");
    m_baseUrl = QStringLiteral("http://127.0.0.1:8080/v1");
    m_model.clear();
    m_apiKeyEnv = QStringLiteral("OPENAI_API_KEY");
    m_joinContext = true;
    loadPrefs();
    seedProfileCombo();
    applyTransportToWidgets();
    refreshContextPreview();
    updateStatusLabel();

    connect(m_transportBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int index) {
                if (m_updating || index < 0)
                    return;
                setTransportChecked(m_transportBox->itemData(index).toString());
            });
    connect(m_profileBox, &QComboBox::currentTextChanged, this,
            [this](const QString& text) {
                if (m_updating)
                    return;
                const QString profile = text.trimmed();
                if (profile == m_profile)
                    return;
                m_profile = profile;
                savePrefs();
                updateStatusLabel();
                emit stateChanged();
            });
    connect(m_baseUrlEdit, &QLineEdit::editingFinished, this, [this] {
        if (m_updating)
            return;
        setBaseUrl(m_baseUrlEdit->text());
    });
    connect(m_modelEdit, &QLineEdit::editingFinished, this, [this] {
        if (m_updating)
            return;
        setModel(m_modelEdit->text());
    });
    connect(m_apiKeyEnvEdit, &QLineEdit::editingFinished, this, [this] {
        if (m_updating)
            return;
        setApiKeyEnv(m_apiKeyEnvEdit->text());
    });
    connect(m_joinContextBox, &QCheckBox::toggled, this, [this](bool on) {
        if (m_updating)
            return;
        setJoinContext(on);
    });
    connect(m_newSessionBtn, &QPushButton::clicked, this, &PasserellePanel::startNewSession);
    connect(m_retryBtn, &QPushButton::clicked, this, &PasserellePanel::resendLastMessage);
    connect(m_sendBtn, &QPushButton::clicked, this, &PasserellePanel::onSendClicked);
    connect(m_input, &QLineEdit::returnPressed, this, &PasserellePanel::onSendClicked);
    connect(m_elapsedTick, &QTimer::timeout, this, &PasserellePanel::updateStatusLabel);
    connect(m_timeoutTimer, &QTimer::timeout, this, [this] {
        if (!m_running)
            return;
        if (m_proc)
            m_proc->kill();
        failRun(QStringLiteral("délai dépassé (%1 s) — run arrêté")
                    .arg(m_timeoutMs / 1000));
    });
}

PasserellePanel::~PasserellePanel()
{
    if (m_proc) {
        m_proc->kill();
        m_proc->waitForFinished(500);
    }
}

void PasserellePanel::setHost(Host host)
{
    m_host = std::move(host);
    refreshContextPreview();
    updateStatusLabel();
    emit stateChanged();
}

QString PasserellePanel::prefsPath()
{
    const QString env = qEnvironmentVariable("VIKICAD_PASSERELLE_PREFS");
    if (!env.isEmpty())
        return env;
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) +
           QStringLiteral("/passerelle.json");
}

void PasserellePanel::loadProfiles()
{
    m_profiles.clear();
    // Default: ~/.hermes/profiles. VIKICAD_HERMES_PROFILES_DIR is a harness seam
    // so the test suite names its own profiles instead of relying on the machine's.
    QString base = qEnvironmentVariable("VIKICAD_HERMES_PROFILES_DIR");
    if (base.isEmpty())
        base = QDir::homePath() + QStringLiteral("/.hermes/profiles");
    QDir dir(base);
    if (dir.exists())
        m_profiles = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
}

void PasserellePanel::seedProfileCombo()
{
    if (!m_profileBox)
        return;
    const bool wasUpdating = m_updating;
    m_updating = true;
    m_profileBox->clear();
    m_profileBox->addItems(m_profiles);
    m_profileBox->setCurrentText(m_profile);
    m_updating = wasUpdating;
}

void PasserellePanel::setProfilesForTest(const QStringList& profiles)
{
    m_profiles = profiles;
    seedProfileCombo();
}

void PasserellePanel::applyTransportToWidgets()
{
    const bool wasUpdating = m_updating;
    m_updating = true;
    if (m_transportBox) {
        const int idx = m_transportBox->findData(m_transport == Transport::Hermes
                                                     ? QStringLiteral("hermes")
                                                     : QStringLiteral("endpoint"));
        if (idx >= 0)
            m_transportBox->setCurrentIndex(idx);
    }
    if (m_hermesPage)
        m_hermesPage->setVisible(m_transport == Transport::Hermes);
    if (m_endpointPage)
        m_endpointPage->setVisible(m_transport == Transport::Endpoint);
    if (m_baseUrlEdit)
        m_baseUrlEdit->setText(m_baseUrl);
    if (m_modelEdit)
        m_modelEdit->setText(m_model);
    if (m_apiKeyEnvEdit)
        m_apiKeyEnvEdit->setText(m_apiKeyEnv);
    if (m_joinContextBox)
        m_joinContextBox->setChecked(m_joinContext);
    m_updating = wasUpdating;
}

bool PasserellePanel::setTransportChecked(const QString& transport)
{
    Transport next;
    if (transport == QLatin1String("hermes"))
        next = Transport::Hermes;
    else if (transport == QLatin1String("endpoint"))
        next = Transport::Endpoint;
    else
        return false;
    if (next != m_transport) {
        m_transport = next;
        savePrefs();
    }
    applyTransportToWidgets();
    updateStatusLabel();
    emit stateChanged();
    return true;
}

void PasserellePanel::setProfile(const QString& profile)
{
    m_profile = profile.trimmed();
    const bool wasUpdating = m_updating;
    m_updating = true;
    if (m_profileBox)
        m_profileBox->setCurrentText(m_profile);
    m_updating = wasUpdating;
    savePrefs();
    updateStatusLabel();
    emit stateChanged();
}

void PasserellePanel::setSessionName(const QString& session)
{
    const QString s = session.trimmed();
    if (s.isEmpty() || s == m_session)
        return;
    m_session = s;
    savePrefs();
    updateStatusLabel();
    emit stateChanged();
}

void PasserellePanel::setBaseUrl(const QString& baseUrl)
{
    m_baseUrl = baseUrl.trimmed();
    const bool wasUpdating = m_updating;
    m_updating = true;
    if (m_baseUrlEdit)
        m_baseUrlEdit->setText(m_baseUrl);
    m_updating = wasUpdating;
    savePrefs();
    updateStatusLabel();
    emit stateChanged();
}

void PasserellePanel::setModel(const QString& model)
{
    m_model = model.trimmed();
    const bool wasUpdating = m_updating;
    m_updating = true;
    if (m_modelEdit)
        m_modelEdit->setText(m_model);
    m_updating = wasUpdating;
    savePrefs();
    updateStatusLabel();
    emit stateChanged();
}

void PasserellePanel::setApiKeyEnv(const QString& envName)
{
    m_apiKeyEnv = envName.trimmed();
    const bool wasUpdating = m_updating;
    m_updating = true;
    if (m_apiKeyEnvEdit)
        m_apiKeyEnvEdit->setText(m_apiKeyEnv);
    m_updating = wasUpdating;
    savePrefs();
    emit stateChanged();
}

void PasserellePanel::setJoinContext(bool join)
{
    if (m_joinContext == join) {
        const bool wasUpdating = m_updating;
        m_updating = true;
        if (m_joinContextBox)
            m_joinContextBox->setChecked(join);
        m_updating = wasUpdating;
        return;
    }
    m_joinContext = join;
    const bool wasUpdating = m_updating;
    m_updating = true;
    if (m_joinContextBox)
        m_joinContextBox->setChecked(join);
    m_updating = wasUpdating;
    savePrefs();
    refreshContextPreview();
    emit stateChanged();
}

void PasserellePanel::startNewSession()
{
    if (m_running)
        return;
    QString base = QStringLiteral("vikicad-passerelle-%1")
                       .arg(QDateTime::currentDateTime().toString(
                           QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    QString candidate = base;
    int n = 2;
    while (candidate == m_session)
        candidate = base + QStringLiteral("-%1").arg(n++);
    m_session = candidate;
    m_history = QJsonArray();
    m_pendingToolCalls = QJsonArray();
    m_toolIndex = 0;
    m_iterations = 0;
    m_toolCalls = 0;
    m_issueCount = 0;
    m_lastIssueUrl.clear();
    m_lastError.clear();
    m_lastUserMessage.clear();
    m_lastContext.clear();
    m_lastContextBytes = 0;
    m_lastElapsedMs = 0;
    m_lines.clear();
    if (m_transcript)
        m_transcript->clear();
    m_status = QStringLiteral("ready");
    appendTranscript(QStringLiteral("— nouvelle session %1 —").arg(m_session));
    savePrefs();
    refreshContextPreview();
    updateStatusLabel();
    emit stateChanged();
}

void PasserellePanel::refreshContextPreview()
{
    m_contextPreview = m_host.contextText ? m_host.contextText() : QString();
    if (m_contextView) {
        m_contextView->setPlainText(
            m_joinContext ? m_contextPreview
                          : QStringLiteral("(contexte non joint — case décochée)"));
    }
    updateContextLabel();
    emit stateChanged();
}

void PasserellePanel::updateContextLabel()
{
    if (!m_contextLabel)
        return;
    if (!m_joinContext)
        m_contextLabel->setText(QStringLiteral("Contexte non joint (case décochée)"));
    else
        m_contextLabel->setText(
            QStringLiteral("Contexte joint à l'envoi — construit maintenant : %1 octets")
                .arg(m_contextPreview.toUtf8().size()));
}

void PasserellePanel::useFakeBackend()
{
    m_fakeBackend = true;
    m_hermesRunner = [](const QStringList&, const QByteArray& stdinData,
                        std::function<void(bool, int, const QByteArray&, const QByteArray&)> done) {
        const QString prompt = QString::fromUtf8(stdinData);
        const bool ctx = prompt.contains(QStringLiteral("## Contexte vikiCAD"));
        const QByteArray reply =
            QStringLiteral("[fake hermes] reçu %1 octets · contexte=%2")
                .arg(prompt.toUtf8().size())
                .arg(ctx ? QStringLiteral("oui") : QStringLiteral("non"))
                .toUtf8();
        done(true, 0, reply, QByteArray());
    };
    m_httpPoster = [](const QString&, const QByteArray& requestBody, const QString&,
                      std::function<void(int, const QByteArray&, const QString&)> done) {
        const QJsonObject req = QJsonDocument::fromJson(requestBody).object();
        const QJsonArray messages = req.value(QStringLiteral("messages")).toArray();
        QString lastUser;
        for (const QJsonValue& v : messages) {
            const QJsonObject m = v.toObject();
            if (m.value(QStringLiteral("role")).toString() == QLatin1String("user"))
                lastUser = m.value(QStringLiteral("content")).toString();
        }
        const bool ctx = lastUser.contains(QStringLiteral("## Contexte vikiCAD"));
        const QJsonObject response{
            {QStringLiteral("choices"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("message"),
                  QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                              {QStringLiteral("content"),
                               QStringLiteral("[fake endpoint] reçu %1 octets · contexte=%2")
                                   .arg(lastUser.toUtf8().size())
                                   .arg(ctx ? QStringLiteral("oui") : QStringLiteral("non"))}}}}}}};
        done(200, QJsonDocument(response).toJson(QJsonDocument::Compact), QString());
    };
    m_issueRunner = [](const QString&, const QString&, const QStringList&,
                       std::function<void(bool, const QString&, const QString&)> done) {
        done(true,
             QStringLiteral("https://github.com/Tcherditkothir/vikiCAD/issues/0"),
             QString());
    };
    emit stateChanged();
}

void PasserellePanel::setHermesRunner(HermesRunner runner)
{
    m_hermesRunner = std::move(runner);
}

void PasserellePanel::setHttpPoster(HttpPoster poster)
{
    m_httpPoster = std::move(poster);
}

void PasserellePanel::setIssueRunner(IssueRunner runner)
{
    m_issueRunner = std::move(runner);
}

void PasserellePanel::setHermesProgram(const QString& program)
{
    m_hermesProgramOverride = program;
}

void PasserellePanel::setProcessTimeoutMs(int ms)
{
    m_timeoutMs = ms;
}

void PasserellePanel::loadPrefs()
{
    QFile file(prefsPath());
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return;
    const QJsonObject o = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    if (o.isEmpty())
        return;
    const bool wasUpdating = m_updating;
    m_updating = true;
    const QString transport = o.value(QStringLiteral("transport")).toString();
    if (transport == QLatin1String("endpoint"))
        m_transport = Transport::Endpoint;
    else if (transport == QLatin1String("hermes"))
        m_transport = Transport::Hermes;
    if (o.contains(QStringLiteral("profile")))
        m_profile = o.value(QStringLiteral("profile")).toString();
    if (o.contains(QStringLiteral("session")))
        m_session = o.value(QStringLiteral("session")).toString();
    if (o.contains(QStringLiteral("baseUrl")))
        m_baseUrl = o.value(QStringLiteral("baseUrl")).toString();
    if (o.contains(QStringLiteral("model")))
        m_model = o.value(QStringLiteral("model")).toString();
    if (o.contains(QStringLiteral("apiKeyEnv")))
        m_apiKeyEnv = o.value(QStringLiteral("apiKeyEnv")).toString();
    if (o.contains(QStringLiteral("joinContext")))
        m_joinContext = o.value(QStringLiteral("joinContext")).toBool(true);
    m_updating = wasUpdating;
}

bool PasserellePanel::savePrefs() const
{
    // NEVER the API key value: only the NAME of the environment variable.
    const QJsonObject o{
        {QStringLiteral("transport"),
         m_transport == Transport::Hermes ? QStringLiteral("hermes")
                                          : QStringLiteral("endpoint")},
        {QStringLiteral("profile"), m_profile},
        {QStringLiteral("session"), m_session},
        {QStringLiteral("baseUrl"), m_baseUrl},
        {QStringLiteral("model"), m_model},
        {QStringLiteral("apiKeyEnv"), m_apiKeyEnv},
        {QStringLiteral("joinContext"), m_joinContext},
    };
    const QString path = prefsPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    file.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    file.close();
    return true;
}

void PasserellePanel::onSendClicked()
{
    submitMessage(m_input ? m_input->text() : QString());
}

void PasserellePanel::submitMessage(const QString& text)
{
    if (m_running)
        return;
    const QString msg = text.trimmed();
    if (msg.isEmpty())
        return;
    m_lastUserMessage = msg;
    m_lastError.clear();
    m_lastIssueUrl.clear();
    m_status = QStringLiteral("ready");
    appendTranscript(QStringLiteral("Lex: %1").arg(msg));
    if (m_input)
        m_input->clear();

    QString context;
    if (m_joinContext && m_host.contextText) {
        // BUILT AT SEND TIME from the live window — never a stale copy.
        context = m_host.contextText();
        m_lastContext = context;
        m_lastContextBytes = context.toUtf8().size();
        m_contextPreview = context;
        if (m_contextView)
            m_contextView->setPlainText(context);
        updateContextLabel();
        appendTranscript(QStringLiteral("… contexte vikiCAD joint (%1 octets)")
                             .arg(m_lastContextBytes));
    } else {
        m_lastContext.clear();
        m_lastContextBytes = 0;
    }

    setRunning(true);
    if (m_transport == Transport::Hermes)
        sendViaHermes(msg, context);
    else
        sendViaEndpoint(msg, context);
}

void PasserellePanel::resendLastMessage()
{
    if (m_running || m_lastUserMessage.isEmpty())
        return;
    submitMessage(m_lastUserMessage);
}

void PasserellePanel::setRunning(bool running)
{
    m_running = running;
    if (running) {
        m_lastElapsedMs = 0;
        m_elapsed.start();
        m_elapsedTick->start();
        m_timeoutTimer->start(m_timeoutMs);
    } else {
        if (m_elapsed.isValid())
            m_lastElapsedMs = m_elapsed.elapsed();
        m_elapsedTick->stop();
        m_timeoutTimer->stop();
    }
    if (m_sendBtn)
        m_sendBtn->setEnabled(!running);
    if (m_input)
        m_input->setEnabled(!running);
    if (m_retryBtn)
        m_retryBtn->setEnabled(!running && !m_lastUserMessage.isEmpty());
    updateStatusLabel();
    emit stateChanged();
}

void PasserellePanel::finishRun()
{
    setRunning(false);
    if (m_input && !m_running)
        m_input->setFocus();
}

void PasserellePanel::setStatus(const QString& kind, const QString& text)
{
    m_status = kind;
    if (kind == QLatin1String("error"))
        m_lastError = text;
    updateStatusLabel();
    emit stateChanged();
}

void PasserellePanel::appendTranscript(const QString& line)
{
    m_lines.append(line);
    if (m_transcript)
        m_transcript->appendPlainText(line);
}

QString PasserellePanel::transportSummary() const
{
    if (m_transport == Transport::Hermes) {
        return QStringLiteral("profil Hermes %1 · session %2")
            .arg(m_profile.isEmpty() ? QStringLiteral("(vide)") : m_profile, m_session);
    }
    return QStringLiteral("endpoint %1 · modèle %2")
        .arg(m_baseUrl.isEmpty() ? QStringLiteral("(vide)") : m_baseUrl,
             m_model.isEmpty() ? QStringLiteral("(défaut)") : m_model);
}

QString PasserellePanel::currentStatusText() const
{
    if (m_running) {
        const double secs =
            m_elapsed.isValid() ? double(m_elapsed.elapsed()) / 1000.0 : 0.0;
        return QStringLiteral("En cours — %1 s · %2")
            .arg(QString::number(secs, 'f', 1), transportSummary());
    }
    if (m_status == QLatin1String("error"))
        return QStringLiteral("Erreur — %1").arg(m_lastError);
    return QStringLiteral("Prêt — %1").arg(transportSummary());
}

void PasserellePanel::updateStatusLabel()
{
    if (m_statusLabel)
        m_statusLabel->setText(currentStatusText());
}

void PasserellePanel::finishWithReply(const QString& text)
{
    if (!m_running)
        return;
    const QString reply = text.trimmed();
    appendTranscript(QStringLiteral("Agent: %1")
                         .arg(reply.isEmpty() ? QStringLiteral("(réponse vide)") : reply));
    m_status = QStringLiteral("ready");
    m_lastError.clear();
    finishRun();
}

void PasserellePanel::failRun(const QString& reason)
{
    if (!m_running)
        return;
    m_status = QStringLiteral("error");
    m_lastError = reason;
    appendTranscript(QStringLiteral("! %1").arg(reason));
    finishRun();
}

// ---------------------------------------------------------------------------
// Transport 1 — Profil Hermes

void PasserellePanel::sendViaHermes(const QString& userText, const QString& context)
{
    const QString profile = m_profile.trimmed();
    if (profile.isEmpty()) {
        failRun(QStringLiteral("profil inconnu: (vide)"));
        return;
    }
    if (!m_profiles.contains(profile)) {
        failRun(QStringLiteral("profil inconnu: %1 (profils: %2)")
                    .arg(profile, m_profiles.isEmpty() ? QStringLiteral("aucun")
                                                       : m_profiles.join(QStringLiteral(", "))));
        return;
    }

    const QStringList args{QStringLiteral("-p"), profile,
                           QStringLiteral("chat"),
                           QStringLiteral("--continue"), m_session,
                           QStringLiteral("--create-if-missing"),
                           QStringLiteral("--query-file"), QStringLiteral("-"),
                           QStringLiteral("--oneshot"), QStringLiteral("-Q"),
                           QStringLiteral("--format"), QStringLiteral("text")};
    const QString prompt = (context.isEmpty() ? QString() : context + QStringLiteral("\n\n")) +
                           QStringLiteral("## Message de Lex\n") + userText;
    const QByteArray stdinData = prompt.toUtf8();

    // An injected runner REPLACES the process launch (tests, and the `fake`
    // harness backend) — it must not depend on a `hermes` binary being installed.
    if (m_hermesRunner) {
        auto runner = m_hermesRunner;
        runner(args, stdinData,
               [this](bool ok, int code, const QByteArray& out, const QByteArray& err) {
                   m_timeoutTimer->stop();
                   onHermesFinished(ok, code, out, err);
               });
        return;
    }

    QString program;
    if (!m_hermesProgramOverride.isEmpty()) {
        program = m_hermesProgramOverride;
    } else {
        program = resolveHermesProgram();
    }
    const QFileInfo progInfo(program);
    if (program.isEmpty() || !progInfo.exists() || !progInfo.isExecutable()) {
        failRun(QStringLiteral("hermes absent du PATH"));
        return;
    }

    auto* p = new QProcess(this);
    m_proc = p;
    p->setProgram(program);
    p->setArguments(args);
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        const QString reason = p->errorString();
        if (m_proc == p)
            m_proc = nullptr;
        p->deleteLater();
        m_timeoutTimer->stop();
        failRun(QStringLiteral("hermes n'a pas pu démarrer: %1").arg(reason));
    });
    connect(p, &QProcess::started, this, [p, stdinData] {
        p->write(stdinData);
        p->closeWriteChannel();
    });
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, p](int code, QProcess::ExitStatus status) {
                const QByteArray out = p->readAllStandardOutput();
                const QByteArray err = p->readAllStandardError();
                if (m_proc == p)
                    m_proc = nullptr;
                p->deleteLater();
                m_timeoutTimer->stop();
                if (!m_running)
                    return;
                onHermesFinished(status == QProcess::NormalExit, code, out, err);
            });
    p->start();
}

void PasserellePanel::onHermesFinished(bool ok, int exitCode, const QByteArray& out,
                                       const QByteArray& err)
{
    if (!m_running)
        return;
    if (!ok) {
        failRun(QStringLiteral("hermes n'a pas pu démarrer"));
        return;
    }
    if (exitCode != 0) {
        const QString errText = QString::fromUtf8(err).trimmed();
        failRun(QStringLiteral("hermes code de sortie %1%2")
                    .arg(exitCode)
                    .arg(errText.isEmpty() ? QString()
                                           : QStringLiteral(": ") + snippet(errText, 240)));
        return;
    }
    finishWithReply(QString::fromUtf8(out));
}

// ---------------------------------------------------------------------------
// Transport 2 — Endpoint OpenAI-compatible + outils natifs

void PasserellePanel::sendViaEndpoint(const QString& userText, const QString& context)
{
    if (m_history.isEmpty()) {
        m_history.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("system")},
            {QStringLiteral("content"), endpointSystemPrompt()},
        });
    }
    const QString userContent =
        (context.isEmpty() ? QString() : context + QStringLiteral("\n\n")) +
        QStringLiteral("## Message de Lex\n") + userText;
    m_history.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), userContent},
    });
    m_iterations = 1;
    m_toolCalls = 0;
    m_pendingToolCalls = QJsonArray();
    m_toolIndex = 0;
    postEndpointChat();
}

void PasserellePanel::postEndpointChat()
{
    if (!m_running)
        return;
    const QString base = m_baseUrl.trimmed();
    if (base.isEmpty()) {
        failRun(QStringLiteral("base URL vide"));
        return;
    }
    QString apiKey;
    const QString envName = m_apiKeyEnv.trimmed();
    if (!envName.isEmpty()) {
        apiKey = qEnvironmentVariable(envName.toUtf8().constData());
        if (apiKey.isEmpty()) {
            failRun(QStringLiteral("clé d'environnement absente: %1").arg(envName));
            return;
        }
    }
    const QString url =
        base.endsWith(QLatin1Char('/'))
            ? base + QStringLiteral("chat/completions")
            : base + QStringLiteral("/chat/completions");
    const QJsonObject req{{QStringLiteral("model"), m_model.trimmed()},
                          {QStringLiteral("messages"), m_history},
                          {QStringLiteral("tools"), passerelleToolDefs()}};
    const QByteArray body = QJsonDocument(req).toJson(QJsonDocument::Compact);

    if (m_httpPoster) {
        auto poster = m_httpPoster;
        poster(url, body, apiKey,
               [this](int status, const QByteArray& responseBody, const QString& error) {
                   onEndpointReply(status, responseBody, error);
               });
        return;
    }

    QNetworkRequest request{QUrl(url)};
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + apiKey.toUtf8());
    QNetworkReply* reply = m_nam->post(request, body);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray responseBody = reply->readAll();
        const bool netError = reply->error() != QNetworkReply::NoError;
        const QString error = netError ? reply->errorString() : QString();
        reply->deleteLater();
        onEndpointReply(status, responseBody, error);
    });
}

void PasserellePanel::onEndpointReply(int status, const QByteArray& body,
                                      const QString& error)
{
    if (!m_running)
        return;
    if (!error.isEmpty()) {
        failRun(QStringLiteral("endpoint injoignable: %1").arg(error));
        return;
    }
    if (status != 200) {
        const QString snip = QString::fromUtf8(body.left(240)).trimmed();
        failRun(QStringLiteral("HTTP %1%2")
                    .arg(status)
                    .arg(snip.isEmpty() ? QString() : QStringLiteral(": ") + snippet(snip, 200)));
        return;
    }
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        failRun(QStringLiteral("réponse JSON invalide de l'endpoint"));
        return;
    }
    handleEndpointResponse(doc.object());
}

void PasserellePanel::handleEndpointResponse(const QJsonObject& response)
{
    const QJsonArray choices = response.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty()) {
        failRun(QStringLiteral("réponse sans choices"));
        return;
    }
    const QJsonObject msg =
        choices.at(0).toObject().value(QStringLiteral("message")).toObject();
    if (msg.isEmpty()) {
        failRun(QStringLiteral("réponse sans message"));
        return;
    }
    const QJsonArray calls = msg.value(QStringLiteral("tool_calls")).toArray();
    QJsonObject stored{
        {QStringLiteral("role"), msg.value(QStringLiteral("role")).toString(
                                     QStringLiteral("assistant"))},
        {QStringLiteral("content"), msg.value(QStringLiteral("content")).toString()},
    };
    if (!calls.isEmpty())
        stored[QStringLiteral("tool_calls")] = calls;
    m_history.append(stored);

    if (!calls.isEmpty()) {
        runToolCalls(calls);
        return;
    }
    const QString text = msg.value(QStringLiteral("content")).toString().trimmed();
    if (text.isEmpty()) {
        failRun(QStringLiteral("réponse vide du modèle"));
        return;
    }
    finishWithReply(text);
}

void PasserellePanel::runToolCalls(const QJsonArray& calls)
{
    m_pendingToolCalls = calls;
    m_toolIndex = 0;
    runNextToolCall();
}

void PasserellePanel::finishToolCall(const QString& id, const QString& name,
                                     const QString& content)
{
    m_history.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("content"), content},
    });
    appendTranscript(QStringLiteral("[résultat] %1").arg(snippet(content, kTranscriptSnippet)));
    ++m_toolIndex;
    runNextToolCall();
}

void PasserellePanel::runNextToolCall()
{
    if (!m_running)
        return;
    if (m_toolIndex >= m_pendingToolCalls.size()) {
        m_pendingToolCalls = QJsonArray();
        m_toolIndex = 0;
        if (m_iterations >= kMaxToolIterations) {
            failRun(QStringLiteral("limite de %1 itérations d'outils atteinte")
                        .arg(kMaxToolIterations));
            return;
        }
        ++m_iterations;
        postEndpointChat();
        return;
    }

    const QJsonObject call = m_pendingToolCalls.at(m_toolIndex).toObject();
    const QJsonObject fn = call.value(QStringLiteral("function")).toObject();
    const QString name = fn.value(QStringLiteral("name")).toString();
    QString id = call.value(QStringLiteral("id")).toString();
    if (id.isEmpty())
        id = QStringLiteral("call_%1").arg(m_toolCalls);

    QJsonObject args;
    const QJsonValue rawArgs = fn.value(QStringLiteral("arguments"));
    if (rawArgs.isString()) {
        QJsonParseError pe{};
        const QJsonDocument d = QJsonDocument::fromJson(rawArgs.toString().toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError || !d.isObject()) {
            ++m_toolCalls;
            appendTranscript(QStringLiteral("[outil] %1 arguments JSON invalides").arg(name));
            finishToolCall(id, name,
                           QStringLiteral("{\"error\":\"arguments JSON invalides\"}"));
            return;
        }
        args = d.object();
    } else if (rawArgs.isObject()) {
        args = rawArgs.toObject();
    }

    ++m_toolCalls;
    appendTranscript(QStringLiteral("[outil] %1 %2")
                         .arg(name, snippet(
                                        QString::fromUtf8(
                                            QJsonDocument(args).toJson(QJsonDocument::Compact)),
                                        kTranscriptSnippet)));

    if (name == QLatin1String("vikicad_exec")) {
        const QString command = args.value(QStringLiteral("command")).toString().trimmed();
        if (command.isEmpty()) {
            finishToolCall(id, name, QStringLiteral("{\"error\":\"command manquante\"}"));
            return;
        }
        // The command bar's journal shows agent commands the way typed ones do
        // (the panel never mutates a document itself: it submits to the ONE
        // CommandProcessor through the host's rpc).
        emit feedback(QStringLiteral("> %1").arg(command));
        const QJsonObject result =
            m_host.rpc ? m_host.rpc(QStringLiteral("exec"),
                                    QJsonObject{{QStringLiteral("line"), command}})
                       : QJsonObject{{QStringLiteral("error"),
                                      QStringLiteral("aucun hôte vikiCAD")}};
        finishToolCall(id, name,
                       QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)));
        return;
    }
    if (name == QLatin1String("vikicad_query")) {
        QJsonObject params = args;
        if (params.value(QStringLiteral("kind")).toString().trimmed().isEmpty())
            params[QStringLiteral("kind")] = QStringLiteral("entities");
        const QJsonObject result =
            m_host.rpc ? m_host.rpc(QStringLiteral("query"), params)
                       : QJsonObject{{QStringLiteral("error"),
                                      QStringLiteral("aucun hôte vikiCAD")}};
        finishToolCall(id, name,
                       QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)));
        return;
    }
    if (name == QLatin1String("github_issue_create")) {
        const QString title = args.value(QStringLiteral("title")).toString().trimmed();
        const QString body = args.value(QStringLiteral("body")).toString();
        if (title.isEmpty()) {
            finishToolCall(id, name,
                           QStringLiteral("{\"error\":\"title manquant\"}"));
            return;
        }
        QStringList labels;
        const QJsonValue lv = args.value(QStringLiteral("labels"));
        if (lv.isArray()) {
            for (const QJsonValue& v : lv.toArray())
                if (v.isString() && !v.toString().trimmed().isEmpty())
                    labels << v.toString().trimmed();
        } else if (lv.isString()) {
            for (const QString& s :
                 lv.toString().split(QLatin1Char(','), Qt::SkipEmptyParts))
                if (!s.trimmed().isEmpty())
                    labels << s.trimmed();
        }
        createIssueViaRunner(
            title, body, labels,
            [this, id, name](bool ok, const QString& url, const QString& error) {
                if (ok) {
                    m_lastIssueUrl = url;
                    ++m_issueCount;
                    appendTranscript(QStringLiteral("[issue] %1").arg(url));
                    emit feedback(QStringLiteral("passerelle: issue créée %1").arg(url));
                    finishToolCall(id, name,
                                   QStringLiteral("{\"url\":\"%1\"}").arg(url));
                } else {
                    appendTranscript(QStringLiteral("[issue refusée] %1").arg(error));
                    QJsonObject err{{QStringLiteral("error"), error}};
                    finishToolCall(
                        id, name,
                        QString::fromUtf8(QJsonDocument(err).toJson(QJsonDocument::Compact)));
                }
            });
        return;
    }

    finishToolCall(id, name,
                   QStringLiteral("{\"error\":\"outil inconnu: %1\"}").arg(name));
}

void PasserellePanel::createIssueViaRunner(
    const QString& title, const QString& body, const QStringList& labels,
    std::function<void(bool, const QString&, const QString&)> done)
{
    if (m_issueRunner) {
        auto runner = m_issueRunner;
        runner(title, body, labels, std::move(done));
        return;
    }
    const QString prog = QStandardPaths::findExecutable(QStringLiteral("gh"));
    if (prog.isEmpty()) {
        done(false, QString(),
             QStringLiteral("gh absent du PATH — impossible de créer l'issue"));
        return;
    }
    auto* p = new QProcess(this);
    p->setProgram(prog);
    p->setArguments(passerelleGhIssueArgs(title, body, labels));
    connect(p, &QProcess::errorOccurred, this, [p, done](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        const QString reason = p->errorString();
        p->deleteLater();
        done(false, QString(), QStringLiteral("gh n'a pas pu démarrer: %1").arg(reason));
    });
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [p, done](int code, QProcess::ExitStatus status) {
                const QByteArray out = p->readAllStandardOutput();
                const QByteArray err = p->readAllStandardError();
                p->deleteLater();
                const bool normal = status == QProcess::NormalExit && code == 0;
                QString url;
                for (const QString& line :
                     QString::fromUtf8(out).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                    const QString t = line.trimmed();
                    if (t.startsWith(QStringLiteral("https://")))
                        url = t;
                }
                if (!normal) {
                    const QString errText = QString::fromUtf8(err).trimmed();
                    done(false, QString(),
                         QStringLiteral("gh code de sortie %1%2")
                             .arg(code)
                             .arg(errText.isEmpty() ? QString()
                                                    : QStringLiteral(": ") +
                                                          snippet(errText, 240)));
                    return;
                }
                if (!passerelleIsIssueUrl(url)) {
                    done(false, QString(),
                         QStringLiteral("URL d'issue inattendue: %1")
                             .arg(url.isEmpty() ? QStringLiteral("(aucune)") : url));
                    return;
                }
                done(true, url, QString());
            });
    p->start();
}

QJsonObject PasserellePanel::stateJson() const
{
    bool apiKeyPresent = false;
    const QString envName = m_apiKeyEnv.trimmed();
    if (!envName.isEmpty())
        apiKeyPresent = qEnvironmentVariableIsSet(envName.toUtf8().constData());
    QJsonObject o{
        {QStringLiteral("transport"),
         m_transport == Transport::Hermes ? QStringLiteral("hermes")
                                          : QStringLiteral("endpoint")},
        {QStringLiteral("profile"), m_profile},
        {QStringLiteral("session"), m_session},
        {QStringLiteral("baseUrl"), m_baseUrl},
        {QStringLiteral("model"), m_model},
        {QStringLiteral("apiKeyEnv"), m_apiKeyEnv},
        {QStringLiteral("apiKeyPresent"), apiKeyPresent},
        {QStringLiteral("profiles"), QJsonArray::fromStringList(m_profiles)},
        {QStringLiteral("joinContext"), m_joinContext},
        {QStringLiteral("running"), m_running},
        {QStringLiteral("status"), m_running ? QStringLiteral("running")
                                             : (m_status == QLatin1String("error")
                                                    ? QStringLiteral("error")
                                                    : QStringLiteral("ready"))},
        {QStringLiteral("statusText"), currentStatusText()},
        {QStringLiteral("elapsedMs"),
         m_running && m_elapsed.isValid() ? m_elapsed.elapsed() : m_lastElapsedMs},
        {QStringLiteral("messages"), m_lines.size()},
        {QStringLiteral("transcript"), QJsonArray::fromStringList(m_lines)},
        {QStringLiteral("contextPreview"), m_contextPreview},
        {QStringLiteral("contextPreviewBytes"), m_contextPreview.toUtf8().size()},
        {QStringLiteral("lastContextBytes"), m_lastContextBytes},
        {QStringLiteral("lastError"), m_lastError},
        {QStringLiteral("lastUserMessage"), m_lastUserMessage},
        {QStringLiteral("lastIssueUrl"), m_lastIssueUrl},
        {QStringLiteral("issueCount"), m_issueCount},
        {QStringLiteral("toolCalls"), m_toolCalls},
        {QStringLiteral("iterations"), m_iterations},
        {QStringLiteral("input"), m_input ? m_input->text() : QString()},
        {QStringLiteral("sendEnabled"), m_sendBtn ? m_sendBtn->isEnabled() : false},
        {QStringLiteral("retryEnabled"), m_retryBtn ? m_retryBtn->isEnabled() : false},
        {QStringLiteral("fakeBackend"), m_fakeBackend},
    };
    return o;
}

QString PasserellePanel::transcriptText() const
{
    return m_lines.join(QLatin1Char('\n'));
}

QString PasserellePanel::contextPreviewText() const
{
    return m_contextPreview;
}

} // namespace viki
